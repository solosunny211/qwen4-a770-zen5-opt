"""Step 2.1: Sweep -t, --poll, --cpu-mask, --prio, --repack, --no-host on warmed mmap baseline."""
import json
import os
import subprocess
import sys

from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

BENCH = rf"{REPO_ROOT}\runtime-opt-vulkan\llama-bench.exe"
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"

def run_bench(extra_args, label):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    cmd = [
        BENCH, "-m", MODEL,
        "-ngl", "99", "-ncmoe", "22",
        "-fa", "1", "-ctk", "q8_0", "-ctv", "q8_0",
        "-b", "2048", "-ub", "1024",
        "-nopo", "1", "-lm", "mmap", "-lzm", "on",
        "-o", "json",
    ] + extra_args
    p = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if p.returncode != 0:
        print(f"[ERR] {label}: rc={p.returncode}\n{p.stderr[-400:]}", flush=True)
        return None
    rows = json.loads(p.stdout)
    res = {}
    for r in rows:
        k = f"pp{r['n_prompt']}" if r["n_prompt"] > 0 else f"tg{r['n_gen']}"
        res[k] = round(r["avg_ts"], 2)
    print(f"{label:34s} | " + " | ".join(f"{k}={v:7.2f}" for k, v in res.items()), flush=True)
    return res

def main():
    results = {}
    # Full page-cache warmup on pp512 + tg32 so all 22 CPU layers are resident in OS RAM
    print("=== Warmup ===", flush=True)
    run_bench(["-t", "8", "-p", "512", "-n", "32", "-r", "1"], "warmup")

    print("\n=== A. Thread count sweep (-t 4,6,8,10,12,16) ===", flush=True)
    for t in [4, 6, 8, 10, 12, 16]:
        results[f"t{t}"] = run_bench(["-t", str(t), "-p", "64,512,2048", "-n", "128", "-r", "2"], f"t={t} (poll=50, mask=0)")

    print("\n=== B. --poll sweep (0, 50, 100) at t=8 (Decode) & t=12 (Prefill) ===", flush=True)
    for poll in [0, 50, 100]:
        results[f"t8_poll{poll}"] = run_bench(["-t", "8", "--poll", str(poll), "-p", "64,512", "-n", "128", "-r", "3"], f"t=8, poll={poll}")
    for poll in [0, 50, 100]:
        results[f"t12_poll{poll}"] = run_bench(["-t", "12", "--poll", str(poll), "-p", "64,512,2048", "-n", "0", "-r", "2"], f"t=12, poll={poll} (pp only)")

    print("\n=== C. --cpu-mask & --prio sweep (9700X: 0x5555 = 8 physical cores) ===", flush=True)
    # 0x5555 = bits 0,2,4,6,8,10,12,14 (8 physical cores, 1 thread/core)
    # 0x00FF = bits 0..7 (4 physical cores x 2 SMT)
    for mask_label, mask in [("mask_0x0", "0x0"), ("mask_0x5555_8phys", "0x5555"), ("mask_0x00FF_4c8t", "0x00FF")]:
        results[f"t8_{mask_label}"] = run_bench(["-t", "8", "--poll", "100", "-C", mask, "-p", "64,512", "-n", "128", "-r", "3"], f"t=8 poll=100 {mask_label}")
    for prio in [0, 2]:
        results[f"t8_prio{prio}"] = run_bench(["-t", "8", "--poll", "100", "-C", "0x5555", "--prio", str(prio), "-p", "64,512", "-n", "128", "-r", "3"], f"t=8 poll=100 0x5555 prio={prio}")

    print("\n=== D. --repack & --no-host end-to-end check ===", flush=True)
    results["repack0"] = run_bench(["-t", "8", "--repack", "0", "-p", "64,512,2048", "-n", "128", "-r", "2"], "t=8 repack=0 (mmap)")
    results["repack1_nohost0"] = run_bench(["-t", "8", "--repack", "1", "--no-host", "0", "-p", "64,512,2048", "-n", "128", "-r", "2"], "t=8 repack=1 no-host=0 (mmap)")
    results["repack1_nohost1"] = run_bench(["-t", "8", "--repack", "1", "--no-host", "1", "-p", "64,512,2048", "-n", "128", "-r", "2"], "t=8 repack=1 no-host=1 (CPU_REPACK)")

    out_path = rf"{REPO_ROOT}\cpu-zen5\logs\step2_1_threads_poll_mask.json"
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\nSaved to {out_path}", flush=True)

if __name__ == "__main__":
    main()
