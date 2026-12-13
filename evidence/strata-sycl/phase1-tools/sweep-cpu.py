from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import subprocess,time,re,json
root=Path(__file__).resolve().parents[1]
out=root/'logs/cpu-oracle'
out.mkdir(exist_ok=True)
exe=Path.cwd()/'oracle.exe'
model=root.parent/'models/OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf'
def layer(l):
    args=[str(v) for i in range(256) for v in (l,i)]
    r=subprocess.run([str(exe),str(model),*args],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=180)
    (out/f'layer-{l:02d}.log').write_bytes(r.stdout)
    assert r.returncode in (0,1),r.returncode
    data=re.findall(r'layer=(\d+) expert=(\d+) exact=(\d+) native/float=(\S+) ggml/float=(\S+) native/ggml=(\S+) quant_input_mismatch=(\d+) quant_hidden_mismatch=(\d+) grouped_down/single=(\S+)',r.stdout.decode(errors="replace"))
    assert [(int(row[0]),int(row[1])) for row in data]==[(l,e) for e in range(256)]
    print('layer',l,'exact',sum(int(row[2]) for row in data),flush=True)
    return data
t=time.monotonic()
with ThreadPoolExecutor(3) as pool: rows=sum(list(pool.map(layer,range(40))),[])
mismatch=[r for r in rows if r[2]!='1' or r[6]!='0' or r[7]!='0' or float(r[5])!=0]
over=[r for r in rows if float(r[3])>=.03]
s=dict(n=len(rows),values=len(rows)*2048*3,mismatched_cases=len(mismatch),mismatch=mismatch[:30],
       over_three_percent=over,max_down_group_diff=max(float(r[8]) for r in rows),elapsed_s=time.monotonic()-t)
(out/'results.json').write_text(json.dumps(s,indent=2),encoding='utf-8')
print(json.dumps(s)[:1300])
raise SystemExit(int(bool(mismatch)))
