"""Step 2.3: Real llama-server (131K + mmproj + MTP n_max=1 + --reasoning off) sweep of
--moe-cache-mib and --moe-cache-cpu-share, with exact DXGI Dedicated/Shared VRAM & RAM monitoring.
"""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import time
import urllib.request
import uuid

REPO_ROOT = Path(__file__).resolve().parents[3]

SERVER = rf"{REPO_ROOT}\runtime-opt-vulkan\llama-server.exe"
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
MMPROJ = rf"{REPO_ROOT}\models\mmproj-OpenUncensored_Qwen4-35B-A3B-Uncensored-f16.gguf"

# ---- DXGI Adapter Budget & Process Memory Helpers ----
class LUID(ctypes.Structure):
    _fields_ = [("LowPart", wintypes.DWORD), ("HighPart", wintypes.LONG)]

class DXGI_ADAPTER_DESC1(ctypes.Structure):
    _fields_ = [
        ("Description", wintypes.WCHAR * 128),
        ("VendorId", wintypes.UINT), ("DeviceId", wintypes.UINT),
        ("SubSysId", wintypes.UINT), ("Revision", wintypes.UINT),
        ("DedicatedVideoMemory", ctypes.c_size_t),
        ("DedicatedSystemMemory", ctypes.c_size_t),
        ("SharedSystemMemory", ctypes.c_size_t),
        ("AdapterLuid", LUID), ("Flags", wintypes.UINT),
    ]

class DXGI_QUERY_VIDEO_MEMORY_INFO(ctypes.Structure):
    _fields_ = [
        ("Budget", ctypes.c_uint64),
        ("CurrentUsage", ctypes.c_uint64),
        ("AvailableForReservation", ctypes.c_uint64),
        ("CurrentReservation", ctypes.c_uint64),
    ]

class GUID(ctypes.Structure):
    _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD), ("Data3", wintypes.WORD), ("Data4", ctypes.c_ubyte * 8)]

def make_guid(s):
    return GUID.from_buffer_copy(uuid.UUID(s).bytes_le)

class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]

psapi = ctypes.WinDLL("psapi.dll")
kernel32 = ctypes.WinDLL("kernel32.dll")
dxgi = ctypes.WinDLL("dxgi.dll")

def query_a770_budget():
    IID_IDXGIFactory4 = make_guid("1bc6ea02-ef36-464f-bf0c-21ca39e5168a")
    IID_IDXGIAdapter3 = make_guid("645967A4-1392-4310-A798-8053CE3E93FD")
    factory = ctypes.c_void_p()
    if dxgi.CreateDXGIFactory1(ctypes.byref(IID_IDXGIFactory4), ctypes.byref(factory)) != 0:
        return None
    vtbl = ctypes.cast(ctypes.cast(factory, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    EnumAdapters1 = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p))(vtbl[12])
    ReleaseF = ctypes.WINFUNCTYPE(wintypes.ULONG, ctypes.c_void_p)(vtbl[2])
    res = None
    i = 0
    while True:
        ad = ctypes.c_void_p()
        if EnumAdapters1(factory, i, ctypes.byref(ad)) != 0:
            break
        av = ctypes.cast(ctypes.cast(ad, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
        GetDesc1 = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.POINTER(DXGI_ADAPTER_DESC1))(av[10])
        QI = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p))(av[0])
        ReleaseA = ctypes.WINFUNCTYPE(wintypes.ULONG, ctypes.c_void_p)(av[2])
        desc = DXGI_ADAPTER_DESC1()
        GetDesc1(ad, ctypes.byref(desc))
        if "A770" in desc.Description:
            ad3 = ctypes.c_void_p()
            if QI(ad, ctypes.byref(IID_IDXGIAdapter3), ctypes.byref(ad3)) == 0:
                av3 = ctypes.cast(ctypes.cast(ad3, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
                QueryVMI = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, wintypes.UINT, wintypes.UINT, ctypes.POINTER(DXGI_QUERY_VIDEO_MEMORY_INFO))(av3[14])
                Release3 = ctypes.WINFUNCTYPE(wintypes.ULONG, ctypes.c_void_p)(av3[2])
                loc, nonloc = DXGI_QUERY_VIDEO_MEMORY_INFO(), DXGI_QUERY_VIDEO_MEMORY_INFO()
                QueryVMI(ad3, 0, 0, ctypes.byref(loc))
                QueryVMI(ad3, 0, 1, ctypes.byref(nonloc))
                res = {
                    "local_budget_mib": round(loc.Budget / 1048576.0, 1),
                    "nonlocal_budget_mib": round(nonloc.Budget / 1048576.0, 1),
                }
                Release3(ad3)
        ReleaseA(ad)
        i += 1
    ReleaseF(factory)
    return res

def get_proc_mem(pid):
    h = kernel32.OpenProcess(0x0400 | 0x0010, False, pid)
    if not h:
        return {}
    try:
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(pmc)
        psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb)
        return {
            "ws_mib": round(pmc.WorkingSetSize / 1048576.0, 1),
            "peak_ws_mib": round(pmc.PeakWorkingSetSize / 1048576.0, 1),
            "priv_mib": round(pmc.PrivateUsage / 1048576.0, 1),
        }
    finally:
        kernel32.CloseHandle(h)

def build_med_prompt():
    # ~1,380 tokens realistic prose/code prompt
    txt = Path(rf"{REPO_ROOT}\reports\llama-cpp\算子优化交接基线.md").read_text(encoding="utf-8")
    return txt[:4200] + "\n\nPlease summarize the key optimization principles and hardware constraints described above in a structured technical report:\n"

SHORT_PROMPT = "Explain the architectural differences between Zen 5 512-bit AVX-512 execution units and Zen 4 double-pumped 256-bit execution units, and how they affect quantized matrix multiplication throughput in detail:"

def query_gpu_counters():
    """Query adapter-wide Dedicated & Shared VRAM via PowerShell Get-Counter (returns MiB)."""
    ps = (
        "$c = Get-Counter '\\GPU Adapter Memory(*)\\Dedicated Usage','\\GPU Adapter Memory(*)\\Shared Usage' -ErrorAction SilentlyContinue; "
        "if ($c) { $c.CounterSamples | Where-Object { $_.CookedValue -gt 0 } | ForEach-Object { \"$($_.Path)=$($_.CookedValue)\" } }"
    )
    try:
        p = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=5)
        ded = shr = 0.0
        for ln in p.stdout.splitlines():
            if "=" not in ln:
                continue
            path, val = ln.rsplit("=", 1)
            v = float(val) / 1048576.0
            if "dedicated usage" in path.lower():
                ded = max(ded, v)
            elif "shared usage" in path.lower():
                shr = max(shr, v)
        if ded > 0 or shr > 0:
            return {"dedicated_mib": round(ded, 1), "shared_mib": round(shr, 1)}
    except Exception:
        pass
    return None

def run_server_case(label, ncmoe, moe_cache_mib, cpu_share, extra_args=None):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    idle_vram = query_a770_budget()
    idle_ctr = query_gpu_counters()
    log_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\srv_{label}.log")

    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"

    cmd = [
        SERVER,
        "-m", MODEL,
        "--mmproj", MMPROJ,
        "-ngl", "99",
        "-c", "131072",
        "-t", "8", "-tb", "12",
        "-b", "2048", "-ub", "1024",
        "--parallel", "1",
        "--flash-attn", "on",
        "--cache-type-k", "q8_0", "--cache-type-v", "q8_0",
        "--no-op-offload",
        "--load-mode", "mmap",
        "--lazy-mode", "on",
        "--fit", "off",
        "--reasoning", "off",
        "--no-warmup",
        "--spec-type", "draft-mtp",
        "--spec-draft-n-max", "1",
        "--no-webui",
        "--host", "127.0.0.1", "--port", str(port),
        "-lv", "4",
    ]
    if ncmoe > 0:
        cmd += ["--n-cpu-moe", str(ncmoe)]
    if moe_cache_mib > 0:
        cmd += ["--moe-cache-mib", str(moe_cache_mib), "--moe-cache-cpu-share", f"{cpu_share:.2f}"]
    if extra_args:
        cmd += extra_args

    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def call(route, payload=None, timeout=300):
        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body, headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    med_prompt = build_med_prompt()
    res = {"label": label, "ncmoe": ncmoe, "moe_cache_mib": moe_cache_mib, "cpu_share": cpu_share}

    with log_path.open("wb") as logf:
        proc = subprocess.Popen(
            cmd, env=env, stdout=logf, stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW
        )
        try:
            deadline = time.monotonic() + 90
            last_err = None
            while True:
                if proc.poll() is not None:
                    raise RuntimeError(f"server exited {proc.returncode}, see {log_path}")
                try:
                    if call("/health", timeout=2).get("status") == "ok":
                        break
                except Exception as e:
                    last_err = str(e)
                if time.monotonic() > deadline:
                    raise TimeoutError(f"server startup timeout ({last_err}), see {log_path}")
                time.sleep(0.4)

            loaded_vram = query_a770_budget()
            loaded_ctr = query_gpu_counters()
            res["vram_idle"] = idle_vram
            res["vram_loaded"] = loaded_vram
            res["gpu_ctr_idle"] = idle_ctr
            res["gpu_ctr_loaded"] = loaded_ctr
            if idle_vram and loaded_vram:
                res["dedicated_delta_mib"] = round(idle_vram["local_budget_mib"] - loaded_vram["local_budget_mib"], 1)
                res["shared_delta_mib"] = round(idle_vram["nonlocal_budget_mib"] - loaded_vram["nonlocal_budget_mib"], 1)

            # Warmup request (fills MoE LRU cache + shader cache + mmap pages)
            _ = call("/completion", {
                "prompt": med_prompt,
                "n_predict": 96, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })

            # Measured 1: Short prompt + 160 tok decode (with MTP, warm LRU)
            r_short = call("/completion", {
                "prompt": SHORT_PROMPT,
                "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })
            # Measured 2: Medium ~1.4K prompt + 160 tok decode (with MTP, warm LRU)
            r_med = call("/completion", {
                "prompt": med_prompt,
                "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })

            post_vram = query_a770_budget()
            post_ctr = query_gpu_counters()
            res["vram_post"] = post_vram
            res["gpu_ctr_post"] = post_ctr
            if idle_vram and post_vram:
                res["dedicated_post_delta_mib"] = round(idle_vram["local_budget_mib"] - post_vram["local_budget_mib"], 1)
                res["shared_post_delta_mib"] = round(idle_vram["nonlocal_budget_mib"] - post_vram["nonlocal_budget_mib"], 1)
            res["proc_mem"] = get_proc_mem(proc.pid)

            for k, r in [("short", r_short), ("med", r_med)]:
                t = r.get("timings", {})
                res[k] = {
                    "pp_n": t.get("prompt_n"),
                    "pp_ts": round(t.get("prompt_per_second", 0.0), 2),
                    "pp_ms": round(t.get("prompt_ms", 0.0), 1),
                    "tg_n": t.get("predicted_n"),
                    "tg_ts": round(t.get("predicted_per_second", 0.0), 2),
                    "draft_acc": round(t.get("draft_n_accepted", 0) / max(1, t.get("draft_n", 1)), 3) if "draft_n" in t else None,
                }
        finally:
            if proc.poll() is None:
                try:
                    proc.send_signal(signal.CTRL_BREAK_EVENT)
                    proc.wait(timeout=15)
                except Exception:
                    proc.terminate()
                    proc.wait(timeout=15)

    # Parse MoE cache stats & Vulkan0 breakdown from log
    log_txt = log_path.read_text(encoding="utf-8", errors="replace")
    moe_lines = [ln.strip() for ln in log_txt.splitlines() if "llama_moe_cache" in ln or "MoE cache" in ln or ("Vulkan0" in ln and "free" in ln)]
    res["log_highlights"] = moe_lines[-12:]
    m_hit = re.search(r"ubatch <= 8:.*hit rate = ([0-9.]+)%", log_txt)
    if m_hit:
        res["cache_hit_rate_pct"] = float(m_hit.group(1))
    m_vk = re.findall(r"Vulkan0.*\|\s*16258\s*=\s*(\d+)\s*\+\s*\((\d+)", log_txt)
    if m_vk:
        res["vk_free_mib"] = int(m_vk[-1][0])
        res["vk_self_mib"] = int(m_vk[-1][1])

    ctr_str = f"Ded={post_ctr['dedicated_mib']:.0f}M Shr={post_ctr['shared_mib']:.0f}M" if post_ctr else f"ded_d={res.get('dedicated_post_delta_mib','-')}M shr_d={res.get('shared_post_delta_mib','-')}M"
    print(
        f"[{label:22s}] short: pp={res.get('short',{}).get('pp_ts'):6.1f} tg={res.get('short',{}).get('tg_ts'):5.2f} | "
        f"med({res.get('med',{}).get('pp_n')}): pp={res.get('med',{}).get('pp_ts'):6.1f} tg={res.get('med',{}).get('tg_ts'):5.2f} | "
        f"hit={res.get('cache_hit_rate_pct','-')}% | {ctr_str} | WS={res.get('proc_mem',{}).get('peak_ws_mib','-')}M",
        flush=True,
    )
    return res

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--extra", nargs="*", default=[])
    ap.add_argument("--out", default=rf"{REPO_ROOT}\cpu-zen5\logs\step2_3_moe_cache.json")
    args = ap.parse_args()

    # Sweep matrix:
    # 1. Baseline ncmoe=22 cache=0
    # 2. Free headroom on ncmoe=22: cache=512, 1024 (watch VRAM carefully!)
    # 3. Trade static layers for dynamic cache (keeping total VRAM ~= ncmoe=22!):
    #    ncmoe=24 (+864M free) -> cache=1024, 1400
    #    ncmoe=26 (+1728M free) -> cache=2048
    #    ncmoe=30 (+3456M free) -> cache=3840
    #    ncmoe=40 (+8230M free) -> cache=8192
    # 4. cpu_share sweep on best cache regime (0.0, 0.25, 0.50, 0.75)
    # 5. Back-to-back baseline anchor
    plan = [
        ("base_nc22_c0_A",         22,    0, 0.0,  []),
        ("base_nc22_mask_poll",    22,    0, 0.0,  ["-C", "0x5555", "--poll", "100", "-Cb", "0xFFFF", "--poll-batch", "0"]),
        ("nc22_c256_s00",          22,  256, 0.0,  []),
        ("nc22_c512_s00",          22,  512, 0.0,  []),
        ("nc22_c512_s50",          22,  512, 0.50, []),
        ("nc24_c1024_s00",         24, 1024, 0.0,  []),
        ("nc24_c1024_s50",         24, 1024, 0.50, []),
        ("nc26_c1856_s00",         26, 1856, 0.0,  []),
        ("nc26_c1856_s25",         26, 1856, 0.25, []),
        ("nc26_c1856_s50",         26, 1856, 0.50, []),
        ("nc30_c3600_s25",         30, 3600, 0.25, []),
        ("nc40_c8000_s25",         40, 8000, 0.25, []),
        ("base_nc22_c0_B",         22,    0, 0.0,  []),
    ]

    results = []
    for label, nc, cmib, share, case_extra in plan:
        try:
            r = run_server_case(label, nc, cmib, share, extra_args=(args.extra + case_extra))
            results.append(r)
        except Exception as e:
            print(f"[ERR] {label}: {e}", flush=True)
            results.append({"label": label, "error": str(e)})
        Path(args.out).write_text(json.dumps(results, indent=2), encoding="utf-8")

    print(f"\nSaved to {args.out}", flush=True)

if __name__ == "__main__":
    main()
