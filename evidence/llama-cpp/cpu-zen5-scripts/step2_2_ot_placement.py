"""Step 2.2: Test -ot smart layer/tensor placement (keeping GPU MoE <= 8230 MiB)."""
import json
import os
import re
import subprocess

from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

BENCH = rf"{REPO_ROOT}\runtime-opt-vulkan\llama-bench.exe"
MODEL = rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
TENSORS = json.load(open(rf"{REPO_ROOT}\cpu-zen5\logs\gguf_tensors.json", "r", encoding="utf-8"))

MOE_TRUNK = [
    t for t in TENSORS
    if t["name"].startswith("blk.") and "_exps.weight" in t["name"] and int(t["name"].split(".")[1]) < 40
]

def calc_split(ot_pattern=None, ncmoe=0):
    cpu_b = gpu_b = 0
    cpu_cnt = gpu_cnt = 0
    cpu_types = {}
    gpu_types = {}
    rx = re.compile(ot_pattern) if ot_pattern else None
    for t in MOE_TRUNK:
        blk = int(t["name"].split(".")[1])
        is_cpu = (blk < ncmoe) if ncmoe > 0 else bool(rx.search(t["name"]))
        if is_cpu:
            cpu_b += t["bytes"]; cpu_cnt += 1
            cpu_types[t["type"]] = cpu_types.get(t["type"], 0) + 1
        else:
            gpu_b += t["bytes"]; gpu_cnt += 1
            gpu_types[t["type"]] = gpu_types.get(t["type"], 0) + 1
    return {
        "gpu_mib": round(gpu_b / 1048576, 1),
        "cpu_mib": round(cpu_b / 1048576, 1),
        "gpu_tensors": gpu_cnt,
        "cpu_tensors": cpu_cnt,
        "gpu_types": gpu_types,
        "cpu_types": cpu_types,
    }

def run_bench(extra_args, label):
    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    cmd = [
        BENCH, "-m", MODEL,
        "-ngl", "99", "-fa", "1",
        "-ctk", "q8_0", "-ctv", "q8_0",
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
    return res

def main():
    # Exact verified configs (all GPU MoE <= 8230 MiB!)
    # 1. Baseline ncmoe=22: GPU=22..39 (8230 MiB)
    # 2. Pure Q4_K 19 layers (tail): GPU=18..30,32..34,36..38 (8208 MiB, 19 layers)
    # 3. Pure Q4_K 19 layers (contiguous): GPU=10..28 (8208 MiB, 19 contiguous layers)
    # 4. All Q6_K + Q8_0 whole layers on GPU: GPU=0..9,31,35,37,38,39 (7924 MiB, 15 layers; CPU=25 pure Q4_K layers)
    # 5. Tensor-level Q6_K+Q8_0 on GPU: GPU=30..39 full + 29.(up,down) + 0..9 Q6_K tensors (8212 MiB; CPU=100% pure Q4_K!)
    #    In 0..9: gate_exps is always Q4_K; up_exps is always Q6_K; down_exps is Q6_K on 0,1,2,3,7 and Q4_K on 4,5,6,8,9.
    ot_q6k_tensor_cpu = r"blk\.([0-9]\.ffn_gate|[45689]\.ffn_down|(1[0-9]|2[0-8])\.ffn_(gate|up|down)|29\.ffn_gate)_exps\.weight=CPU"

    configs = [
        ("base_ncmoe22_A",         ["-ncmoe", "22"],                                                         None, 22),
        ("ot_19_pure_q4k_tail",    ["-ot", r"blk\.([0-9]|1[0-7]|31|35|39)\.ffn_(gate|up|down)_exps\.weight=CPU"], r"blk\.([0-9]|1[0-7]|31|35|39)\.ffn_(gate|up|down)_exps\.weight", 0),
        ("ot_19_pure_q4k_contig",  ["-ot", r"blk\.([0-9]|29|3[0-9])\.ffn_(gate|up|down)_exps\.weight=CPU"],       r"blk\.([0-9]|29|3[0-9])\.ffn_(gate|up|down)_exps\.weight", 0),
        ("ot_all_q6k_whole_gpu",   ["-ot", r"blk\.(1[0-9]|2[0-9]|30|32|33|34|36)\.ffn_(gate|up|down)_exps\.weight=CPU"], r"blk\.(1[0-9]|2[0-9]|30|32|33|34|36)\.ffn_(gate|up|down)_exps\.weight", 0),
        ("ot_q6k_tensors_gpu",     ["-ot", ot_q6k_tensor_cpu],                                                ot_q6k_tensor_cpu.replace("=CPU", ""), 0),
        ("base_ncmoe22_B",         ["-ncmoe", "22"],                                                         None, 22),
    ]

    print("=== Exact VRAM/CPU tensor math verification ===", flush=True)
    for name, _, rx, nc in configs:
        sp = calc_split(rx, nc)
        print(f"  {name:24s}: GPU={sp['gpu_mib']:6.1f} MiB ({sp['gpu_tensors']:2d}t {sp['gpu_types']}) | CPU={sp['cpu_mib']:6.1f} MiB ({sp['cpu_tensors']:2d}t {sp['cpu_types']})", flush=True)
        assert sp["gpu_mib"] <= 8230.5, f"{name} exceeds 8230 MiB!"

    results = {}
    for name, flags, rx, nc in configs:
        # IMPORTANT (Step 1 lesson!): Warm up mmap pages for THIS exact CPU tensor set before measuring!
        _ = run_bench(flags + ["-t", "12", "-p", "512", "-n", "16", "-r", "1"], f"{name}_warmup")
        r_tg = run_bench(flags + ["-t", "8", "-p", "64,512", "-n", "128", "-r", "2"], f"{name}_t8")
        r_pp = run_bench(flags + ["-t", "12", "-p", "512,2048", "-n", "0", "-r", "2"], f"{name}_t12")
        results[name] = {"split": calc_split(rx, nc), "t8": r_tg, "t12": r_pp}
        print(f"[RESULT] {name:24s} | t8: {r_tg} | t12: {r_pp}", flush=True)

    out_path = rf"{REPO_ROOT}\cpu-zen5\logs\step2_2_ot_placement.json"
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\nSaved to {out_path}", flush=True)

if __name__ == "__main__":
    main()
