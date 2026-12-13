"""Negative tests run with the local mixed-index CPU test binary."""
import os
from pathlib import Path
import subprocess
import sys
root = Path(__file__).resolve().parents[1]
valid = (root / "tmp/mixed-index/native_experts.txt").read_text(encoding="utf-8")
tmp = root / "tmp/invalid-mixed-index"
tmp.mkdir(exist_ok=True)
exe = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "build-a770/native_arithmetic_parity.exe"
def test(name, edit, expect):
    lines = valid.splitlines()
    edit(lines)
    (tmp / "native_experts.txt").write_text("\n".join(lines) + "\n", encoding="utf8")
    r = subprocess.run([exe], env={**os.environ, "STRATA_TEST_MIXED_INDEX":str(tmp)},
                       capture_output=True, text=True, timeout=20)
    if r.returncode != 1 or expect not in r.stderr:
        raise RuntimeError((name, r.returncode, r.stderr[:300]))
    print(name, "PASS", r.stderr.strip().splitlines()[-1][:130])
def setcol(lines, i, col, value):
    row = lines[i].split()
    row[col] = str(value)
    lines[i] = " ".join(row)
test("future version", lambda x:x.__setitem__(0,x[0].replace("v7:","v8:")), "is v8")
test("corrupt size", lambda x:setcol(x, 40, 5, 3088383), "blob is")
test("unsupported type", lambda x:setcol(x, 40, 2, 255), "invalid v7")
test("extra column", lambda x:x.__setitem__(2,x[2]+" 123"), "three single-file")
test("missing offset", lambda x:x.__setitem__(2,x[2].rsplit(" ", 1)[0]), "three single-file")
test("duplicate layer", lambda x:setcol(x, 2, 0, 0), "duplicate")
test("truncated index", lambda x:x.pop(), "missing or not contiguous")
test("invalid pair", lambda x:setcol(x, 1, 2, 8), "unsupported mixed")
