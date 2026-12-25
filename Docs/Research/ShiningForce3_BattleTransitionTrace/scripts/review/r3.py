import pickle,hashlib,struct,zlib,math
import numpy as np
S=pickle.load(open("S.pkl","rb"))
ids=sorted(S)
def sw(b):  # to Saturn big-endian byte order
    return np.frombuffer(b,np.uint8).reshape(-1,2)[:,::-1].tobytes()
BE=lambda n,k: sw(S[n][k])
print("PC!=0 states:",[(n,S[n]["SCU/DSP.PC"][0],S[n]["SCU/DSP.State"].hex()) for n in ids if S[n]["SCU/DSP.PC"][0] or S[n]["SCU/DSP.State"]!=b'\0\0\0\0'])
mp=np.frombuffer(S[0]["SCSP/DSP.MPROG"],'<u8'); print("MPROG MWT(b30)",int(((mp>>30)&1).sum()),"MRD(b29)",int(((mp>>29)&1).sum()),"TABLE b31",int(((mp>>31)&1).sum()))
# text sanity for byte order
w=BE(15,"MAIN/WorkRAMH"); import re
print("ascii in swapped WRAMH:",re.findall(rb'[A-Z0-9_]{5,}\.[A-Z]{3}',w)[:8]); print("ascii in raw:",re.findall(rb'[A-Z0-9_]{5,}\.[A-Z]{3}',S[15]["MAIN/WorkRAMH"])[:8])
snd=BE(0,"SCSP/RAM"); print("snd ascii:",re.findall(rb'[ -~]{8,}',snd)[:12])
def newchunks(new,old,n=32,step=None,lo=0,hi=None):
    step=step or n; out=[]; hi=hi or len(new)
    for o in range(lo,hi-n+1,step):
        c=new[o:o+n]
        if c!=old[o:o+n] and len(set(c))>8: out.append((o,c))
    return out
wl15,wl19=BE(15,"MAIN/WorkRAML"),BE(19,"MAIN/WorkRAML"); v15,v19=BE(15,"VDP1/VRAM"),BE(19,"VDP1/VRAM")
cw=newchunks(wl19,wl15); cv=newchunks(v19,v15); print("new chunks WRAM-L",len(cw),"VDP1",len(cv))
def count(ch,hay): return sum(1 for o,c in ch if c in hay)
for n in (0,9,14,15,16,17,18,19):
    sb=BE(n,"SCSP/RAM"); print(" s%03d sndRAM: wl %d v1 %d"%(n,count(cw,sb),count(cv,sb)))
sb=BE(15,"SCSP/RAM")
for o,c in cw:
    if c in sb: print("  match WRAML %06X snd %05X %s"%(0x200000+o,sb.find(c),c.hex()))
print("VDP1 chunks in s019: WRAM-L %d, WRAM-H %d"%(count(cv,wl19),count(cv,BE(19,"MAIN/WorkRAMH"))))
for n in (14,15,16,17,18,19):
    cd=S[n]["CDB/Buffers->Data"]
    print(" s%03d CD buffers (true order): wl %d v1 %d | raw-LE-vs-CD wl %d v1 %d"%(n,count(cw,cd),count(cv,cd),sum(1 for o,c in cw if sw(c) in cd),sum(1 for o,c in cv if sw(c) in cd)))
allcd=b''.join(S[n]["CDB/Buffers->Data"] for n in range(0,20))
print(" union CD buffers s000-s019: wl %d of %d, v1 %d of %d"%(count(cw,allcd),len(cw),count(cv,allcd),len(cv)))
# short n-gram test for compressed (LZ literal) reuse: 8-byte grams
def grams(ch,n=8): 
    g=set()
    for o,c in ch:
        for i in range(0,len(c)-n+1,n):
            x=c[i:i+n]
            if len(set(x))>=6: g.add(x)
    return g
def gset(b,n=8):
    a=np.frombuffer(b,np.uint8); v=np.lib.stride_tricks.sliding_window_view(a,n); return set(v.view('S%d'%n).ravel().tolist()) if False else {b[i:i+n] for i in range(len(b)-n+1)}
gw=grams(cw); gv=grams(cv)
for name,b in (("snd A000-54000",sb[0xA000:0x54000]),("snd 64000-80000",sb[0x64000:]),("snd 0-A000",sb[:0xA000]),("WRAM-H s15",BE(15,"MAIN/WorkRAMH")),("CD union",allcd)):
    gs=gset(b); print(" 8-gram hits in %s: wl %d/%d v1 %d/%d"%(name,len(gw&gs),len(gw),len(gv&gs),len(gv)))
# structure of unchanged sound RAM
print("== sound RAM structure (4K blocks, BE order): zlib ratio, byte entropy, 8bit-PCM smooth, 16bit-PCM smooth")
a=np.frombuffer(sb,np.uint8)
def ent(x):
    c=np.bincount(x,minlength=256)/len(x); c=c[c>0]; return float(-(c*np.log2(c)).sum())
rows=[]
for o in range(0,0x80000,0x1000):
    x=a[o:o+0x1000]; z=len(zlib.compress(x.tobytes(),9))/4096
    s8=x.view(np.int8).astype(int); r8=np.abs(np.diff(s8)).mean()/(np.abs(s8-s8.mean()).mean()+1e-9)
    s16=x.view('>i2').astype(int); r16=np.abs(np.diff(s16)).mean()/(np.abs(s16-s16.mean()).mean()+1e-9)
    rows.append((o,z,ent(x),r8,r16,int((x==0).sum())))
def cls(r):
    o,z,e,r8,r16,zc=r
    if zc>4000: return '.'
    if r16<0.6: return 'W'   # 16-bit pcm like
    if r8<0.6: return 'B'    # 8-bit pcm like
    if e>7.8 and z>0.97: return 'H'  # high entropy
    return '?'
s=''.join(cls(r) for r in rows)
for i in range(0,128,16): print(" %05X %s"%(i*0x1000,s[i:i+16]))
for r in rows:
    if cls(r) in 'H?': print("  %05X z=%.2f ent=%.2f r8=%.2f r16=%.2f zeros=%d"%r)
tot=lambda lo,hi: len(zlib.compress(sb[lo:hi],9))/(hi-lo)
print("zlib ratio A000-54000 %.2f, 64000-80000 %.2f"%(tot(0xA000,0x54000),tot(0x64000,0x80000)))
