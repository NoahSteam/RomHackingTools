import os
import pickle,struct
import numpy as np
S=pickle.load(open("S.pkl","rb")); ids=sorted(S)
T=[float(l.split()[1]) for l in open(os.environ.get("SF3_TRACE_DIR", "states") + "/times.txt")]
sw=lambda b: np.frombuffer(b,np.uint8).reshape(-1,2)[:,::-1].tobytes()
BE=lambda n,k: sw(S[n][k])
def mp(n):
    s=BE(n,"SCSP/RAM"); o=0x500; r=[]
    while s[o]!=0xff and o<0x600:
        a,b=struct.unpack('>II',s[o:o+8]); r.append("%02X@%05X+%05X%s"%(a>>24,a&0xFFFFF,b&0xFFFFF,'L' if b>>31 else '-')); o+=8
    return r
m0=mp(0); print(m0)
for n in ids:
    m=mp(n)
    if m!=m0: print("map differs first at s%03d"%n,m); break
print("s149",mp(149)==m0, mp(149))
def newchunks(new,old,n=32,lo=0,hi=None):
    hi=hi or len(new); return [new[o:o+n] for o in range(lo,hi-n+1,n) if new[o:o+n]!=old[o:o+n] and len(set(new[o:o+n]))>8]
wl15,wl19=BE(15,"MAIN/WorkRAML"),BE(19,"MAIN/WorkRAML")
cw=newchunks(wl19,wl15)
print("battle WRAM-L chunks present in CD buffers per state:",[(n,round(T[n],1),sum(1 for c in cw if c in S[n]["CDB/Buffers->Data"])) for n in range(0,20)])
# per-region share from CD
for lo,hi in ((0x90000,0xA3800),(0xB8000,0xBE000),(0xD0000,0xD6800),(0xE8000,0xED000)):
    c=newchunks(wl19,wl15,lo=lo,hi=hi); cd=b''.join(S[n]["CDB/Buffers->Data"] for n in range(13,20)); v=BE(19,"VDP1/VRAM")
    print(" region %06X-%06X: %d chunks, %d verbatim in CD bufs, %d also in VDP1"%(0x200000+lo,0x200000+hi,len(c),sum(1 for x in c if x in cd),sum(1 for x in c if x in v)))
# the walk-up load at s007
c7=newchunks(BE(7,"MAIN/WorkRAML"),BE(6,"MAIN/WorkRAML")); cd=b''.join(S[n]["CDB/Buffers->Data"] for n in range(0,9))
print("s006->s007 WRAM-L 2E8000 load: %d chunks, %d in CD bufs s0-8, %d in sndRAM, in VDP1@s8 %d, in WRAM-H s7 %d"%(len(c7),sum(1 for x in c7 if x in cd),sum(1 for x in c7 if x in BE(6,"SCSP/RAM")),sum(1 for x in c7 if x in BE(8,"VDP1/VRAM")),sum(1 for x in c7 if x in BE(7,"MAIN/WorkRAMH"))))
w7=BE(7,"MAIN/WorkRAML"); print(" 2E8000:",w7[0xE8000:0xE8040].hex()); 
import re; print(" strings:",re.findall(rb'[A-Z0-9_]{4,}\.[A-Z]{3}',BE(7,"MAIN/WorkRAMH"))[:20], re.findall(rb'[A-Z0-9_]{4,}\.[A-Z]{3}',BE(19,"MAIN/WorkRAMH"))[:20])
# slot sample addresses seen
sa=set()
for n in ids:
    r=np.frombuffer(S[n].get("SCSP/SlotRegs",b''),'<u2')
print("ring: MDEC etc n/a")
