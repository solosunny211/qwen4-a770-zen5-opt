import subprocess
import os
import re
import time
import json
import ctypes
from ctypes import wintypes

from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

COMPLETION = rf"{REPO_ROOT}\runtime-opt-vulkan\llama-completion.exe"
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
PROMPT_8K = rf"{REPO_ROOT}\cpu-zen5\logs\prompt_8k.txt"

# Build a realistic ~8K-token prompt from llama.cpp source files (non-repetitive C++ & comments)
def build_8k_prompt():
    src_files = [
        rf"{REPO_ROOT}\llama.cpp-src\src\models\qwen4exp.cpp",
        rf"{REPO_ROOT}\llama.cpp-src\ggml\src\ggml-cpu\tiled\tiled.cpp",
    ]
    chunks = []
    for p in src_files:
        with open(p, "r", encoding="utf-8", errors="ignore") as f:
            chunks.append(f.read())
    text = "\n".join(chunks)
    # ~3.3 chars/token for code -> ~26500 chars ~= 8000 tokens
    text = text[:26500] + "\n// Summarize the key design patterns above in detail:\n"
    with open(PROMPT_8K, "w", encoding="utf-8") as f:
        f.write(text)
    return PROMPT_8K

class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]

class IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_uint64),
        ("WriteOperationCount", ctypes.c_uint64),
        ("OtherOperationCount", ctypes.c_uint64),
        ("ReadTransferCount", ctypes.c_uint64),
        ("WriteTransferCount", ctypes.c_uint64),
        ("OtherTransferCount", ctypes.c_uint64),
    ]

psapi = ctypes.WinDLL("psapi.dll")
kernel32 = ctypes.WinDLL("kernel32.dll")
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

def get_proc_stats(pid):
    h = kernel32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        return None
    try:
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(pmc)
        psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb)
        io = IO_COUNTERS()
        kernel32.GetProcessIoCounters(h, ctypes.byref(io))
        return {
            "working_set_mib": pmc.WorkingSetSize / 1048576.0,
            "peak_ws_mib": pmc.PeakWorkingSetSize / 1048576.0,
            "private_mib": pmc.PrivateUsage / 1048576.0,
            "page_faults": pmc.PageFaultCount,
            "io_read_ops": io.ReadOperationCount,
            "io_read_mib": io.ReadTransferCount / 1048576.0,
        }
    finally:
        kernel32.CloseHandle(h)

def run_completion(args, label):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    cmd = [
        COMPLETION,
        "-m", MODEL,
        "-ngl", "99",
        "-ncmoe", "22",
        "-fa", "on",
        "-ctk", "q8_0", "-ctv", "q8_0",
        "-b", "2048", "-ub", "1024",
        "-t", "8", "-tb", "12",
        "--no-op-offload",
        "--load-mode", "mmap",
        "--lazy-mode", "on",
        "-no-cnv", "--simple-io", "--no-warmup", "--no-display-prompt",
    ] + args
    out_file = rf"{REPO_ROOT}\cpu-zen5\logs\{label}.out.txt"
    err_file = rf"{REPO_ROOT}\cpu-zen5\logs\{label}.err.txt"
    with open(out_file, "wb") as fout, open(err_file, "wb") as ferr:
        p = subprocess.Popen(cmd, env=env, stdin=subprocess.DEVNULL, stdout=fout, stderr=ferr)
        peak_ws = 0.0
        peak_priv = 0.0
        last_stats = None
        while p.poll() is None:
            st = get_proc_stats(p.pid)
            if st:
                last_stats = st
                peak_ws = max(peak_ws, st["working_set_mib"])
                peak_priv = max(peak_priv, st["private_mib"])
            time.sleep(0.15)
        rc = p.wait()
    out = open(out_file, "r", encoding="utf-8", errors="replace").read()
    err = open(err_file, "r", encoding="utf-8", errors="replace").read()
    parsed = {}
    for pat, key in [
        (r"sampling time\s*=\s*([0-9.]+)\s*ms", "sampling_ms"),
        (r"samplers time\s*=\s*([0-9.]+)\s*ms\s*/\s*(\d+)", "samplers_ms_cnt"),
        (r"load time\s*=\s*([0-9.]+)\s*ms", "load_ms"),
        (r"prompt eval time\s*=\s*([0-9.]+)\s*ms\s*/\s*(\d+)\s*tokens.*?([0-9.]+)\s*tokens per second", "pp"),
        (r"eval time\s*=\s*([0-9.]+)\s*ms\s*/\s*(\d+)\s*runs.*?([0-9.]+)\s*ms per token,\s*([0-9.]+)\s*tokens per second", "tg"),
    ]:
        m = re.search(pat, err)
        if m:
            parsed[key] = m.groups()
    res = {
        "label": label,
        "rc": p.returncode,
        "peak_ws_mib": round(peak_ws, 1),
        "peak_priv_mib": round(peak_priv, 1),
        "last_stats": last_stats,
        "parsed": parsed,
        "out_preview": out[:120].replace("\n", "\\n"),
    }
    print(f"\n[{label}] rc={p.returncode} peak_ws={peak_ws:.1f} MiB peak_priv={peak_priv:.1f} MiB")
    print("  parsed:", parsed)
    if last_stats:
        print(f"  page_faults={last_stats['page_faults']} io_read_ops={last_stats['io_read_ops']} io_read_mib={last_stats['io_read_mib']:.1f}")
    return res

if __name__ == "__main__":
    p8k = build_8k_prompt()
    out_all = {}

    # 1. Greedy at 8K context (n=64)
    out_all["8k_greedy"] = run_completion([
        "-c", "10240", "-f", p8k, "-n", "64", "-s", "42",
        "--temp", "0", "--top-k", "1", "--repeat-penalty", "1.0", "--dry-multiplier", "0"
    ], "8k_greedy")

    # 2. Full production sampler (DRY 8192 + typical_p 0.92 + repeat 1.05/512 + top_k 20 + top_p 0.95) at 8K context (n=64)
    out_all["8k_prod_sampler"] = run_completion([
        "-c", "10240", "-f", p8k, "-n", "64", "-s", "42",
        "--temp", "1.05", "--top-p", "0.95", "--typical", "0.92", "--top-k", "20", "--min-p", "0",
        "--repeat-penalty", "1.05", "--repeat-last-n", "512",
        "--dry-multiplier", "1.0", "--dry-base", "1.75", "--dry-allowed-length", "2", "--dry-penalty-last-n", "8192",
    ], "8k_prod_sampler")

    # 3. Short prompt high-entropy generation (n=128) run 1 vs run 2 (warm cache) for PLE page-fault check
    out_all["short_n128_run1"] = run_completion([
        "-c", "4096", "-p", "Write a diverse list of 100 obscure scientific terms from quantum mechanics, botany, linguistics, and geology:", "-n", "128", "-s", "101",
        "--temp", "1.05", "--top-p", "0.95", "--typical", "0.92", "--top-k", "20",
        "--repeat-penalty", "1.05", "--repeat-last-n", "512",
        "--dry-multiplier", "1.0", "--dry-base", "1.75", "--dry-allowed-length", "2", "--dry-penalty-last-n", "8192",
    ], "short_n128_run1_seed101")

    # Run 2 with SAME seed (exact same PLE rows, guaranteed OS standby cache hit!)
    out_all["short_n128_run2_same_seed"] = run_completion([
        "-c", "4096", "-p", "Write a diverse list of 100 obscure scientific terms from quantum mechanics, botany, linguistics, and geology:", "-n", "128", "-s", "101",
        "--temp", "1.05", "--top-p", "0.95", "--typical", "0.92", "--top-k", "20",
        "--repeat-penalty", "1.05", "--repeat-last-n", "512",
        "--dry-multiplier", "1.0", "--dry-base", "1.75", "--dry-allowed-length", "2", "--dry-penalty-last-n", "8192",
    ], "short_n128_run2_same_seed101_warm")

    # Run 3 with DIFFERENT seed (new unseen n-grams -> fresh NVMe PLE page faults!)
    out_all["short_n128_run3_diff_seed"] = run_completion([
        "-c", "4096", "-p", "Write a diverse list of 100 obscure scientific terms from quantum mechanics, botany, linguistics, and geology:", "-n", "128", "-s", "9999",
        "--temp", "1.05", "--top-p", "0.95", "--typical", "0.92", "--top-k", "20",
        "--repeat-penalty", "1.05", "--repeat-last-n", "512",
        "--dry-multiplier", "1.0", "--dry-base", "1.75", "--dry-allowed-length", "2", "--dry-penalty-last-n", "8192",
    ], "short_n128_run3_diff_seed9999_cold_ple")

    out_path = rf"{REPO_ROOT}\cpu-zen5\logs\step1_sampler_ple.json"
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(out_all, f, indent=2)
    print(f"\nSaved to {out_path}")
