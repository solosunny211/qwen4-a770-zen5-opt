"""Fast 10s-per-case bisect for greedy logprob delta on short + vision."""
import base64, hashlib, json, os, shutil, socket, subprocess, sys, time, urllib.request
from pathlib import Path
REPO_ROOT = Path(__file__).resolve().parents[3]

sys.path.insert(0, str(REPO_ROOT / "evidence" / "llama-cpp" / "validation"))
import greedy as G

RUNTIME = Path(rf"{REPO_ROOT}\runtime-opt-vulkan")
CPU_TARGET = RUNTIME / "ggml-cpu-zen4.dll"
CPU_BASE = Path(rf"{REPO_ROOT}\cpu-zen5\baseline\ggml-cpu-zen4.dll")
CPU_NEW = Path(rf"{REPO_ROOT}\llama.cpp-build-cpu\bin\ggml-cpu.dll")
MODEL = Path(rf"{REPO_ROOT}\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf")
MMPROJ = Path(rf"{REPO_ROOT}\models\mmproj-OpenUncensored_Qwen4-35B-A3B-Uncensored-f16.gguf")
REF = json.loads(Path(rf"{REPO_ROOT}\cpu-zen5\logs\greedy_step5_base_nc22.json").read_text(encoding="utf-8"))


def probe(label, dll, extra_env=None, tb=12):
    shutil.copyfile(dll, CPU_TARGET)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def call(route, data=None, timeout=180):
        body = json.dumps(data).encode() if data is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{port}{route}", data=body, headers={"Content-Type": "application/json"})
        with opener.open(req, timeout=timeout) as r:
            return json.load(r)

    env = os.environ.copy()
    env["GGML_VK_FORCE_STREAM_K"] = "1"
    if extra_env:
        env.update(extra_env)
    cmd = [
        str(RUNTIME / "llama-server.exe"), "-m", str(MODEL), "--mmproj", str(MMPROJ),
        "-ngl", "99", "-ncmoe", "22", "-c", "4096", "-np", "1", "-fa", "on",
        "-ctk", "q8_0", "-ctv", "q8_0", "-b", "2048", "-ub", "1024",
        "-t", "8", "-tb", str(tb), "--no-op-offload", "--load-mode", "mmap",
        "--lazy-mode", "on", "--reasoning", "off", "--no-warmup", "--no-webui",
        "--host", "127.0.0.1", "--port", str(port),
    ]
    inputs = G.prompts()
    pic = base64.b64encode(G.bands_png()).decode("ascii")
    sampling = {"n_predict": 12, "seed": 20261206, "temperature": 0, "samplers": ["temperature"],
                "n_probs": 3, "post_sampling_probs": False, "ignore_eos": True,
                "return_tokens": True, "cache_prompt": False, "stream": False}
    proc = subprocess.Popen(cmd, cwd=RUNTIME, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        until = time.monotonic() + 120
        while time.monotonic() < until:
            try:
                if call("/health", timeout=1).get("status") == "ok":
                    break
            except Exception:
                pass
            time.sleep(0.3)
        marker = call("/props").get("media_marker")
        out = {}
        for k in ("short", "vision"):
            p = inputs[k] if k == "short" else {"prompt_string": inputs[k].replace("<IMAGE>", marker), "multimodal_data": [pic]}
            r = call("/completion", {"prompt": p, **sampling})
            ref_ids = REF["cases"][k]["tokens"][:12]
            ref_lp = REF["cases"][k]["probabilities"][:12]
            ids = r["tokens"]
            lp = r["completion_probabilities"]
            d0 = abs(ref_lp[0]["logprob"] - lp[0]["logprob"])
            match = (ids == ref_ids)
            out[k] = f"match={match} d0={d0:.5f} text={r['content']!r}"
        print(f"[{label:26s}] short: {out['short']} | vision: {out['vision']}", flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=30)


def main():
    try:
        probe("base_sanity", CPU_BASE)
        probe("new_default", CPU_NEW)
        probe("new_no_tiled", CPU_NEW, {"GGML_CPU_TILED_MM": "0"})
        probe("new_tb8_no_streamk", CPU_NEW, {"GGML_VK_FORCE_STREAM_K": "0"}, tb=8)
    finally:
        shutil.copyfile(CPU_BASE, CPU_TARGET)


if __name__ == "__main__":
    main()
