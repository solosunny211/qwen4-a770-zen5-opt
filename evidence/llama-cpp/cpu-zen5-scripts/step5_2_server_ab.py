"""Step 5.2: Full production llama-server tightly interleaved A/B (131K + mmproj-f16 + MTP n_max=1 + --reasoning off).
Covers short (~44 tok), medium (~1,400 tok), long (~4,200 tok), and vision (138 tok),
monitoring Dedicated/Shared VRAM, 32 GB RAM WorkingSet/PrivateBytes, and MTP draft acceptance.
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
import struct
import subprocess
import sys
import time
import urllib.request
import zlib

from step2_3_moe_cache_server import (
    SERVER, MODEL, MMPROJ, SHORT_PROMPT,
    query_gpu_counters, get_proc_mem,
)

REPO_ROOT = Path(__file__).resolve().parents[3]

RUNTIME = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
CPU_TARGET = RUNTIME / "ggml-cpu-zen4.dll"
CPU_BASE = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
CPU_NEW = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()[:12]


def bands_png():
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    size = 336
    colors = [bytes(rgb) for rgb in [(225, 20, 30), (25, 190, 50), (20, 50, 225)]]
    rows = b"".join(b"\0" + colors[3 * y // size] * size for y in range(size))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", size, size, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def build_prompt(n_records: int) -> str:
    lines = [
        f"Record {i:03d}: sensor_id=S-{1000+i}, temp_c={20.5 + (i%17)*0.4:.1f}, pressure_kpa={101.2 + (i%11)*0.15:.2f}, "
        f"status={'NOMINAL' if i%7 else 'WARN'}, notes=station sector {i%12} telemetry archive verified."
        for i in range(n_records)
    ]
    return "\n".join(lines) + f"\nSummarize Record {n_records-10:03d} and explain the overall thermal trend in 3 concise sentences:\n"


def run_server_case(label: str, cpu_dll: Path, ncmoe: int, tb: int, extra_args: list):
    shutil.copyfile(cpu_dll, CPU_TARGET)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    log_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\srv52_{label}.log")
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
    ] + extra_args

    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def call(route, payload=None, timeout=600):
        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body, headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    med_prompt = build_prompt(40)   # ~1,400 tokens
    long_prompt = build_prompt(120) # ~4,200 tokens
    pic_b64 = base64.b64encode(bands_png()).decode("ascii")

    res = {"label": label, "cpu_sha": sha(CPU_TARGET), "ncmoe": ncmoe, "tb": tb, "extra": extra_args}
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

            # Warmup (touches all 21-22 CPU MoE layers + Vulkan shaders)
            _ = call("/completion", {
                "prompt": med_prompt, "n_predict": 32, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })

            # 1. Short (~42 tok) + 160 gen
            r_short = call("/completion", {
                "prompt": SHORT_PROMPT, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c1 = query_gpu_counters()

            # 2. Medium (~1,400 tok) + 160 gen
            r_med = call("/completion", {
                "prompt": med_prompt, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c2 = query_gpu_counters()

            # 3. Long (~4,200 tok) + 160 gen
            r_long = call("/completion", {
                "prompt": long_prompt, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True,
            })
            c3 = query_gpu_counters()

            # 4. Vision (138 tok) + 128 gen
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

    # Confirm exact CPU DLL loaded in server log
    log_txt = log_path.read_text(encoding="utf-8", errors="ignore")
    cpu_line = [l.strip() for l in log_txt.splitlines() if "loaded CPU backend" in l]
    res["cpu_backend_log"] = cpu_line[-1] if cpu_line else "unknown"

    print(
        f"[{label:22s}] sha={res['cpu_sha']} nc={ncmoe} tb={tb:2d} | "
        f"S:{res['short']['pp_ts']:6.1f}/{res['short']['tg_ts']:5.2f} | "
        f"M({res['med']['pp_n']}):{res['med']['pp_ts']:6.1f}/{res['med']['tg_ts']:5.2f} | "
        f"L({res['long']['pp_n']}):{res['long']['pp_ts']:6.1f}/{res['long']['tg_ts']:5.2f} | "
        f"V({res['vis']['pp_n']}):{res['vis']['pp_ts']:6.1f}/{res['vis']['tg_ts']:5.2f} | "
        f"Ded={res['vram_ded_peak_mib']:.0f} Shr={res['vram_shr_peak_mib']:.0f} RAM={res['ram_ws_gib']:.2f}G",
        flush=True,
    )
    return res


def main():
    draft_flags = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "256"]
    plan = [
        ("base_nc22_r1",          CPU_BASE, 22, 12, []),
        ("opt_nc22_tb12_r1",      CPU_NEW,  22, 12, []),
        ("opt_nc21_tb12_free_r1", CPU_NEW,  21, 12, draft_flags),
        ("opt_nc21_tb12_pin_r1",  CPU_NEW,  21, 12, draft_flags + ["-C", "0x5555", "-Cb", "0xFFFF", "--poll", "50", "--poll-batch", "0"]),
        ("opt_nc21_tb16_pin_r1",  CPU_NEW,  21, 16, draft_flags + ["-C", "0x5555", "-Cb", "0xFFFF", "--poll", "50", "--poll-batch", "0"]),
        ("opt_nc21_tb8_pin_r1",   CPU_NEW,  21,  8, draft_flags + ["-C", "0x5555", "-Cb", "0x5555", "--poll", "50", "--poll-batch", "50"]),
        ("base_nc22_r2",          CPU_BASE, 22, 12, []),
        ("opt_nc22_tb12_r2",      CPU_NEW,  22, 12, []),
        ("opt_nc21_tb12_free_r2", CPU_NEW,  21, 12, draft_flags),
        ("opt_nc21_tb12_pin_r2",  CPU_NEW,  21, 12, draft_flags + ["-C", "0x5555", "-Cb", "0xFFFF", "--poll", "50", "--poll-batch", "0"]),
    ]
    results = []
    try:
        for label, dll, nc, tb, extra in plan:
            results.append(run_server_case(label, dll, nc, tb, extra))
            time.sleep(2)
    finally:
        shutil.copyfile(CPU_BASE, CPU_TARGET)
        print(f"Restored baseline DLL (sha={sha(CPU_TARGET)})", flush=True)

    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step5_2_server_ab.json")
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"Saved {out_path}", flush=True)


if __name__ == "__main__":
    main()
