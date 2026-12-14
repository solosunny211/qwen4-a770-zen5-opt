"""Step 2.4: Strict interleaved A/B on full llama-server (131K + mmproj + vision + MTP n_max=1 + --reasoning off).
Tests:
  - Step 2.1 winner: -C 0x5555 --poll 100 -Cb 0xFFFF --poll-batch 0 (and -tb 8 -Cb 0x5555)
  - Draft VRAM reclamation: -ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256/128 -> unlocking ncmoe=21 and ncmoe=20!
Monitors exact Dedicated & Shared VRAM peak across short, medium (~2.3K), AND vision requests!
"""
import base64
import json
import os
from pathlib import Path
import re
import signal
import socket
import struct
import subprocess
import time
import urllib.request
import zlib

from step2_3_moe_cache_server import (
    SERVER, MODEL, MMPROJ, SHORT_PROMPT, build_med_prompt,
    query_a770_budget, query_gpu_counters, get_proc_mem,
)

def bands_png():
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    size = 336
    colors = [bytes(rgb) for rgb in [(225, 20, 30), (25, 190, 50), (20, 50, 225)]]
    rows = b"".join(b"\0" + colors[3 * y // size] * size for y in range(size))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", size, size, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

REPO_ROOT = Path(__file__).resolve().parents[3]

def run_case(label, ncmoe, tb, extra_args):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    log_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\srv24_{label}.log")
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
    def call(route, payload=None, timeout=300):
        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body, headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    med_prompt = build_med_prompt()
    pic_b64 = base64.b64encode(bands_png()).decode("ascii")
    res = {"label": label, "ncmoe": ncmoe, "tb": tb, "extra": extra_args}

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
                    raise TimeoutError(f"timeout ({last_err})")
                time.sleep(0.3)

            marker = call("/props").get("media_marker", "<__media__>")
            c0 = query_gpu_counters()

            # Warmup
            _ = call("/completion", {
                "prompt": med_prompt, "n_predict": 64, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })

            # 1. Short prompt (42 tok) + 160 gen
            r_short = call("/completion", {
                "prompt": SHORT_PROMPT, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })
            c1 = query_gpu_counters()

            # 2. Med prompt (~2340 tok) + 160 gen
            r_med = call("/completion", {
                "prompt": med_prompt, "n_predict": 160, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })
            c2 = query_gpu_counters()

            # 3. Vision (138 tok) + 64 gen
            r_vis = call("/completion", {
                "prompt": {
                    "prompt_string": f"Look at the image.\n{marker}\nName the colors of the three horizontal stripes from top to bottom. Answer:",
                    "multimodal_data": [pic_b64],
                },
                "n_predict": 64, "temperature": 0.0, "seed": 42,
                "cache_prompt": False, "stream": False, "ignore_eos": True
            })
            c3 = query_gpu_counters()

            ctrs = [c for c in [c0, c1, c2, c3] if c]
            peak_ded = max((c["dedicated_mib"] for c in ctrs), default=0.0)
            peak_shr = max((c["shared_mib"] for c in ctrs), default=0.0)
            res["peak_ded_mib"] = peak_ded
            res["peak_shr_mib"] = peak_shr
            res["proc_mem"] = get_proc_mem(proc.pid)

            for k, r in [("short", r_short), ("med", r_med), ("vis", r_vis)]:
                t = r.get("timings", {})
                res[k] = {
                    "pp_n": t.get("prompt_n"),
                    "pp_ts": round(t.get("prompt_per_second", 0.0), 2),
                    "pp_ms": round(t.get("prompt_ms", 0.0), 1),
                    "tg_ts": round(t.get("predicted_per_second", 0.0), 2),
                    "acc": round(t.get("draft_n_accepted", 0) / max(1, t.get("draft_n", 1)), 3) if "draft_n" in t else None,
                }
        finally:
            if proc.poll() is None:
                try:
                    proc.terminate()
                    proc.wait(timeout=15)
                except Exception:
                    pass

    log_txt = log_path.read_text(encoding="utf-8", errors="replace")
    # Parse draft KV & compute buffer sizes
    m_bufs = re.findall(r"Vulkan0 (?:model|KV|compute) buffer size\s*=\s*([0-9.]+) MiB", log_txt)
    res["vk_bufs_mib"] = [float(x) for x in m_bufs]
    print(
        f"[{label:22s}] short: pp={res['short']['pp_ts']:6.1f} tg={res['short']['tg_ts']:5.2f} | "
        f"med: pp={res['med']['pp_ts']:6.1f} tg={res['med']['tg_ts']:5.2f} | "
        f"vis: pp={res['vis']['pp_ts']:6.1f} tg={res['vis']['tg_ts']:5.2f} | "
        f"Ded={peak_ded:5.0f}M Shr={peak_shr:4.0f}M | WS={res['proc_mem'].get('peak_ws_mib','-')}M",
        flush=True,
    )
    return res

def main():
    mp = ["-C", "0x5555", "--poll", "100", "-Cb", "0xFFFF", "--poll-batch", "0"]
    d256 = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "256"]
    d128 = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "128"]

    plan = [
        ("base_nc22_A",        22, 12, []),
        ("nc22_mask_poll_A",   22, 12, mp),
        ("nc22_t8_pinned",     22,  8, ["-C", "0x5555", "--poll", "100", "-Cb", "0x5555", "--poll-batch", "100"]),
        ("nc21_draft256_mp_A", 21, 12, d256 + mp),
        ("nc20_draft128_mp",   20, 12, d128 + mp),
        ("base_nc22_B",        22, 12, []),
        ("nc21_draft256_mp_B", 21, 12, d256 + mp),
        ("nc22_mask_poll_B",   22, 12, mp),
    ]
    results = []
    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step2_4_ab_final.json")
    for label, nc, tb, extra in plan:
        try:
            results.append(run_case(label, nc, tb, extra))
        except Exception as e:
            print(f"[ERR] {label}: {e}", flush=True)
            results.append({"label": label, "error": str(e)})
        out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSaved to {out_path}", flush=True)

if __name__ == "__main__":
    main()
