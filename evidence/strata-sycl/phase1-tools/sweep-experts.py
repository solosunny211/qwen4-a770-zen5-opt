"""Exhaustive expert component test, 3 fixed inputs for each (layer, expert), no model service."""
from pathlib import Path
import json, os, re, subprocess, sys, time, statistics, hashlib
from concurrent.futures import ThreadPoolExecutor
ROOT=Path(__file__).resolve().parents[1]
exe=Path.cwd()/'native_expert_parity.exe'
src=ROOT.parent/'models/OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf'
out=ROOT/'logs'/('experts-'+Path.cwd().name+'-final')
out.mkdir(exist_ok=True)
env=dict(os.environ,Q4KQ_PARITY_EMBD="2048", Q4KQ_PARITY_FF="512")
exe_hash=hashlib.sha256(exe.read_bytes()).hexdigest()
start=time.monotonic()
def run(e):
    dst=out/f'{e:03d}.log'
    r=subprocess.run([exe,src,*map(str,range(40))],env=dict(env,STRATA_TEST_EXPERT=str(e)),stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT,timeout=90)
    dst.write_bytes(r.stdout)
    if r.returncode: print('Failure',e,r.returncode,flush=True)
    if r.returncode not in (0,1): raise RuntimeError((e,r.returncode))
    return e
with ThreadPoolExecutor(2) as pool:
    for e in pool.map(run,range(256)):
        if (e+1)%16==0: print(e+1,'experts per layer complete',round(time.monotonic()-start,2),'s',flush=True)
rows=[]
bad=[]
cnt=diff=0
for e in range(256):
    log=(out/f'{e:03d}.log').read_text(encoding='utf-8',errors='replace')
    assert "A770" in log and f"expert {e}\n" in log
    match=re.findall(r'layer\s+(\d+)\s+.*?cpu rel (\S+)\s+gpu rel (\S+)\s+cpu-gpu (\S+)\s+(ok|FAIL)',log)
    assert [int(r[0]) for r in match]==list(range(40)),e
    for l,c,g,cg,ok in match:
        rows.append((int(l),e,float(c),float(g),float(cg)))
        if ok!='ok': bad.append(rows[-1])
    fp=re.findall(r'mixed prefill FP16 mismatches (\d+) of (\d+)',log)
    assert len(fp)==11,e
    diff+=sum(int(r[0]) for r in fp)
    cnt+=sum(int(r[1]) for r in fp)
def stats(sample):
    return {k:{'mean':statistics.mean(r[i] for r in sample),'max':max(r[i] for r in sample),
               'max_layer_expert':list(max(sample,key=lambda r:r[i])[:2])}
            for i,k in enumerate(['cpu_vs_ref','gpu_vs_ref','cpu_vs_gpu'],2)}
summary=dict(binary_sha256=exe_hash,GGUF=src.name,entries=len(rows),failed=bad,fp16_checks=cnt,fp16_mismatches=diff,
             all=stats(rows),mixed=stats([r for r in rows if r[0]<10 or r[0]==39]),elapsed_s=time.monotonic()-start)
(out/'results.json').write_text(json.dumps(summary,indent=2),encoding='utf8')
print(json.dumps(summary)[:1500])
sys.exit(int(bool(bad or diff)))
