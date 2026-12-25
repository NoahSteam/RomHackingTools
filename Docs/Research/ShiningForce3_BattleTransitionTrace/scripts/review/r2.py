import os
import pickle,hashlib,struct,zlib,lzma
import numpy as np
S=pickle.load(open("S.pkl","rb"))
T=[float(l.split()[1]) for l in open(os.environ.get("SF3_TRACE_DIR", "states") + "/times.txt")]
A=lambda n,k: np.frombuffer(S[n][k],np.uint8)
ids=sorted(S)
def runs(mask,gap=64):
    idx=np.nonzero(mask)[0]; r=[]
    for i in idx:
        if r and i-r[-1][1]<=gap: r[-1][1]=i
        else: r.append([i,i])
    return [(a,b+1) for a,b in r]
# --- claim 1
s0=A(0,"SCSP/RAM")
ever=np.zeros(0x80000,bool); first={}
print("== claim1: diffs vs s000 by region (0-2000,2000-5000,5000-A000,A000-54000,54000-64000,64000-80000)")
R=[(0,0x2000),(0x2000,0x5000),(0x5000,0xA000),(0xA000,0x54000),(0x54000,0x64000),(0x64000,0x80000)]
last=None
for n in ids:
    d=A(n,"SCSP/RAM")!=s0
    c=[int(d[a:b].sum()) for a,b in R]
    if n<=40 or c[3] or (c[5]!=last): print("%03d %6.1f %s %s"%(n,T[n],c,"" if S[n]['ok'] else "(trunc)"))
    last=c[5]
    if n<=28: ever|=d
print("bytes ever changed s000..s028 in 0-A000:",int(ever[:0xA000].sum()), "runs>=256:",[("%05X-%05X"%r) for r in runs(ever[:0xA000],16) if r[1]-r[0]>=256])
print("bytes NEVER changed in ring 54000-64000 s0..28:",int((~ever[0x54000:0x64000]).sum()))
# consecutive-state full-turnover of ring
for n in (1,15,16,17,18,19):
    p=ids[ids.index(n)-1]; d=A(n,"SCSP/RAM")[0x54000:0x64000]!=A(p,"SCSP/RAM")[0x54000:0x64000]; print(" ring changed %03d vs %03d: %d of 65536"%(n,p,d.sum()))
# first change outside
for n in ids:
    d=A(n,"SCSP/RAM")!=s0; d[:0xA000]=0; d[0x54000:0x64000]=0
    if d.any():
        print("first outside change at s%03d t=%.1f n=%d"%(n,T[n],d.sum()), ["%05X-%05X"%r for r in runs(d,256)]); break
for n in (32,33,34,35,60,100,149):
    if n in S:
        d=A(n,"SCSP/RAM")!=s0; d[:0xA000]=0; d[0x54000:0x64000]=0
        print(" s%03d outside n=%d span=%d"%(n,d.sum(),sum(b-a for a,b in runs(d,256))), ["%05X-%05X"%r for r in runs(d,256)][:10])
# --- claim 3/4
print("== mprog hashes:",{hashlib.md5(S[n]["SCSP/DSP.MPROG"]).hexdigest()[:6] for n in ids}, "RBP/RBL sets",{S[n]["SCSP/RBP"].hex()+"/"+S[n]["SCSP/RBL"].hex() for n in ids})
mp=np.frombuffer(S[0]["SCSP/DSP.MPROG"],'<u8'); print(" mprog nonzero steps",int((mp!=0).sum()),"of",len(mp)," MWT(bit31? ) steps:",int(((mp>>31)&1).sum()),"MRD(bit30)",int(((mp>>30)&1).sum()))
print("== scu prog hashes:",{hashlib.md5(S[n]["SCU/DSP_ProgRAM"]).hexdigest()[:6] for n in ids})
pr=np.frombuffer(S[0]["SCU/DSP_ProgRAM"],'<u4'); print(" scu prog nonzero words",int((pr!=0).sum()),"first",[hex(x) for x in pr[:12]])
print(" PC set",{S[n]["SCU/DSP.PC"][0] for n in ids}," State set",{S[n]["SCU/DSP.State"].hex() for n in ids})
prev=None; line=[]
for n in ids:
    h=hashlib.md5(S[n]["SCU/&DSP.DataRAM[0][0]"]).hexdigest()[:4]
    if n<=40: line.append("%03d:%s"%(n,h))
print(" data:"," ".join(line))
hs=[hashlib.md5(S[n]["SCU/&DSP.DataRAM[0][0]"]).hexdigest()[:4] for n in ids]
print(" distinct data hashes overall",len(set(hs)),"of",len(hs), "nonzero data words s0",int((np.frombuffer(S[0]["SCU/&DSP.DataRAM[0][0]"],'<u4')!=0).sum()))
# --- claim 5
print("== WRAM-L progression")
wl=[n for n in ids if "MAIN/WorkRAML" in S[n] and n<=34]
for p,n in zip(wl,wl[1:]):
    d=A(n,"MAIN/WorkRAML")!=A(p,"MAIN/WorkRAML")
    if d.any(): print(" %03d->%03d (%.1f->%.1f) n=%d"%(p,n,T[p],T[n],d.sum()), ["%06X-%06X"%(0x200000+a,0x200000+b) for a,b in runs(d,256) if b-a>=512])
print("== VDP1 progression 14..20")
vv=[n for n in ids if 13<=n<=21]
for p,n in zip(vv,vv[1:]):
    d=A(n,"VDP1/VRAM")!=A(p,"VDP1/VRAM"); print(" %03d->%03d n=%d"%(p,n,d.sum()))
d=A(19,"VDP1/VRAM")!=A(15,"VDP1/VRAM"); print(" 15->19 VDP1 n=",d.sum()); d=A(19,"MAIN/WorkRAML")!=A(15,"MAIN/WorkRAML"); print(" 15->19 WRAML n=",d.sum(), ["%06X-%06X"%(0x200000+a,0x200000+b) for a,b in runs(d,256) if b-a>=1024])
# sound RAM snd outside-routine in 16,17,18
for n in (16,17,18):
    d=A(n,"SCSP/RAM")!=s0; d[:0xA000]=0; d[0x54000:0x64000]=0; print(" s%03d snd outside-routine diff %d; 0-A000 diff %d"%(n,d.sum(),(A(n,"SCSP/RAM")[:0xA000]!=A(15,"SCSP/RAM")[:0xA000]).sum()))
