"""Standalone CPU MUL_MAT_ID microbenchmark & element-wise validator for Qwen4 shapes."""
import argparse
import ctypes as C
import json
import math
import os
from pathlib import Path
import random
import statistics
import time


class InitParams(C.Structure):
    _fields_ = [("mem_size", C.c_size_t), ("mem_buffer", C.c_void_p), ("no_alloc", C.c_bool)]


class GGMLCpu:
    def __init__(self, runtime_dir: Path, dll_path: Path, n_threads: int = 8):
        self.runtime = runtime_dir.resolve(strict=True)
        self.dll_search = os.add_dll_directory(str(self.runtime))
        self.base = C.CDLL(str(self.runtime / "ggml-base.dll"))
        self.reg = C.CDLL(str(self.runtime / "ggml.dll"))
        p, size, i64, i32 = C.c_void_p, C.c_size_t, C.c_int64, C.c_int32
        sigs = [
            ("ggml_backend_load", p, C.c_char_p),
            ("ggml_backend_reg_dev_count", size, p),
            ("ggml_backend_reg_dev_get", p, p, size),
            ("ggml_backend_dev_name", C.c_char_p, p),
            ("ggml_backend_dev_description", C.c_char_p, p),
            ("ggml_backend_dev_init", p, p, C.c_char_p),
            ("ggml_backend_reg_get_proc_address", p, p, C.c_char_p),
            ("ggml_backend_free", None, p),
            ("ggml_init", p, InitParams),
            ("ggml_free", None, p),
            ("ggml_new_tensor_2d", p, p, C.c_int, i64, i64),
            ("ggml_new_tensor_3d", p, p, C.c_int, i64, i64, i64),
            ("ggml_quantize_chunk", size, C.c_int, p, p, i64, i64, i64, p),
            ("ggml_row_size", size, C.c_int, i64),
            ("ggml_nbytes", size, p),
            ("ggml_mul_mat_id", p, p, p, p, p),
            ("ggml_backend_supports_op", C.c_bool, p, p),
            ("ggml_new_graph_custom", p, p, size, C.c_bool),
            ("ggml_build_forward_expand", None, p, p),
            ("ggml_backend_alloc_ctx_tensors", p, p, p),
            ("ggml_backend_alloc_ctx_tensors_from_buft", p, p, p),
            ("ggml_backend_dev_buffer_type", p, p),
            ("ggml_backend_buffer_free", None, p),
            ("ggml_backend_tensor_set", None, p, p, size, size),
            ("ggml_backend_tensor_get", None, p, p, size, size),
            ("ggml_backend_graph_compute", C.c_int, p, p),
            ("ggml_backend_synchronize", None, p),
        ]
        for name, res, *args in sigs:
            fn = getattr(self.base, name, None) or getattr(self.reg, name)
            fn.restype = res
            fn.argtypes = args
            setattr(self, name.removeprefix("ggml_"), fn)

        self.reg_handle = self.backend_load(os.fsencode(dll_path.resolve(strict=True)))
        if not self.reg_handle:
            raise RuntimeError(f"Failed to load {dll_path}")
        self.dev = self.backend_reg_dev_get(self.reg_handle, 0)
        self.desc = self.backend_dev_description(self.dev).decode()
        self.backend = self.backend_dev_init(self.dev, None)
        if not self.backend:
            raise RuntimeError("Failed to init CPU backend")

        # Set threads
        set_nt_ptr = self.backend_reg_get_proc_address(self.reg_handle, b"ggml_backend_set_n_threads")
        if set_nt_ptr:
            self.set_n_threads = C.CFUNCTYPE(None, C.c_void_p, C.c_int)(set_nt_ptr)
            self.set_n_threads(self.backend, n_threads)

        # Extra bufts (CPU_REPACK)
        self.repack_buft = None
        get_extra_ptr = self.backend_reg_get_proc_address(self.reg_handle, b"ggml_backend_dev_get_extra_bufts")
        if get_extra_ptr:
            fn = C.CFUNCTYPE(C.POINTER(C.c_void_p), C.c_void_p)(get_extra_ptr)
            arr = fn(self.dev)
            if arr and arr[0]:
                self.repack_buft = arr[0]

    def run_mmid(self, dtype_code: int, k: int, m: int, n_exp: int, n_used: int, n_tok: int,
                 is_down: bool, weights, activations, ids_buf, use_repack: bool,
                 warmup: int = 3, repeats: int = 15, n_threads: int = 8):
        if hasattr(self, "set_n_threads"):
            self.set_n_threads(self.backend, n_threads)
        ctx = self.init(InitParams(4 * 1024 * 1024, None, True))
        buf_w = None
        buf_rest = None
        try:
            as_t = self.new_tensor_3d(ctx, dtype_code, k, m, n_exp)
            # Allocate weights separately if using repack buft
            ctx_rest = self.init(InitParams(4 * 1024 * 1024, None, True))
            try:
                b_ne1 = n_used if is_down else 1
                b_t = self.new_tensor_3d(ctx_rest, 0, k, b_ne1, n_tok)  # F32
                ids_t = self.new_tensor_2d(ctx_rest, 26, n_used, n_tok)  # I32 = 26
                c_t = self.mul_mat_id(ctx_rest, as_t, b_t, ids_t)
                graph = self.new_graph_custom(ctx_rest, 64, False)
                self.build_forward_expand(graph, c_t)

                buft_w = self.repack_buft if (use_repack and self.repack_buft) else self.backend_dev_buffer_type(self.dev)
                buf_w = self.backend_alloc_ctx_tensors_from_buft(ctx, buft_w)
                buf_rest = self.backend_alloc_ctx_tensors(ctx_rest, self.backend)
                if not buf_w or not buf_rest:
                    raise RuntimeError("Tensor allocation failed")
                self.backend_tensor_set(as_t, weights, 0, C.sizeof(weights))
                self.backend_tensor_set(b_t, activations, 0, C.sizeof(activations))
                self.backend_tensor_set(ids_t, ids_buf, 0, C.sizeof(ids_buf))

                for _ in range(warmup):
                    rc = self.backend_graph_compute(self.backend, graph)
                    if rc != 0:
                        raise RuntimeError(f"graph compute failed rc={rc}")
                times = []
                for _ in range(repeats):
                    t0 = time.perf_counter()
                    rc = self.backend_graph_compute(self.backend, graph)
                    if rc != 0:
                        raise RuntimeError(f"graph compute failed rc={rc}")
                    times.append((time.perf_counter() - t0) * 1e3)
                out = (C.c_float * (m * n_used * n_tok))()
                self.backend_tensor_get(c_t, out, 0, C.sizeof(out))
                return out, times
            finally:
                if buf_rest:
                    self.backend_buffer_free(buf_rest)
                self.free(ctx_rest)
        finally:
            if buf_w:
                self.backend_buffer_free(buf_w)
            self.free(ctx)


REPO_ROOT = Path(__file__).resolve().parents[3]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime", type=Path, default=Path(rf"{REPO_ROOT}\runtime-opt-vulkan"))
    ap.add_argument("--dll", type=Path, default=Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll"))
    ap.add_argument("--ref-dll", type=Path, default=None)
    ap.add_argument("--repack", action="store_true")
    ap.add_argument("--threads", type=int, default=8)
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()

    api = GGMLCpu(args.runtime, args.dll, args.threads)
    ref_api = GGMLCpu(args.runtime, args.ref_dll, args.threads) if args.ref_dll else None
    print(f"Loaded: {args.dll.name} ({api.desc}), repack={args.repack}, threads={args.threads}")

    # Qwen4 MoE shapes:
    # gate/up: k=2048, m=512, n_exp=256, n_used=8 (is_down=False)
    # down:    k=512,  m=2048, n_exp=256, n_used=8 (is_down=True)
    types = [("Q4_K", 12), ("Q6_K", 14)]
    shapes = [
        ("gate_up", 2048, 512, False),
        ("down",    512, 2048, True),
    ]
    n_exp = 256
    n_used = 8
    rng = random.Random(42)

    # Pre-generate deterministic weights once per (shape, type) using small fast random fill
    results = []
    for sname, k, m, is_down in shapes:
        # Quantize 16 distinct experts and tile to 256 so startup is <2s while full 256-expert footprint (144/210 MiB) is real!
        raw16 = (C.c_float * (16 * m * k))(*(rng.uniform(-0.5, 0.5) for _ in range(16 * m * k)))
        for tname, tcode in types:
            if args.repack and tname == "Q6_K":
                continue  # x86 repack not supported for Q6_K
            exp_bytes = api.row_size(tcode, k) * m
            q16 = C.create_string_buffer(exp_bytes * 16)
            api.quantize_chunk(tcode, raw16, q16, 0, 16 * m, k, None)
            w_all = C.create_string_buffer(exp_bytes * n_exp)
            for e in range(0, n_exp, 16):
                C.memmove(C.addressof(w_all) + e * exp_bytes, C.addressof(q16), exp_bytes * 16)

            for n_tok in [1, 2, 16, 64, 512, 1024]:
                b_ne1 = n_used if is_down else 1
                act = (C.c_float * (k * b_ne1 * n_tok))(*(rng.uniform(-1.0, 1.0) for _ in range(k * b_ne1 * n_tok)))
                # Pick distinct 8 experts per token (uniform across 256)
                ids_list = []
                for t in range(n_tok):
                    chosen = rng.sample(range(n_exp), n_used)
                    ids_list.extend(chosen)
                ids_buf = (C.c_int32 * len(ids_list))(*ids_list)
                uniq_exp = len(set(ids_list))
                reps = 25 if n_tok <= 2 else (10 if n_tok <= 64 else 5)
                warm = 5 if n_tok <= 2 else 2

                out, times = api.run_mmid(tcode, k, m, n_exp, n_used, n_tok, is_down,
                                          w_all, act, ids_buf, args.repack,
                                          warmup=warm, repeats=reps, n_threads=args.threads)
                med_ms = statistics.median(times)
                min_ms = min(times)
                bytes_touched = uniq_exp * exp_bytes
                bw_gbs = (bytes_touched / (med_ms / 1e3)) / 1e9
                flops = 2.0 * m * k * n_used * n_tok
                gflops = flops / (med_ms / 1e3) / 1e9

                nmse = None
                max_abs = None
                if ref_api:
                    ref_out, _ = ref_api.run_mmid(tcode, k, m, n_exp, n_used, n_tok, is_down,
                                                  w_all, act, ids_buf, False,
                                                  warmup=1, repeats=1, n_threads=args.threads)
                    diff = [a - b for a, b in zip(ref_out, out)]
                    denom = sum(a * a for a in ref_out) or 1e-30
                    nmse = sum(d * d for d in diff) / denom
                    max_abs = max(abs(d) for d in diff)

                row = {
                    "shape": sname, "type": tname, "n_tok": n_tok, "uniq_exp": uniq_exp,
                    "repack": args.repack, "threads": args.threads,
                    "med_ms": round(med_ms, 4), "min_ms": round(min_ms, 4),
                    "eff_bw_gbs": round(bw_gbs, 2), "gflops": round(gflops, 2),
                    "nmse": nmse, "max_abs": max_abs,
                }
                results.append(row)
                chk = f" nmse={nmse:.2e} max={max_abs:.2e}" if nmse is not None else ""
                print(f"{sname:7s} {tname:4s} tok={n_tok:4d} uniq={uniq_exp:3d} | med={med_ms:7.3f} ms (min={min_ms:7.3f}) | BW={bw_gbs:6.2f} GB/s | {gflops:6.1f} GFLOP/s{chk}", flush=True)

    if args.out:
        args.out.write_text(json.dumps(results, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
