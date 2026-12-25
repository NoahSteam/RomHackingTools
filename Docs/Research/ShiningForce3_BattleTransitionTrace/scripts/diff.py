import mcs, hashlib, glob, numpy as np
import os
D = os.environ.get("SF3_TRACE_DIR", "states")  # folder holding s000.mc ... s149.mc and times.txt
fs=sorted(glob.glob(D + "/s*.mc")); T=[float(l.split()[1]) for l in open(D + "/times.txt")]
K={"snd":"SCSP/RAM","mprog":"SCSP/DSP.MPROG","scup":"SCU/DSP_ProgRAM","scud":"SCU/&DSP.DataRAM[0][0]","wl":"MAIN/WorkRAML","wh":"MAIN/WorkRAMH","v1":"VDP1/VRAM"}
prev=None; rows=[]
def rng(a,b,blk=0x1000):
    x=np.frombuffer(a,np.uint8)!=np.frombuffer(b,np.uint8); n=int(x.sum())
    blocks=np.nonzero(x.reshape(-1,blk).any(1))[0]
    # merge into ranges
    r=[];
    for bi in blocks:
        if r and r[-1][1]==bi: r[-1][1]=bi+1
        else: r.append([bi,bi+1])
    return n, ",".join("%05X-%05X"%(s*blk,e*blk) for s,e in r[:6])+("…" if len(r)>6 else "")
for i,f in enumerate(fs):
    try: s=mcs.load(f)
    except Exception: print('%03d bad state (copied mid-write)'%i); continue
    c={k:s[v] for k,v in K.items()}
    h=lambda b: hashlib.md5(b).hexdigest()[:6]
    line="%03d %6.1f mprog=%s scuprog=%s scuPC=%d"%(i,T[i],h(c["mprog"]),h(c["scup"]),s["SCU/DSP.PC"][0])
    if prev:
        for k in ("snd","wl","wh","v1"):
            n,r=rng(prev[k],c[k]); line+=" | %s %6d %s"%(k,n,r if k in("snd","wl") else "")
    print(line); prev=c
