"""4-way tightly interleaved A/B llama-bench with exact production flags (-b 2048 -ub 1024, STREAM_K=1)."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]

RUNTIME = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
CPU_TARGET = RUNTIME / "ggml-cpu-zen4.dll"
VK_TARGET = RUNTIME / "ggml-vulkan.dll"

CPU_BASE = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
CPU_NEW  = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")
VK_BASE  = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-vulkan.dll")
VK_NEW   = Path(rf"{REPO_ROOT}\llama.cpp-build-vk\bin\ggml-vulkan.dll")

MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
BENCH = str(RUNTIME / "llama-bench.exe")


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()[:10]


def set_bins(cpu_src: Path, vk_src: Path):
    shutil.copyfile(cpu_src, CPU_TARGET)
    shutil.copyfile(vk_src, VK_TARGET)


def run_bench(label: str, threads: int, ncmoe: int, poll: int, mask: str, prompts: str = "29,64,512,2048"):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    cmd = [
        BENCH,
        "-m", MODEL,
        "-ngl", "99",
        "-ncmoe", str(ncmoe),
        "-ctk", "q8_0", "-ctv", "q8_0",
        "-fa", "1",
        "-nopo", "1",
        "--lazy-mode", "on",
        "-b", "2048", "-ub", "1024",
        "-t", str(threads),
        "--poll", str(poll),
        "-p", prompts,
        "-n", "128",
        "-r", "2",
        "-o", "json",
    ]
    if mask != "0x0":
        cmd += ["-C", mask]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=str(RUNTIME), env=env, timeout=600)
    if p.returncode != 0:
        print(f"ERROR [{label}]: rc={p.returncode}\n{p.stderr[-1000:]}", flush=True)
        sys.exit(1)
    rows = json.loads(p.stdout)
    summary = {}
    for r in rows:
        key = f"pp{r['n_prompt']}" if r["n_prompt"] > 0 else f"tg{r['n_gen']}"
        summary[key] = round(r["avg_ts"], 2)
    print(f"[{label:22s}] cpu={sha(CPU_TARGET)} vk={sha(VK_TARGET)} t={threads:2d} nc={ncmoe} | "
          + " | ".join(f"{k}={v:6.2f}" for k, v in summary.items()), flush=True)
    return summary


def run_vk_perf_decode(label: str):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    env["GGML_VK_PERF_LOGGER"] = "1"
    cmd = [
        BENCH, "-m", MODEL, "-ngl", "99", "-ncmoe", "22",
        "-ctk", "q8_0", "-ctv", "q8_0", "-fa", "1", "-nopo", "1",
        "--lazy-mode", "on", "-t", "8", "-p", "0", "-n", "16", "-r", "1"
    ]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=str(RUNTIME), env=env, timeout=300)
    out_log = Path(rf"{REPO_ROOT}\cpu-zen5\logs\vk_perf_{label}.log")
    out_log.write_text(p.stdout + "\n" + p.stderr, encoding="utf-8")
    # Count splits with MUL_MAT_Q vs total splits and lm_head timing
    text = p.stderr + "\n" + p.stdout
    lm_lines = [l.strip() for l in text.splitlines() if "output" in l or "MUL_MAT_VEC" in l or "Total time" in l]
    print(f"  vk_perf [{label}]: log saved ({len(text)} bytes), tail lines:", flush=True)
    for l in lm_lines[-5:]:
        print("   ", l, flush=True)


def main():
    assert all(p.exists() for p in [CPU_BASE, CPU_NEW, VK_BASE, VK_NEW])
    print(f"CPU: base={sha(CPU_BASE)} new={sha(CPU_NEW)} | VK: base={sha(VK_BASE)} new={sha(VK_NEW)}", flush=True)
    results = []
    try:
        # 1. Verify vk_perf_decode on VK_NEW (confirm 0 FWHT RCS switches + lm_head speedup!)
        set_bins(CPU_NEW, VK_NEW)
        run_vk_perf_decode("step4_new")

        # 2. Warmup page cache once
        set_bins(CPU_BASE, VK_BASE)
        subprocess.run([
            BENCH, "-m", MODEL, "-ngl", "99", "-ncmoe", "22", "-ctk", "q8_0", "-ctv", "q8_0",
            "-fa", "1", "-nopo", "1", "--lazy-mode", "on", "-b", "2048", "-ub", "1024",
            "-t", "8", "-p", "512", "-n", "16", "-r", "1"
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=str(RUNTIME), timeout=300)

        # 3. Tightly interleaved 4-way A/B (ncmoe=22 -t 8 pinned, plus ncmoe=21 -t 12 for prefill)
        plan = [
            ("base_cpu+base_vk_r1",  CPU_BASE, VK_BASE,  8, 22, 100, "0x5555"),
            ("new_cpu+base_vk_r1",   CPU_NEW,  VK_BASE,  8, 22, 100, "0x5555"),
            ("base_cpu+new_vk_r1",   CPU_BASE, VK_NEW,   8, 22, 100, "0x5555"),
            ("new_cpu+new_vk_r1",    CPU_NEW,  VK_NEW,   8, 22, 100, "0x5555"),
            ("base_cpu+base_vk_r2",  CPU_BASE, VK_BASE,  8, 22, 100, "0x5555"),
            ("new_cpu+new_vk_r2",    CPU_NEW,  VK_NEW,   8, 22, 100, "0x5555"),
            ("base_t12_nc22",        CPU_BASE, VK_BASE, 12, 22,   0, "0x0"),
            ("new_t12_nc22",         CPU_NEW,  VK_NEW,  12, 22,   0, "0x0"),
        ]
        for label, csrc, vsrc, th, nc, poll, mask in plan:
            set_bins(csrc, vsrc)
            s = run_bench(label, th, nc, poll, mask)
            results.append({"label": label, "threads": th, "ncmoe": nc, "metrics": s})
    finally:
        set_bins(CPU_BASE, VK_BASE)
        print(f"Restored baseline DLLs (cpu={sha(CPU_TARGET)}, vk={sha(VK_TARGET)})", flush=True)

    Path(rf"{REPO_ROOT}\cpu-zen5\logs\step4_ab_bench.json").write_text(json.dumps(results, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
