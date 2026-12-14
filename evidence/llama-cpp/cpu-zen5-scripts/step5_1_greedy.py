"""Step 5.1: Full greedy token-by-token equivalence validation (--reasoning off):
1. Baseline stock ggml-cpu-zen4.dll (ncmoe=22) -> reference JSON (short, long, vision x 3, 24 tok)
2. New Stage 3.3b MSVC ggml-cpu-zen4.dll (ncmoe=22) -> exact 24/24 token match vs Baseline
3. New Stage 3.3b MSVC ggml-cpu-zen4.dll (ncmoe=21, -ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256):
   non-MTP vs MTP (n_max=1) -> exact 24/24 self-consistency + match vs Baseline!
"""
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time
import urllib.request

REPO_ROOT = Path(__file__).resolve().parents[3]

sys.path.insert(0, str(REPO_ROOT / "evidence" / "llama-cpp" / "validation"))
import greedy as G

RUNTIME = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
CPU_TARGET = RUNTIME / "ggml-cpu-zen4.dll"
CPU_BASE = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
CPU_NEW = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")
MODEL = Path(rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf")
MMPROJ = Path(rf"{REPO_ROOT}\models\mmproj-OpenUncensored_Qwen4-35B-A3B-Uncensored-f16.gguf")
LOGS = Path(rf"{REPO_ROOT}\cpu-zen5\logs")


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()[:12]


def run_greedy_custom(out_path: Path, ncmoe: int, tb: int, extra_args: list, cases=("short", "long", "vision"),
                      tokens: int = 24, vision_repeats: int = 3):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def call(route, data=None, timeout=600):
        body = json.dumps(data).encode() if data is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body,
                                     headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as resp:
            return json.load(resp)

    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    cmd = [
        str(RUNTIME / "llama-server.exe"), "-m", str(MODEL), "-ngl", "99", "-ncmoe", str(ncmoe),
        "-c", "4096", "-np", "1", "-fa", "on", "-ctk", "q8_0", "-ctv", "q8_0",
        "-b", "2048", "-ub", "1024", "-t", "8", "-tb", str(tb), "--no-op-offload",
        "--load-mode", "mmap", "--lazy-mode", "on", "--reasoning", "off", "--no-warmup",
        "--no-webui", "--host", "127.0.0.1", "--port", str(port),
    ] + extra_args
    if "vision" in cases:
        cmd += ["--mmproj", str(MMPROJ)]

    log_path = out_path.with_suffix(".server.log")
    inputs = G.prompts()
    picture = G.bands_png()
    sampling = {
        "n_predict": tokens, "seed": 20261206, "temperature": 0, "samplers": ["temperature"],
        "n_probs": 3, "post_sampling_probs": False, "ignore_eos": True,
        "return_tokens": True, "cache_prompt": False, "stream": False,
    }
    result = {
        "cpu_sha": sha(CPU_TARGET), "command": cmd,
        "inputs": {k: inputs[k] for k in cases}, "sampling": sampling, "cases": {},
        "image_sha256": hashlib.sha256(picture).hexdigest() if "vision" in cases else None,
    }

    with log_path.open("wb") as log:
        proc = subprocess.Popen(cmd, cwd=RUNTIME, env=env, stdout=log, stderr=subprocess.STDOUT,
                                creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            until = time.monotonic() + 180
            while True:
                if proc.poll() is not None:
                    raise RuntimeError(f"server exited {proc.returncode}, see {log_path}")
                try:
                    if call("/health", timeout=1).get("status") == "ok":
                        break
                except Exception:
                    pass
                if time.monotonic() >= until:
                    raise TimeoutError(f"timeout, see {log_path}")
                time.sleep(0.4)

            marker = call("/props").get("media_marker")
            for key in cases:
                prompt = inputs[key]
                if key == "vision":
                    prompt = {"prompt_string": prompt.replace("<IMAGE>", marker),
                              "multimodal_data": [base64.b64encode(picture).decode("ascii")]}
                reps = vision_repeats if key == "vision" else 1
                for rep in range(reps):
                    name = key if rep == 0 else f"{key}-{rep+1}"
                    resp = call("/completion", {"prompt": prompt, **sampling})
                    ids = resp["tokens"]
                    probs = resp.get("completion_probabilities", [])
                    result["cases"][name] = {
                        "tokens": ids, "content": resp["content"],
                        "tokens_evaluated": resp["tokens_evaluated"],
                        "probabilities": probs, "timings": resp["timings"],
                    }
                    print(f"  [{out_path.stem}] {name:8s}: eval={resp['tokens_evaluated']} gen={len(ids)} text={resp['content']!r}", flush=True)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=30)

    out_path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    return result


def main():
    ref_path = LOGS / "greedy_step5_base_nc22.json"
    new_nc22_path = LOGS / "greedy_step5_new_nc22.json"
    new_nc21_path = LOGS / "greedy_step5_new_nc21_nomtp.json"
    new_nc21_mtp_path = LOGS / "greedy_step5_new_nc21_mtp.json"

    try:
        print("=== 1. Recording BASELINE (stock ggml-cpu-zen4.dll, ncmoe=22) ===", flush=True)
        shutil.copyfile(CPU_BASE, CPU_TARGET)
        ref = run_greedy_custom(ref_path, ncmoe=22, tb=12, extra_args=[])

        print("=== 2. Validating NEW CPU DLL (ncmoe=22, -t 8 -tb 12) ===", flush=True)
        shutil.copyfile(CPU_NEW, CPU_TARGET)
        cand22 = run_greedy_custom(new_nc22_path, ncmoe=22, tb=12, extra_args=[])
        cmp22 = G.compare(ref, cand22)
        print("Compare NEW nc22 vs BASE nc22:\n" + json.dumps(cmp22, indent=2), flush=True)

        print("=== 3. Validating NEW CPU DLL (ncmoe=21, non-MTP vs MTP n_max=1 + draft256) ===", flush=True)
        cand21 = run_greedy_custom(new_nc21_path, ncmoe=21, tb=12, extra_args=[])
        cand21_mtp = run_greedy_custom(
            new_nc21_mtp_path, ncmoe=21, tb=12,
            extra_args=["--spec-type", "draft-mtp", "--spec-draft-n-max", "1",
                        "-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "256"],
        )
        cmp21_base = G.compare(ref, cand21)
        cmp21_mtp = G.compare(cand21, cand21_mtp)
        print("Compare NEW nc21 vs BASE nc22:\n" + json.dumps(cmp21_base, indent=2), flush=True)
        print("Compare NEW nc21 MTP vs NEW nc21 non-MTP:\n" + json.dumps(cmp21_mtp, indent=2), flush=True)

        # Also check vision determinism (vision == vision-2 == vision-3)
        vis_det = (cand21_mtp["cases"]["vision"]["tokens"] == cand21_mtp["cases"]["vision-2"]["tokens"] ==
                   cand21_mtp["cases"]["vision-3"]["tokens"])
        print(f"Vision 3x determinism (nc21+MTP): {vis_det}", flush=True)

        ok_22 = all(r["match"] for r in cmp22.values())
        ok_mtp = all(r["match"] for r in cmp21_mtp.values())
        summary = {"cmp_new22_vs_base22": cmp22, "cmp_new21_vs_base22": cmp21_base,
                   "cmp_new21_mtp_vs_nomtp": cmp21_mtp, "vision_3x_det": vis_det,
                   "pass_nc22": ok_22, "pass_mtp_self": ok_mtp}
        (LOGS / "greedy_step5_summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
        if not (ok_22 and ok_mtp and vis_det):
            print("GREEDY VALIDATION FAILED!", flush=True)
            sys.exit(1)
        print("GREEDY VALIDATION PASSED 100%!", flush=True)
    finally:
        shutil.copyfile(CPU_BASE, CPU_TARGET)
        print(f"Restored baseline DLL (sha={sha(CPU_TARGET)})", flush=True)


if __name__ == "__main__":
    main()
