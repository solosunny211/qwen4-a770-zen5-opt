"""Step 5.3: Diagnose WDDM Shared VRAM cliff and compare exact production candidates:
  - base_nc22        (stock DLL, nc=22, tb=12, no draft flags -> 15,526 MiB Vulkan)
  - opt_nc22_d256_t8 (Zen5 DLL, nc=22, tb=8 pin, draft256     -> 14,546 MiB Vulkan, -980 MiB!)
  - opt_nc22_d256_t12(Zen5 DLL, nc=22, tb=12, draft256        -> 14,546 MiB Vulkan)
  - opt_nc21_d256_t8 (Zen5 DLL, nc=21, tb=8 pin, draft256     -> 14,978 MiB Vulkan, -548 MiB)
  - opt_nc21_d256_t12(Zen5 DLL, nc=21, tb=12, draft256        -> 14,978 MiB Vulkan)
Tests BOTH build_med_prompt() (~2,340 tok Chinese/tech prose from Step 2.4) AND long (~4,200 tok) + short + vision,
with full -lv 4 Vulkan buffer logging and DXGI/WDDM Dedicated/Shared VRAM monitoring.
"""
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import time
import urllib.request

from step2_3_moe_cache_server import (
    SERVER, MODEL, MMPROJ, SHORT_PROMPT, build_med_prompt,
    query_a770_budget, query_gpu_counters, get_proc_mem,
)
from step5_2_server_ab import bands_png, RUNTIME, CPU_TARGET, CPU_BASE, CPU_NEW, sha


REPO_ROOT = Path(__file__).resolve().parents[3]

def build_long_prose():
    txt = Path(rf"{REPO_ROOT}\reports\llama-cpp\算子优化交接基线.md").read_text(encoding="utf-8")
    # ~4,200 tokens realistic technical document
    return txt[:8200] + "\n\nPlease summarize all optimization findings, bottlenecks, and recommendations above:\n"


def run_one(label: str, cpu_dll: Path, ncmoe: int, tb: int, extra_args: list):
    shutil.copyfile(cpu_dll, CPU_TARGET)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    log_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\srv53_{label}.log")
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"

    cmd = [
        SERVER,
        "-m", MODEL,
        "--mmproj", MMPROJ,
        "-ngl", "99",
        "--n-cpu-moe", str(ncmoe),
        "-c", "131072",
        "-t", "8", "-tb", str(tb),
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
    ] + extra_args

    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def call(route, payload=None, timeout=600):
        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body, headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    med_prompt = build_med_prompt()
    long_prompt = build_long_prose()
    pic_b64 = base64.b64encode(bands_png()).decode("ascii")

    res = {"label": label, "cpu_sha": sha(CPU_TARGET), "ncmoe": ncmoe, "tb": tb, "extra": extra_args,
           "idle_budget": query_a770_budget(), "idle_ctr": query_gpu_counters()}
    with log_path.open("wb") as logf:
        proc = subprocess.Popen(
            cmd, env=env, stdout=logf, stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW,
        )
        try:
            deadline = time.monotonic() + 120
            while True:
                if proc.poll() is not None:
                    raise RuntimeError(f"server exited {proc.returncode}, see {log_path}")
                try:
                    if call("/health", timeout=2).get("status") == "ok":
                        break
                except Exception:
                    pass
                if time.monotonic() > deadline:
                    raise TimeoutError(f"startup timeout, see {log_path}")
                time.sleep(0.3)

            marker = call("/props").get("media_marker", "<__media__>")
            c0 = query_gpu_counters()

            # Warmup
            _ = call("/completion", {
                "prompt": med_prompt, "n_predict": 32, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })

            r_short = call("/completion", {
                "prompt": SHORT_PROMPT, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c1 = query_gpu_counters()

            r_med = call("/completion", {
                "prompt": med_prompt, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c2 = query_gpu_counters()

            r_long = call("/completion", {
                "prompt": long_prompt, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c3 = query_gpu_counters()

            r_vis = call("/completion", {
                "prompt": {
                    "prompt_string": f"Look at the image.\n{marker}\nDescribe the three horizontal color stripes in detail:",
                    "multimodal_data": [pic_b64],
                },
                "n_predict": 128, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c4 = query_gpu_counters()
            mem = get_proc_mem(proc.pid)

            def ext(r):
                t = r.get("timings", {})
                dn = t.get("draft_n", 0)
                da = t.get("draft_n_accepted", 0)
                return {
                    "pp_n": t.get("prompt_n"),
                    "pp_ms": round(t.get("prompt_ms", 0), 1),
                    "pp_ts": round(t.get("prompt_per_second", 0), 2),
                    "tg_n": t.get("predicted_n"),
                    "tg_ts": round(t.get("predicted_per_second", 0), 2),
                    "draft_acc": round(da / dn, 3) if dn else None,
                }

            res["short"] = ext(r_short)
            res["med"]   = ext(r_med)
            res["long"]  = ext(r_long)
            res["vis"]   = ext(r_vis)
            ctrs = [x for x in [c0, c1, c2, c3, c4] if x]
            res["vram_ded_peak_mib"] = max((x["dedicated_mib"] for x in ctrs), default=0.0)
            res["vram_shr_peak_mib"] = max((x["shared_mib"] for x in ctrs), default=0.0)
            res["ram_ws_gib"] = round(mem.get("ws_mib", 0.0) / 1024.0, 2)
            res["ram_peak_ws_gib"] = round(mem.get("peak_ws_mib", 0.0) / 1024.0, 2)
            res["ram_priv_gib"] = round(mem.get("priv_mib", 0.0) / 1024.0, 2)
        finally:
            try:
                proc.send_signal(signal.CTRL_BREAK_EVENT)
                proc.wait(timeout=8)
            except Exception:
                proc.kill()
                proc.wait(timeout=5)

    log_txt = log_path.read_text(encoding="utf-8", errors="ignore")
    m_free = re.search(r"Vulkan0 : .*?\((\d+) MiB, (\d+) MiB free\)", log_txt)
    res["vk_free_mib"] = int(m_free.group(2)) if m_free else None
    m_bufs = re.findall(r"Vulkan0 (?:model|KV|compute) buffer size\s*=\s*([0-9.]+) MiB", log_txt)
    res["vk_total_buf_mib"] = round(sum(float(x) for x in m_bufs), 1)

    print(
        f"[{label:20s}] free={res['vk_free_mib']}M buf={res['vk_total_buf_mib']:.0f}M | "
        f"S({res['short']['pp_n']}):{res['short']['pp_ts']:5.1f}/{res['short']['tg_ts']:5.2f} | "
        f"M({res['med']['pp_n']}):{res['med']['pp_ts']:5.1f}/{res['med']['tg_ts']:5.2f} | "
        f"L({res['long']['pp_n']}):{res['long']['pp_ts']:5.1f}/{res['long']['tg_ts']:5.2f} | "
        f"V({res['vis']['pp_n']}):{res['vis']['pp_ts']:5.1f}/{res['vis']['tg_ts']:5.2f} | "
        f"Ded={res['vram_ded_peak_mib']:.0f} Shr={res['vram_shr_peak_mib']:.0f} RAM={res['ram_ws_gib']:.2f}G",
        flush=True,
    )
    return res


def main():
    d256 = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "256"]
    pin8 = ["-C", "0x5555", "-Cb", "0x5555", "--poll", "50", "--poll-batch", "50"]
    pin12 = ["-C", "0x5555", "-Cb", "0xFFFF", "--poll", "50", "--poll-batch", "0"]

    plan = [
        ("base_nc22_r1",       CPU_BASE, 22, 12, []),
        ("opt_nc22_d256_t8_r1",CPU_NEW,  22,  8, d256 + pin8),
        ("opt_nc21_d256_t8_r1",CPU_NEW,  21,  8, d256 + pin8),
        ("opt_nc21_d256_t12r1",CPU_NEW,  21, 12, d256 + pin12),
        ("opt_nc22_d256_t12r1",CPU_NEW,  22, 12, d256 + pin12),
        ("base_nc22_r2",       CPU_BASE, 22, 12, []),
        ("opt_nc22_d256_t8_r2",CPU_NEW,  22,  8, d256 + pin8),
        ("opt_nc21_d256_t8_r2",CPU_NEW,  21,  8, d256 + pin8),
    ]
    results = []
    try:
        for label, dll, nc, tb, extra in plan:
            results.append(run_one(label, dll, nc, tb, extra))
            time.sleep(2)
    finally:
        shutil.copyfile(CPU_BASE, CPU_TARGET)
        print(f"Restored baseline DLL (sha={sha(CPU_TARGET)})", flush=True)

    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step5_3_vram_ab.json")
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"Saved {out_path}", flush=True)


if __name__ == "__main__":
    main()
