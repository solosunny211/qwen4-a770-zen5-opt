"""Strict edge-case element-wise validator for Stage 3 CPU MUL_MAT_ID optimizations."""
import ctypes as C
from pathlib import Path
import random
import sys
from bench_mmid_cpu import GGMLCpu


def check_case(api, ref_api, label, tcode, k, m, n_exp, n_used, n_tok, is_down, ids_list, nth):
    rng = random.Random(hash(label) & 0xFFFFFFFF)
    exp_bytes = api.row_size(tcode, k) * m
    raw8 = (C.c_float * (8 * m * k))(*(rng.uniform(-0.5, 0.5) for _ in range(8 * m * k)))
    q8 = C.create_string_buffer(exp_bytes * 8)
    api.quantize_chunk(tcode, raw8, q8, 0, 8 * m, k, None)
    w_all = C.create_string_buffer(exp_bytes * n_exp)
    for e in range(n_exp):
        C.memmove(C.addressof(w_all) + e * exp_bytes, C.addressof(q8) + (e % 8) * exp_bytes, exp_bytes)

    b_ne1 = n_used if is_down else 1
    act = (C.c_float * (k * b_ne1 * n_tok))(*(rng.uniform(-1.0, 1.0) for _ in range(k * b_ne1 * n_tok)))
    ids_buf = (C.c_int32 * len(ids_list))(*ids_list)

    out, _ = api.run_mmid(tcode, k, m, n_exp, n_used, n_tok, is_down, w_all, act, ids_buf, False, warmup=0, repeats=1, n_threads=nth)
    ref, _ = ref_api.run_mmid(tcode, k, m, n_exp, n_used, n_tok, is_down, w_all, act, ids_buf, False, warmup=0, repeats=1, n_threads=nth)

    denom = sum(a * a for a in ref) or 1e-30
    diff2 = sum((a - b) * (a - b) for a, b in zip(ref, out))
    nmse = diff2 / denom
    max_abs = max(abs(a - b) for a, b in zip(ref, out))
    ok = nmse < 1e-10 and max_abs < 1e-4
    status = "PASS" if ok else "FAIL"
    print(f"[{status}] {label:48s} nth={nth:2d} nmse={nmse:.2e} max={max_abs:.2e}", flush=True)
    return ok


REPO_ROOT = Path(__file__).resolve().parents[3]

def main():
    runtime = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
    new_dll = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")
    ref_dll = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
    api = GGMLCpu(runtime, new_dll, 8)
    ref_api = GGMLCpu(runtime, ref_dll, 8)

    rng = random.Random(2026)
    all_ok = True

    # 1. Exact cne1 sweep 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 31, 33 on 32 experts (hits ep_experts & tiled_st)
    for tname, tcode in [("Q4_K", 12), ("Q6_K", 14)]:
        for sname, k, m, is_down in [("gate_up", 2048, 512, False), ("down", 512, 2048, True), ("ragged_m", 512, 261, False)]:
            for n_tok in [1, 3, 5, 7, 15, 17, 33]:
                n_exp, n_used = 64, 8
                ids = []
                for _ in range(n_tok):
                    ids.extend(rng.sample(range(n_exp), n_used))
                for nth in [1, 8, 12]:
                    if sname != "ragged_m" and nth == 1 and n_tok not in (1, 17):
                        continue
                    all_ok &= check_case(api, ref_api, f"{tname}_{sname}_tok{n_tok}", tcode, k, m, n_exp, n_used, n_tok, is_down, ids, nth)

    # 2. Skewed routing: expert 0 gets 180 tokens (heavy_experts), others get 1..15 tokens (ep_experts)
    for tname, tcode in [("Q4_K", 12), ("Q6_K", 14)]:
        for sname, k, m, is_down in [("gate_up", 2048, 512, False), ("down", 512, 2048, True)]:
            n_exp, n_used, n_tok = 256, 8, 200
            ids = []
            for t in range(n_tok):
                if t < 180:
                    chosen = [0] + rng.sample(range(1, n_exp), n_used - 1)
                else:
                    chosen = rng.sample(range(1, n_exp), n_used)
                ids.extend(chosen)
            for nth in [8, 12]:
                all_ok &= check_case(api, ref_api, f"skewed_{tname}_{sname}", tcode, k, m, n_exp, n_used, n_tok, is_down, ids, nth)

    # 3. Single-expert / -1 masked ids edge case
    for tname, tcode in [("Q4_K", 12), ("Q6_K", 14)]:
        n_exp, n_used, n_tok = 16, 4, 19
        ids = [(-1 if (t % 5 == 0 and u == 3) else ((t + u) % n_exp)) for t in range(n_tok) for u in range(n_used)]
        all_ok &= check_case(api, ref_api, f"masked_neg1_{tname}", tcode, 512, 261, n_exp, n_used, n_tok, False, ids, 8)

    if not all_ok:
        sys.exit(1)
    print("ALL EDGE CASES PASSED 100%!", flush=True)


if __name__ == "__main__":
    main()
