"""Step 5.4: Zero-eviction production llama-server A/B (131K + mmproj-f16 + MTP n_max=1 + --reasoning off).
Compares bulletproof zero-spill configs (fits inside <=14.5 GiB even with 1.6 GiB desktop VRAM active):
  - base_nc22_orig          (original production baseline: stock DLL, nc22, ub1024, tb12, no draft flags)
  - base_nc23_d64_ub1024    (zero-spill stock DLL apples-to-apples reference)
  - opt_nc23_d64_ub1024_t8  (Zen5 DLL, nc23, d64, ub1024, tb8 pin)
  - opt_nc23_d64_ub1024_t12 (Zen5 DLL, nc23, d64, ub1024, tb12 pin)
  - base_nc22_d64_ub512     (zero-spill stock DLL at nc22 + ub512)
  - opt_nc22_d64_ub512_t8   (Zen5 DLL, nc22, d64, ub512, tb8 pin)
  - opt_nc22_d64_ub512_t12  (Zen5 DLL, nc22, d64, ub512, tb12 pin)
  - opt_nc22_d64_ub768_t12  (Zen5 DLL, nc22, d64, ub768, tb12 pin)
"""
import json
import shutil
import time
from pathlib import Path

import step5_3_vram_ab as S


def run_ub(label, cpu_dll, ncmoe, ub, tb, extra_args):
    # Patch -ub via extra_args? llama-server uses the last -ub passed on CLI, so append ["-ub", str(ub)]!
    return S.run_one(label, cpu_dll, ncmoe, tb, ["-ub", str(ub)] + extra_args)


REPO_ROOT = Path(__file__).resolve().parents[3]

def main():
    d64 = ["-ctkd", "q8_0", "-ctvd", "q8_0", "--spec-draft-n-ubatch", "64"]
    pin8 = ["-C", "0x5555", "-Cb", "0x5555", "--poll", "50", "--poll-batch", "50"]
    pin12 = ["-C", "0x5555", "-Cb", "0xFFFF", "--poll", "50", "--poll-batch", "0"]

    plan = [
        ("base_nc23_d64_u1024_r1", S.CPU_BASE, 23, 1024, 12, d64),
        ("opt_nc23_d64_u1024_t12", S.CPU_NEW,  23, 1024, 12, d64 + pin12),
        ("opt_nc23_d64_u1024_t8",  S.CPU_NEW,  23, 1024,  8, d64 + pin8),
        ("base_nc22_d64_u512_r1",  S.CPU_BASE, 22,  512, 12, d64),
        ("opt_nc22_d64_u512_t12",  S.CPU_NEW,  22,  512, 12, d64 + pin12),
        ("opt_nc22_d64_u512_t8",   S.CPU_NEW,  22,  512,  8, d64 + pin8),
        ("opt_nc22_d64_u768_t12",  S.CPU_NEW,  22,  768, 12, d64 + pin12),
        # Interleaved round 2 of top contenders + stock zero-spill ref
        ("base_nc23_d64_u1024_r2", S.CPU_BASE, 23, 1024, 12, d64),
        ("opt_nc23_d64_u1024_r2",  S.CPU_NEW,  23, 1024, 12, d64 + pin12),
        ("opt_nc22_d64_u512_r2",   S.CPU_NEW,  22,  512, 12, d64 + pin12),
    ]
    results = []
    try:
        for label, dll, nc, ub, tb, extra in plan:
            results.append(run_ub(label, dll, nc, ub, tb, extra))
            time.sleep(2)
    finally:
        shutil.copyfile(S.CPU_BASE, S.CPU_TARGET)
        print(f"Restored baseline DLL (sha={S.sha(S.CPU_TARGET)})", flush=True)

    out_path = Path(rf"{REPO_ROOT}\cpu-zen5\logs\step5_4_clean_ab.json")
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"Saved {out_path}", flush=True)


if __name__ == "__main__":
    main()
