import subprocess
import os
import re
import json
import time

from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

BENCH = rf"{REPO_ROOT}\runtime-opt-vulkan\llama-bench.exe"
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"

def run_bench(extra_args, env_overrides=None, label=""):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    if env_overrides:
        env.update(env_overrides)
    cmd = [
        BENCH,
        "-m", MODEL,
        "-ngl", "99",
        "-fa", "1",
        "-ctk", "q8_0", "-ctv", "q8_0",
        "-b", "2048", "-ub", "1024",
        "-nopo", "1",
        "-o", "json",
    ] + extra_args
    t0 = time.perf_counter()
    p = subprocess.run(cmd, env=env, capture_output=True, text=True)
    dt = time.perf_counter() - t0
    if p.returncode != 0:
        print(f"[ERR] {label}: rc={p.returncode}\n{p.stderr[-500:]}")
        return None
    try:
        rows = json.loads(p.stdout)
    except Exception as e:
        print(f"[JSON ERR] {label}: {e}\n{p.stdout[:500]}")
        return None
    res = {}
    for r in rows:
        key = f"pp{r['n_prompt']}" if r['n_prompt'] > 0 else f"tg{r['n_gen']}"
        res[key] = {
            "avg_ts": r["avg_ts"],
            "stddev_ts": r["stddev_ts"],
            "avg_ns": r["avg_ns"],
            "n_prompt": r["n_prompt"],
            "n_gen": r["n_gen"],
        }
    return res

if __name__ == "__main__":
    results = {}

    # 1. Warmup + baseline (-lm mmap -lzm on) at -t 8 and -t 12
    print("=== 1. Warmup + Baseline (-lm mmap -lzm on, ncmoe=22) ===")
    _ = run_bench(["-ncmoe", "22", "-lm", "mmap", "-lzm", "on", "-t", "8", "-p", "64", "-n", "16", "-r", "1"], label="warmup")

    for t in [8, 12]:
        r = run_bench(["-ncmoe", "22", "-lm", "mmap", "-lzm", "on", "-t", str(t), "-p", "29,64,512,2048", "-n", "128", "-r", "3"], label=f"base_t{t}")
        results[f"base_mmap_t{t}"] = r
        print(f"base_mmap_t{t}:", {k: f"{v['avg_ts']:.2f}±{v['stddev_ts']:.2f}" for k, v in (r or {}).items()})

    # 2. Check GGML_CPU_TILED_MM=0 vs 1 at ncmoe=22 (-t 8 and -t 12)
    print("\n=== 2. Impact of built-in TILED_MM (0 vs 1) at ncmoe=22 ===")
    for t in [8, 12]:
        r = run_bench(["-ncmoe", "22", "-lm", "mmap", "-lzm", "on", "-t", str(t), "-p", "64,512,2048", "-n", "64", "-r", "2"],
                      env_overrides={"GGML_CPU_TILED_MM": "0"}, label=f"no_tiled_t{t}")
        results[f"no_tiled_t{t}"] = r
        print(f"no_tiled_t{t}:", {k: f"{v['avg_ts']:.2f}±{v['stddev_ts']:.2f}" for k, v in (r or {}).items()})

    # 3. ncmoe slope sweep (18, 22, 30, 38, 40) to isolate per-layer CPU Q4_K vs Q6_K vs GPU time
    # Note: layers 18..21 are pure Q4_K; 22..29 are pure Q4_K; 30..37 has 6 pure Q4_K + 2 Q6_K(31,35); 38 is Q4_K; 39 is Q6_K+2xQ8_0
    print("\n=== 3. ncmoe slope sweep (-lm mmap -lzm on, -t 8 for tg & -t 12 for pp) ===")
    for nc in [18, 22, 26, 30, 38, 40]:
        r8 = run_bench(["-ncmoe", str(nc), "-lm", "mmap", "-lzm", "on", "-t", "8", "-p", "64,512,2048", "-n", "64", "-r", "2"], label=f"nc{nc}_t8")
        results[f"nc{nc}_t8"] = r8
        print(f"ncmoe={nc:2d} (t8 ):", {k: f"{v['avg_ts']:.2f} ({v['avg_ns']/1e6:.1f}ms)" for k, v in (r8 or {}).items()})

    out_path = rf"{REPO_ROOT}\cpu-zen5\logs\step1_cpu_breakdown.json"
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\nSaved to {out_path}")
