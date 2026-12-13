"""Check the opt-in v7 index against all 120 routed tensors. No payload copy."""
from inspect_gguf import DEFAULT_MODEL, ROOT, GGUFFile
from types import SimpleNamespace
import iq_pack
from pathlib import Path
import sys
src = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else DEFAULT_MODEL
g = GGUFFile(src)
model = SimpleNamespace(files=[g], paths=[src], where={t.name:(g,t,None,src) for t in g.tensors})
old = iq_pack.expert_layout(model, src)
assert isinstance(old, str) and "gate and up differ" in old, old
got = iq_pack.expert_layout(model, src, mixed_gu=True)
assert not isinstance(got, str), got
layout, index, count, total = got
rows = index.splitlines()
assert len(rows) == 41 and rows[0].startswith("# strata native experts v7:") and count == 256
pos = mixed = 0
for layer, line in enumerate(rows[1:]):
    fields = list(map(int, line.split()))
    assert len(fields) == 9 and fields[0] == layer and fields[4] == pos
    size = 0
    for role, name in enumerate(("gate","up","down")):
        t = model.where[f"blk.{layer}.ffn_{name}_exps.weight"][1]
        assert fields[1+role] == t.type_id and fields[6+role] == g.data_start + t.offset
        size += t.expected_bytes()
    assert size == fields[5] * count
    mixed += fields[1] != fields[2]
    pos += size
assert mixed == 11 and pos == total
dst = ROOT / "tmp" / "mixed-index"
dst.mkdir(exist_ok=True, parents=True)
(dst / "native_experts.txt").write_text(index,encoding="utf-8")
print("PASS: v3 rejects as before, v7 layers=40 mixed=11 tensors=120 experts=10240 bytes=", total)
