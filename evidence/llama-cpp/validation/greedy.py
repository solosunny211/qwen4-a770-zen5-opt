"""Run identical text/image completions on one isolated local server and compare token IDs."""
import argparse
import base64
import hashlib
import json
import math
import os
from pathlib import Path
import socket
import struct
import subprocess
import time
import urllib.error
import urllib.request
import zlib


def bands_png():
    """A reproducible 336-by-336 red/green/blue image with three horizontal bands."""
    def chunk(kind, payload):
        return (struct.pack(">I", len(payload)) + kind + payload +
                struct.pack(">I", zlib.crc32(kind + payload)))
    size = 336
    colors = [bytes(rgb) for rgb in [(225, 20, 30), (25, 190, 50), (20, 50, 225)]]
    rows = b"".join(b"\0" + colors[3*y//size] * size for y in range(size))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", size, size, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def prompts():
    records = "\n".join(
        f"Record {i:02d}: {18 + i%9} red blocks, {22 + i%13} green blocks and {10 + i%7} blue blocks."
        for i in range(48))
    return {
        "short": "A wind turbine generates electricity by converting the kinetic energy of the wind into",
        "long": records + "\nCopy the three counts from record 37 in their original order. Record 37:",
        "vision": "Look at the image.\n<IMAGE>\nName the colors of the three horizontal stripes in order from top to bottom. Answer:",
    }


def compare(reference, candidate):
    if (reference["inputs"] != candidate["inputs"] or
            reference["image_sha256"] != candidate["image_sha256"] or
            reference["sampling"] != candidate["sampling"]):
        raise RuntimeError("input description or sampling configuration changed")
    rows = {}
    if reference["cases"].keys() != candidate["cases"].keys():
        raise RuntimeError("reference and candidate case names differ")
    for key, case in candidate["cases"].items():
        ref = reference["cases"][key]
        a, b = ref["tokens"], case["tokens"]
        common = next((i for i, (left, right) in enumerate(zip(a, b)) if left != right),
                      min(len(a), len(b)))
        max_logprob_delta = max((abs(x["logprob"] - y["logprob"])
                                 for x, y in zip(ref["probabilities"][:common], case["probabilities"][:common])),
                                default=None)
        match = a == b and case["tokens_evaluated"] == ref["tokens_evaluated"]
        rows[key] = {"match": match, "prefix": common, "reference_count": len(a),
                     "candidate_count": len(b), "first_different_ids": None if a == b else [a[common:common+1], b[common:common+1]],
                     "max_abs_chosen_logprob_delta_same_prefix": max_logprob_delta,
                     "prompt_token_counts": [ref["tokens_evaluated"], case["tokens_evaluated"]]}
    return rows


def run(args):
    runtime = args.runtime.resolve(strict=True)
    project = Path(__file__).resolve().parents[2]
    model = project / "models/OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
    mmproj = project / "models/mmproj-OpenUncensored_Qwen4-35B-A3B-Uncensored-f16.gguf"
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    # Bypass the user's proxy for the private, transient loopback test server.
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def call(route, data=None, timeout=600):
        body = json.dumps(data).encode() if data is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body,
                                     headers={"Content-Type": "application/json"})
        try:
            with opener.open(req, timeout=timeout) as response:
                return json.load(response)
        except urllib.error.HTTPError as exc:
            detail = exc.read().decode("utf-8", "replace")
            raise RuntimeError(f"{route} HTTP {exc.code}: {detail}") from exc

    cmd = [str(runtime / "llama-server.exe"), "-m", str(model), "-ngl", "99", "-ncmoe", "22",
           "-c", "4096", "-np", "1", "-fa", "on", "-ctk", "q8_0", "-ctv", "q8_0",
           "-b", "2048", "-ub", "1024", "-t", "8", "-tb", "8", "--no-op-offload",
           "--load-mode", "mmap", "--lazy-mode", "on", "--reasoning", "off", "--no-warmup",
           "--no-webui", "--host", "127.0.0.1", "--port", str(port)]
    if "vision" in args.cases:
        cmd += ["--mmproj", str(mmproj)]
    log_path = args.output.with_suffix(".server.log")
    inputs = prompts()
    picture = bands_png()
    sampling = {"n_predict": args.tokens, "seed": 20261206, "temperature": 0, "samplers": ["temperature"],
                "n_probs": 3, "post_sampling_probs": False, "ignore_eos": True,
                "return_tokens": True, "cache_prompt": False, "stream": False}
    result = {"command": cmd, "ggml_env": {k:v for k,v in os.environ.items() if k.startswith("GGML_VK_")},
              "inputs": {key: inputs[key] for key in args.cases}, "sampling": sampling, "cases": {},
              "image_sha256": hashlib.sha256(picture).hexdigest() if "vision" in args.cases else None}
    def save():
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    with log_path.open("wb") as log:
        proc = subprocess.Popen(cmd, cwd=runtime, stdout=log, stderr=subprocess.STDOUT,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            until = time.monotonic() + 600
            while True:
                if proc.poll() is not None:
                    raise RuntimeError(f"server exited {proc.returncode}, see {log_path}")
                try:
                    if call("/health", timeout=1).get("status") == "ok":
                        break
                except (RuntimeError, OSError):
                    pass
                if time.monotonic() >= until:
                    raise TimeoutError(f"server startup timed out, see {log_path}")
                time.sleep(0.4)
            marker = call("/props").get("media_marker")
            if "vision" in args.cases:
                models = call("/models")
                if not marker or not any("multimodal" in m.get("capabilities", []) for m in models.get("models", [])):
                    raise RuntimeError("server has no multimodal marker/capability")
            for key in args.cases:
                prompt = inputs[key]
                if key == "vision":
                    prompt = {"prompt_string": prompt.replace("<IMAGE>", marker),
                              "multimodal_data": [base64.b64encode(picture).decode("ascii")]}
                repetitions = args.vision_repeats if key == "vision" else 1
                for rep in range(repetitions):
                    name = key if rep == 0 else f"{key}-{rep+1}"
                    print(f"Request {name}", flush=True)
                    response = call("/completion", {"prompt": prompt, **sampling})
                    ids = response["tokens"]
                    probs = response.get("completion_probabilities", [])
                    if (not isinstance(ids, list) or len(ids) < args.tokens or len(probs) != len(ids)
                            or response.get("truncated") or not all(isinstance(i, int) for i in ids)
                            or not all(p.get("id") == i and math.isfinite(p["logprob"]) for p, i in zip(probs, ids))):
                        raise RuntimeError(f"{name}: invalid token/probability record, see {log_path}: "
                                           f"n_tokens={len(ids)}, n_probs={len(probs)}, truncated={response.get('truncated')}")
                    result["cases"][name] = {"tokens": ids, "content": response["content"],
                                             "tokens_evaluated": response["tokens_evaluated"],
                                             "probabilities": probs, "timings": response["timings"]}
                    save()
                    print(f"{name}: prompt={response['tokens_evaluated']}, generated={len(ids)}", flush=True)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=30)
    if args.reference:
        ref = json.loads(args.reference.read_text(encoding="utf-8"))
        result["comparison"] = compare(ref, result)
        save()
        print(json.dumps(result["comparison"], indent=2))
        return all(row["match"] for row in result["comparison"].values())
    return True


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--cases", nargs="+", choices=["short", "long", "vision"], default=["short", "long", "vision"])
    parser.add_argument("--tokens", type=int, default=24)
    parser.add_argument("--vision-repeats", type=int, default=3)
    args = parser.parse_args()
    if args.tokens < 1 or args.vision_repeats < 1:
        parser.error("positive --tokens and --vision-repeats are required")
    raise SystemExit(0 if run(args) else 1)
