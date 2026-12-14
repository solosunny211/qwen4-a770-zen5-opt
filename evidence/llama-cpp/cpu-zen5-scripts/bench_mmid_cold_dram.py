"""Measure realistic cold-L3 (DDR5 DRAM-bound) Decode (tok=1, tok=2) MUL_MAT_ID throughput on 9700X."""
import ctypes as C
import json
import os
from pathlib import Path
import random
import statistics
import time
from bench_mmid_cpu import GGMLCpu, InitParams

REPO_ROOT = Path(__file__).resolve().parents[3]

def main():
    runtime = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
    dll = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
    api = GGMLCpu(runtime, dll, n_threads=8)
    print(f"Cold-DRAM Decode MUL_MAT_ID benchmark on {api.desc}")

    # Allocate 8 separate 144/210 MiB expert tensors (~1.1-1.7 GiB > 32 MiB L3) and cycle through all 256 experts
    # so EVERY single call reads 100% cold DDR5 DRAM (zero L3 cache hits!).
    n_exp = 256
    n_used = 8
    rng = random.Random(123)

    configs = [
        ("gate_up", 2048, 512, False, "Q4_K", 12, False),
        ("gate_up", 2048, 512, False, "Q6_K", 14, False),
        ("down",    512, 2048, True,  "Q4_K", 12, False),
        ("down",    512, 2048, True,  "Q6_K", 14, False),
        ("gate_up", 2048, 512, False, "Q4_K", 12, True),
        ("down",    512, 2048, True,  "Q4_K", 12, True),
    ]

    results = []
    for sname, k, m, is_down, tname, tcode, use_repack in configs:
        exp_bytes = api.row_size(tcode, k) * m
        # Build 1 tensor of 256 experts (144 MiB or 210 MiB >> 32 MiB L3!).
        # Each iteration picks 8 DISJOINT experts cycling 0..255 in steps of 8 -> 32 steps = 144/210 MiB, completely thrashing 32 MiB L3!
        raw16 = (C.c_float * (16 * m * k))(*(rng.uniform(-0.5, 0.5) for _ in range(16 * m * k)))
        q16 = C.create_string_buffer(exp_bytes * 16)
        api.quantize_chunk(tcode, raw16, q16, 0, 16 * m, k, None)
        w_all = C.create_string_buffer(exp_bytes * n_exp)
        for e in range(0, n_exp, 16):
            C.memmove(C.addressof(w_all) + e * exp_bytes, C.addressof(q16), exp_bytes * 16)

        for n_tok in [1, 2]:
            for nth in [8, 12]:
                api.set_n_threads(api.backend, nth)
                ctx_w = api.init(InitParams(4 * 1024 * 1024, None, True))
                ctx_r = api.init(InitParams(4 * 1024 * 1024, None, True))
                buf_w = buf_r = None
                try:
                    as_t = api.new_tensor_3d(ctx_w, tcode, k, m, n_exp)
                    b_ne1 = n_used if is_down else 1
                    b_t = api.new_tensor_3d(ctx_r, 0, k, b_ne1, n_tok)
                    ids_t = api.new_tensor_2d(ctx_r, 26, n_used, n_tok)
                    c_t = api.mul_mat_id(ctx_r, as_t, b_t, ids_t)
                    graph = api.new_graph_custom(ctx_r, 64, False)
                    api.build_forward_expand(graph, c_t)
                    buft_w = api.repack_buft if (use_repack and api.repack_buft) else api.backend_dev_buffer_type(api.dev)
                    buf_w = api.backend_alloc_ctx_tensors_from_buft(ctx_w, buft_w)
                    buf_r = api.backend_alloc_ctx_tensors(ctx_r, api.backend)
                    api.backend_tensor_set(as_t, w_all, 0, C.sizeof(w_all))
                    act = (C.c_float * (k * b_ne1 * n_tok))(*(rng.uniform(-1.0, 1.0) for _ in range(k * b_ne1 * n_tok)))
                    api.backend_tensor_set(b_t, act, 0, C.sizeof(act))

                    # Sweep all 256 experts in disjoint chunks (32 steps for n_tok=1, 16 steps for n_tok=2) x 3 sweeps = guaranteed cold DRAM
                    steps = n_exp // (n_used * n_tok)
                    # Warmup 1 full sweep (pages faulted in, L3 holds only tail 32 MiB)
                    for step in range(steps):
                        base = step * n_used * n_tok
                        ids_buf = (C.c_int32 * (n_used * n_tok))(*range(base, base + n_used * n_tok))
                        api.backend_tensor_set(ids_t, ids_buf, 0, C.sizeof(ids_buf))
                        api.backend_graph_compute(api.backend, graph)

                    # Measured sweeps (3 sweeps)
                    times = []
                    for _ in range(3):
                        for step in range(steps):
                            base = step * n_used * n_tok
                            ids_buf = (C.c_int32 * (n_used * n_tok))(*range(base, base + n_used * n_tok))
                            api.backend_tensor_set(ids_t, ids_buf, 0, C.sizeof(ids_buf))
                            t0 = time.perf_counter()
                            api.backend_graph_compute(api.backend, graph)
                            times.append((time.perf_counter() - t0) * 1e3)

                    med_ms = statistics.median(times)
                    avg_ms = statistics.mean(times)
                    bytes_read = n_used * n_tok * exp_bytes
                    bw = (bytes_read / (avg_ms / 1e3)) / 1e9
                    row = {
                        "shape": sname, "type": tname, "repack": use_repack,
                        "n_tok": n_tok, "threads": nth,
                        "avg_ms": round(avg_ms, 4), "med_ms": round(med_ms, 4),
                        "dram_bw_gbs": round(bw, 2),
                    }
                    results.append(row)
                    print(f"{sname:7s} {tname:4s} repack={int(use_repack)} tok={n_tok} t={nth:2d} | avg={avg_ms:.4f} ms med={med_ms:.4f} ms | DRAM BW={bw:5.2f} GB/s", flush=True)
                finally:
                    if buf_r: api.backend_buffer_free(buf_r)
                    if buf_w: api.backend_buffer_free(buf_w)
                    api.free(ctx_r)
                    api.free(ctx_w)

    Path(rf"{REPO_ROOT}\cpu-zen5\logs\mmid_cold_dram.json").write_text(json.dumps(results, indent=2), encoding="utf-8")

if __name__ == "__main__":
    main()
