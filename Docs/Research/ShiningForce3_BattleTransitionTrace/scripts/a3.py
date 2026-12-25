import mcs, numpy as np
import os
D = os.environ.get("SF3_TRACE_DIR", "states")  # folder holding s000.mc ... s149.mc and times.txt
L=lambda i: mcs.load(D + "/s%03d.mc"%i)
a,b,c,d=L(15),L(19),L(24),L(26)
print([ (k,v.hex()) for k,v in a.items() if k.startswith("SCSP/") and len(v)<=4 and any(t in k for t in ("RBP","RBL","RB","DSP.RWAddr","MDEC"))])
def ranges(x,y,gap=256):
    x=np.frombuffer(x,np.uint8);y=np.frombuffer(y,np.uint8); idx=np.nonzero(x!=y)[0]
    r=[]
    for i in idx:
        if r and i-r[-1][1]<=gap: r[-1][1]=i
        else: r.append([i,i])
    return [(s,e+1) for s,e in r if e-s>=1024]
print("WRAM-L 15->19 (into battle):", ["%06X-%06X (%dK)"%(0x200000+s,0x200000+e,(e-s)//1024) for s,e in ranges(a["MAIN/WorkRAML"],b["MAIN/WorkRAML"])])
print("WRAM-L 24->26 (back to map):", ["%06X-%06X (%dK)"%(0x200000+s,0x200000+e,(e-s)//1024) for s,e in ranges(c["MAIN/WorkRAML"],d["MAIN/WorkRAML"])])
print("VDP1 15->19:", ["%05X-%05X (%dK)"%(s,e,(e-s)//1024) for s,e in ranges(a["VDP1/VRAM"],b["VDP1/VRAM"])][:12])
# the 2 chunks that matched sound RAM
wl15=np.frombuffer(a["MAIN/WorkRAML"],np.uint8); wl19=np.frombuffer(b["MAIN/WorkRAML"],np.uint8); sb=a["SCSP/RAM"]
for o in range(0,len(wl19)-32,32):
    ch=wl19[o:o+32]
    if (ch!=wl15[o:o+32]).any() and len(set(ch.tolist()))>8 and bytes(ch) in sb:
        print("match WRAM-L %06X == sound RAM %05X: %s"%(0x200000+o, sb.find(bytes(ch)), bytes(ch).hex()))
# sound RAM after the battle: what are the new pieces
s32,s34=L(28)["SCSP/RAM"],L(34)["SCSP/RAM"]
print("sound RAM 28->34 outside routine:", ["%05X-%05X"%(s,e) for s,e in ranges(s32,s34) if not (s>=0x54000 and e<=0x64000) and s>=0xA000])
