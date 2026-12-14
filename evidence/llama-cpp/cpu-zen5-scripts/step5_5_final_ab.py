"""Step 5.5: Final 2-round tightly interleaved champion showdown on full production llama-server
(131K + mmproj-f16 + MTP n_max=1 + --reasoning off + STREAM_K=1):
  1. base_nc23_d256_u1024  : Stock Clang ggml-cpu-zen4.dll, ncmoe=23, -tb 12, d256, -ub 1024 (zero-spill stock ref)
  2. opt_nc23_d256_u1024_t8: Zen 5 DLL, ncmoe=23, -t 8 -tb 8 -C 0x5555 -Cb 0x5555, d256, -ub 1024 (buf=14,115 MiB)
  3. opt_nc22_d256_u768_t8 : Zen 5 DLL, ncmoe=22, -t 8 -tb 8 -C 0x5555 -Cb 0x5555, d256, -ub 768  (buf=14,249 MiB)
"""
import json
import shutil
import time
from pathlib import Path

import step5_3_vram_ab as S


REPO_ROOT = Path(__file__).resolve().parents[3]

def main():
    d256 = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "256"]
    pin8 = ["-C", "0x5555", "-Cb", "0x5555", "--poll", "50", "--poll-batch", "50"]

    plan = [
        ("base_nc23_d256_u1024_r1", S.CPU_BASE, 23, 1024, 12, d256),
        ("opt_nc23_d256_u1024_r1",  S.CPU_NEW,  23, 1024,  8, d256 + pin8),
        ("opt_nc22_d256_u768_r1",   S.CPU_NEW,  22,  768,  8, d256 + pin8),
        ("base_nc23_d256_u1024_r2", S.CPU_BASE, 23, 1024, 12, d256),
        ("opt_nc23_d256_u1024_r2",  S.CPU_NEW,  23, 1024,  8, d256 + pin8),
        ("opt_nc22_d256_u768_r2",   S.CPU_NEW,  22,  768,  8, d256 + pin8),
    ]
    results = []
    try:
        for label, dll, nc, ub, tb, extra in plan:
            results.append(S.run_one(label, dll, nc, tb, ["-ub", str(ub)] + extra))
            time.sleep(2)
    finally:
        shutil.copyfile(S.CPU_BASE, S.CPU_TARGET)
        print(f"Restored baseline DLL (sha={S.sha(S.CPU_TARGET)})", flush=True)

    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step5_5_final_ab.json")
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"Saved {out_path}", flush=True)


if __name__ == "__main__":
    main()
