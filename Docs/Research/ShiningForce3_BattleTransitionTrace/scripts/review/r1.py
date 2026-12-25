import sys,gzip,zlib,struct,hashlib,pickle,os
import numpy as np
D=os.environ.get("SF3_TRACE_DIR", "states") + "/"
def raw(path):
    b=open(path,'rb').read()
    o=zlib.decompressobj(31)
    try:
        d=o.decompress(b); ok=o.eof
    except Exception as e:
        d=b''; ok=False
    return d,ok
def parse(d):
    w,h=struct.unpack('<II',d[24:32]); i=32+w*h*3
    out={}; secs=[]
    while i+36<=len(d):
        name=d[i:i+32].split(b'\0')[0].decode('latin1'); size=struct.unpack('<I',d[i+32:i+36])[0]
        j=i+36; end=j+size; secs.append((name,size,end<=len(d)))
        lim=min(end,len(d))
        while j<lim:
            # Guard the entry header itself, then reject an entry that runs past its section or the data.
            if j+1>lim or j+5+d[j]>lim: break
            nl=d[j]; nm=d[j+1:j+1+nl].decode('latin1'); sz=struct.unpack('<I',d[j+1+nl:j+5+nl])[0]
            if j+5+nl+sz>lim: break
            out[name+"/"+nm]=d[j+5+nl:j+5+nl+sz]; j+=5+nl+sz
        if j!=end and end<=len(d): print("  MISALIGN",name,j,end)
        i=end
    return out,secs,i,len(d)
KEYS=["SCSP/RAM","SCSP/DSP.MPROG","SCSP/RBP","SCSP/RBL","SCU/DSP_ProgRAM","SCU/&DSP.DataRAM[0][0]","SCU/DSP.PC","SCU/DSP.State","MAIN/WorkRAML","MAIN/WorkRAMH","VDP1/VRAM","CDB/Buffers->Data"]
EXPECT={"SCSP/RAM":0x80000,"SCSP/DSP.MPROG":1024,"SCU/DSP_ProgRAM":1024,"SCU/&DSP.DataRAM[0][0]":1024,"MAIN/WorkRAML":0x100000,"MAIN/WorkRAMH":0x100000,"VDP1/VRAM":0x80000,"CDB/Buffers->Data":470400}
S={}
if __name__!="__main__": raise SystemExit
missing=[]
for n in range(150):
    if not os.path.exists(D+"s%03d.mc"%n): missing.append(n); continue
    d,ok=raw(D+"s%03d.mc"%n)
    if len(d)<64: print(n,"no data"); continue
    out,secs,i,L=parse(d)
    if n in (0,16): print(n,ok,len(d),"hdr",d[:24],struct.unpack('<II',d[24:32]),"end",i,L,[(s[0],s[1]) for s in secs][:40])
    if not ok: print(n,"TRUNC len",len(d),"have:",[k for k in KEYS if k in out])
    # Accept a recovered field only at its expected size: a truncated stream can end mid-entry.
    bad=[k for k in KEYS if k in out and k in EXPECT and len(out[k])!=EXPECT[k]]
    if bad: print(n,"dropped wrong-size fields:",bad)
    S[n]={k:out[k] for k in KEYS if k in out and k not in bad}; S[n]['ok']=ok
pickle.dump(S,open("S.pkl","wb"),4)
print("coverage: %d of 150 states present; missing: %s" % (150-len(missing), missing))
s=S[0]
for k in KEYS: print(k,len(s[k]), s[k][:8].hex() if len(s[k])<=8 else "")
