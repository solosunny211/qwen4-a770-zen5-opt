"""Tightly interleaved A/B llama-bench comparing stock Clang ggml-cpu-zen4.dll vs Stage 3.3b MSVC build."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]

RUNTIME = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
TARGET_DLL = RUNTIME / "ggml-cpu-zen4.dll"
BASE_DLL = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
NEW_DLL = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
BENCH = str(RUNTIME / "llama-bench.exe")


def sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()[:12]


def install_dll(src: Path):
    shutil.copyfile(src, TARGET_DLL)


def run_bench(label: str, threads: int, ncmoe: int, poll: int = 50, mask: str = "0x0"):
    cmd = [
        BENCH,
        "-m", MODEL,
        "-ngl", "99",
        "-ncmoe", str(ncmoe),
        "-ctk", "q8_0", "-ctv", "q8_0",
        "-fa", "1",
        "-nopo", "1",
        "--lazy-mode", "on",
        "-t", str(threads),
        "--poll", str(poll),
        "-p", "29,64,512,2048",
        "-n", "128",
        "-r", "2",
        "-o", "json",
    ]
    if mask != "0x0":
        cmd += ["-C", mask]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=str(RUNTIME), timeout=600)
    if p.returncode != 0:
        print(f"ERROR [{label}]: rc={p.returncode}\n{p.stderr[-1000:]}", flush=True)
        sys.exit(1)
    # Confirm loaded CPU backend from stderr
    loaded = [line for line in p.stderr.splitlines() if "ggml-cpu" in line or "load_backend" in line]
    rows = json.loads(p.stdout)
    summary = {}
    for r in rows:
        key = f"pp{r['n_prompt']}" if r["n_prompt"] > 0 else f"tg{r['n_gen']}"
        summary[key] = round(r["avg_ts"], 2)
    print(f"[{label:18s}] sha={sha256(TARGET_DLL)} t={threads:2d} nc={ncmoe} | "
          + " | ".join(f"{k}={v:6.2f}" for k, v in summary.items()), flush=True)
    if loaded:
        print("   backend:", loaded[-1].strip(), flush=True)
    return summary


def main():
    assert BASE_DLL.exists() and NEW_DLL.exists()
    print(f"BASE sha={sha256(BASE_DLL)}, NEW sha={sha256(NEW_DLL)}", flush=True)
    results = []
    try:
        # Warmup OS page cache once
        install_dll(BASE_DLL)
        print("Warmup pass (page cache)...", flush=True)
        subprocess.run([
            BENCH, "-m", MODEL, "-ngl", "99", "-ncmoe", "22", "-ctk", "q8_0", "-ctv", "q8_0",
            "-fa", "1", "-nopo", "1", "--lazy-mode", "on", "-t", "8", "-p", "512", "-n", "16", "-r", "1"
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=str(RUNTIME), timeout=300)

        # Interleaved A/B: 8T pinned (ncmoe=22 baseline & ncmoe=21) + 12T (poll=0)
        plan = [
            ("base_t8_nc22_r1",  BASE_DLL,  8, 22, 100, "0x5555"),
            ("new_t8_nc22_r1",   NEW_DLL,   8, 22, 100, "0x5555"),
            ("base_t8_nc22_r2",  BASE_DLL,  8, 22, 100, "0x5555"),
            ("new_t8_nc22_r2",   NEW_DLL,   8, 22, 100, "0x5555"),
            ("base_t12_nc21_r1", BASE_DLL, 12, 21,   0, "0x0"),
            ("new_t12_nc21_r1",  NEW_DLL,  12, 21,   0, "0x0"),
            ("base_t12_nc21_r2", BASE_DLL, 12, 21,   0, "0x0"),
            ("new_t12_nc21_r2",  NEW_DLL,  12, 21,   0, "0x0"),
            ("new_t8_nc21_r1",   NEW_DLL,   8, 21, 100, "0x5555"),
        ]
        for label, dll, th, nc, poll, mask in plan:
            install_dll(dll)
            s = run_bench(label, th, nc, poll, mask)
            results.append({"label": label, "threads": th, "ncmoe": nc, "poll": poll, "mask": mask, "metrics": s})
    finally:
        # Always leave production runtime clean (baseline restored until full Step 5 acceptance)
        install_dll(BASE_DLL)
        print(f"Restored baseline DLL (sha={sha256(TARGET_DLL)})", flush=True)

    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step3_ab_bench.json")
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
