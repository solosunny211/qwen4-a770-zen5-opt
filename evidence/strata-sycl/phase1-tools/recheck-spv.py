import re,sys,os,subprocess,struct
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
base=Path(__file__).resolve().parents[1]
td=base/'tmp'/'engine-spv'
ocloc=Path('C:/Program Files (x86)/Intel/oneAPI/ocloc/latest/bin/ocloc.exe')
def kernel(f):
 b=f.read_bytes()
 for i in range(20,len(b),4):
  if b[i:i+2]==b'\x0f\0':return b[i+12:].split(b'\0')[0].decode(errors='replace')
 return ''
def check(f,mode):
 opts=['-options','-cl-fp32-correctly-rounded-divide-sqrt','-options','-cl-intel-greater-than-4GB-buffer-required','-internal_options','-cl-intel-fp64-gen-emu']
 if mode=='noemu':opts=opts[:-2]
 if mode=='noopt':opts+=['-options','-cl-opt-disable']
 if mode=='nobig':opts[2:4]=[]
 if mode=='nofp':opts[:2]=[]
 if mode=='plain':opts=[]
 if mode=='combined':opts=['-options','-cl-fp32-correctly-rounded-divide-sqrt -cl-intel-greater-than-4GB-buffer-required']+opts[-2:]
 if mode.startswith('igc='):opts[-1]+=' -igc_opts "'+mode[4:]+'"'
 a=subprocess.run([str(ocloc),'-output',f.stem+'-test.out','-file',f.name,'-output_no_suffix','-spirv_input','-device','acm-g10']+opts,cwd=td,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
 if a.returncode:
  err=next((l[:100] for l in a.stdout.decode(errors='replace').splitlines() if 'error' in l.lower()),'unspecified')
  print(mode,'FAIL',f.name,err,kernel(f)[:170],flush=True)
 return int(a.returncode!=0)
if __name__=='__main__':
 files=[td/Path(x).name for x in (td/'order.txt').read_text().splitlines()]
 if sys.argv[1].isdigit(): files=files[:int(sys.argv[1])]
 else:
  logs=(base/'logs'/sys.argv[1]).read_text(encoding='utf8',errors='replace')
  failed=set(re.findall(r'generate-[\da-f]+-[\da-f]+\.spv',logs))
  files=[f for f in files if f.name in failed]
 with ThreadPoolExecutor(3) as pool:
  for mode in sys.argv[2:]:
   print(mode,'failures',sum(pool.map(lambda f:check(f,mode),files)),len(files))
