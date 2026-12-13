"""Compare deterministic ggml MUL_MAT output with the local Zen4 CPU backend."""
import argparse
import ctypes as C
import hashlib
import json
import math
import os
from pathlib import Path
import random
import statistics
import time


class InitParams(C.Structure):
    _fields_ = [("mem_size", C.c_size_t), ("mem_buffer", C.c_void_p), ("no_alloc", C.c_bool)]


class GGML:
    def __init__(self, runtime):
        self.runtime = runtime.resolve(strict=True)
        self.dll_search = os.add_dll_directory(str(self.runtime))
        self.base = C.CDLL(str(self.runtime / "ggml-base.dll"))
        self.reg = C.CDLL(str(self.runtime / "ggml.dll"))
        p, size, i64 = C.c_void_p, C.c_size_t, C.c_int64
        signatures = [
            ("ggml_backend_load", p, C.c_char_p),
            ("ggml_backend_reg_dev_count", size, p),
            ("ggml_backend_reg_dev_get", p, p, size),
            ("ggml_backend_dev_name", C.c_char_p, p),
            ("ggml_backend_dev_description", C.c_char_p, p),
            ("ggml_backend_dev_init", p, p, C.c_char_p),
            ("ggml_backend_free", None, p),
            ("ggml_init", p, InitParams),
            ("ggml_free", None, p),
            ("ggml_new_tensor_2d", p, p, C.c_int, i64, i64),
            ("ggml_quantize_chunk", size, C.c_int, p, p, i64, i64, i64, p),
            ("ggml_row_size", size, C.c_int, i64),
            ("ggml_nbytes", size, p),
            ("ggml_mul_mat", p, p, p, p),
            ("ggml_backend_supports_op", C.c_bool, p, p),
            ("ggml_new_graph_custom", p, p, size, C.c_bool),
            ("ggml_build_forward_expand", None, p, p),
            ("ggml_backend_alloc_ctx_tensors", p, p, p),
            ("ggml_backend_buffer_free", None, p),
            ("ggml_backend_tensor_set", None, p, p, size, size),
            ("ggml_backend_tensor_get", None, p, p, size, size),
            ("ggml_backend_graph_compute", C.c_int, p, p),
            ("ggml_backend_synchronize", None, p),
        ]
        for name, result, *arguments in signatures:
            fn = getattr(self.base, name, None) or getattr(self.reg, name)
            fn.restype = result
            fn.argtypes = arguments
            setattr(self, name.removeprefix("ggml_"), fn)

    def backend(self, dll_name, required_description):
        reg = self.backend_load(os.fsencode(self.runtime / dll_name))
        if not reg:
            raise RuntimeError(f"cannot load {dll_name}")
        for index in range(self.backend_reg_dev_count(reg)):
            dev = self.backend_reg_dev_get(reg, index)
            name = self.backend_dev_name(dev).decode()
            description = self.backend_dev_description(dev).decode()
            if required_description.lower() in description.lower():
                backend = self.backend_dev_init(dev, None)
                if backend:
                    return backend, f"{name} ({description})"
        raise RuntimeError(f"no matching device in {dll_name} for {required_description!r}")

    def evaluate(self, backend, dtype, dims, weights, activations, repeats):
        m, n, k = dims
        ctx = self.init(InitParams(2 * 1024 * 1024, None, True))
        if not ctx:
            raise RuntimeError("cannot initialize ggml context")
        buf = None
        try:
            a = self.new_tensor_2d(ctx, dtype, k, m)
            b = self.new_tensor_2d(ctx, 0, k, n)
            c = self.mul_mat(ctx, a, b)
            if not self.backend_supports_op(backend, c):
                raise RuntimeError("MUL_MAT unsupported")
            graph = self.new_graph_custom(ctx, 64, False)
            self.build_forward_expand(graph, c)
            buf = self.backend_alloc_ctx_tensors(ctx, backend)
            if not buf:
                raise RuntimeError("tensor allocation failed")
            for tensor, data in [(a, weights), (b, activations)]:
                assert self.nbytes(tensor) == C.sizeof(data)
                self.backend_tensor_set(tensor, data, 0, C.sizeof(data))
            durations = []
            for i in range(repeats + 1):
                start = time.perf_counter()
                rc = self.backend_graph_compute(backend, graph)
                if rc:
                    raise RuntimeError(f"graph compute failed with status {rc}")
                self.backend_synchronize(backend)
                if i:
                    durations.append(time.perf_counter() - start)
            output = (C.c_float * (m * n))()
            assert self.nbytes(c) == C.sizeof(output)
            self.backend_tensor_get(c, output, 0, C.sizeof(output))
            return output, durations
        finally:
            if buf:
                self.backend_buffer_free(buf)
            self.free(ctx)


def floats(rng, count):
    return (C.c_float * count)(*(rng.uniform(-1, 1) for _ in range(count)))


def run(args):
    api = GGML(args.runtime)
    cpu, cpu_name = api.backend("ggml-cpu-zen4.dll", "")
    gpu, gpu_name = (cpu, cpu_name) if args.cpu_only else api.backend("ggml-vulkan.dll", "A770")
    tests = []
    result = {"target": gpu_name, "reference": cpu_name, "runtime": str(api.runtime),
              "cpu_only": args.cpu_only, "tests": tests}
    shapes = {"small": (128, 128, 256), "ragged": (137, 129, 512),
              "prefill": (512, 512, 2048)}
    types = {"f16": 1, "q4_0": 2, "q8_0": 8, "q4_K": 12, "q6_K": 14}
    for shape in args.shapes:
        dims = shapes[shape]
        m, n, k = dims
        rng = random.Random(21087)
        raw = floats(rng, m * k)
        act = floats(rng, n * k)
        for dtype in args.types:
            print(f"Testing {dtype} {shape} {dims}", flush=True)
            code = types[dtype]
            weights = C.create_string_buffer(api.row_size(code, k) * m)
            assert api.quantize_chunk(code, raw, weights, 0, m, k, None) == C.sizeof(weights)
            reference, _ = api.evaluate(cpu, code, dims, weights, act, 0)
            candidate, timings = api.evaluate(gpu, code, dims, weights, act, args.repeats)
            finite = all(map(math.isfinite, reference)) and all(map(math.isfinite, candidate))
            nmse = maximum = None
            if finite:
                diff = [ref - val for ref, val in zip(reference, candidate)]
                nmse = sum(x*x for x in diff) / sum(x*x for x in reference)
                maximum = max(map(abs, diff))
            seconds = statistics.median(timings)
            entry = {"dtype": dtype, "shape": shape, "m_n_k": dims,
                     "target_sha256": hashlib.sha256(candidate).hexdigest(),
                     "cpu_sha256": hashlib.sha256(reference).hexdigest(),
                     "finite": finite, "nmse": nmse, "max_abs": maximum,
                     "pass": finite and nmse <= 5e-4, "warm_ms": [t*1e3 for t in timings],
                     "median_host_timed_gflops": 2*m*n*k / seconds / 1e9}
            tests.append(entry)
            args.output.write_text(json.dumps(result, indent=2), encoding="utf-8")
            print(json.dumps(entry), flush=True)
    if not args.cpu_only:
        api.backend_free(gpu)
    api.backend_free(cpu)
    return all(case["pass"] for case in tests)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--types", nargs="+", choices=["f16", "q4_0", "q8_0", "q4_K", "q6_K"], default=["f16", "q4_0", "q8_0", "q4_K", "q6_K"])
    parser.add_argument("--shapes", nargs="+", choices=["small", "ragged", "prefill"], default=["small", "ragged", "prefill"])
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--cpu-only", action="store_true", help="smoke-test the harness without loading the Vulkan DLL")
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("--repeats must be >= 1")
    raise SystemExit(0 if run(args) else 1)
