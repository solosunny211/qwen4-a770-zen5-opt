"""Read the pinned Strata catalog locally. No network or model reads."""
from pathlib import Path
import csv
import json
import subprocess
import sys
root = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(root / 'src' / 'terminal'))
from strata_control import qwen4_family as family, qwen4_fit as fit

gib = 1 << 30
rev = subprocess.check_output(['git', '-C', root / 'src', 'rev-parse', 'HEAD'], text=True).strip()
out = root / 'logs'
out.mkdir(exist_ok=True)
rows = []
for name, row in family.GGUF_QUANTS.items():
    ple = family.gguf_ple_kind(name)
    a, b = row['shard1'][1], family.GGUF_PLE_SHARDS[ple][1]
    assert fit.gguf_trunk_bytes(name) == a and fit.gguf_ple_bytes(name) == b
    assert 'sycl' in row.get('backends', family.BACKENDS)
    rows.append(dict(build=name, container='GGUF', model_bytes=a, ple=ple, ple_bytes=b,
                     model_and_ple_bytes=a+b, GiB=round((a+b)/gib, 4),
                     catalog_extra_GB=row['extra_gb'],
                     with_catalog_extra_GiB=round((a+b+row['extra_gb']*1e9)/gib, 3),
                     control_mtp_fetch_B=fit.gguf_mtp_fetch_bytes(name),
                     sycl='GGUF', ref=row.get('revision', family.GGUF_REVISION),
                     first_sha256=row['shard1'][2], ple_sha256=family.GGUF_PLE_SHARDS[ple][2]))
for name in family.BUILDS:
    for ple, b in fit.PLE_BYTES.items():
        a = fit.BUILD_BYTES[name]
        rows.append(dict(build=name, container='.strata', model_bytes=a, ple=ple, ple_bytes=b,
                         model_and_ple_bytes=a+b, GiB=round((a+b)/gib, 4), catalog_extra_GB=None,
                         with_catalog_extra_GiB=None, control_mtp_fetch_B=fit.MTP_BYTES,
                         sycl='tier-capable build required', ref='strata-engine/Qwen4-35B-A3B-Strata',
                         first_sha256=None, ple_sha256=None))
assert len(rows)==16
with (out/'model-sizes.csv').open('w', newline='', encoding='utf-8-sig') as f:
    wr=csv.DictWriter(f, fieldnames=list(rows[0]))
    wr.writeheader()
    wr.writerows(rows)
data = dict(commit=rev, source='terminal/strata_control/qwen4_family.py + qwen4_fit.py',
            scope='Files only. No optional MTP fetch, tokenizer, projection, build, conversion or temporary files in the byte totals. Catalog extra and UD MTP fetch are estimates.',
            optional_tier_tokenizer_bytes=sum(x[0] for x in family.TOKENIZER_FILES.values()),
            entries=rows)
(out/'model-sizes.json').write_text(json.dumps(data, indent=2)+'\n',encoding='utf8')
for r in rows:
    print(f"{r['build']:18} {r['model_bytes']:>15,} {r['ple']:7} {r['ple_bytes']:>15,} {r['model_and_ple_bytes']:>15,} {r['GiB']:8.4f} {str(r['with_catalog_extra_GiB']):>7}")
