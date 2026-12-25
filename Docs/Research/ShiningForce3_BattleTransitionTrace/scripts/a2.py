import mcs, numpy as np, hashlib, struct
import os
D = os.environ.get("SF3_TRACE_DIR", "states")  # folder holding s000.mc ... s149.mc and times.txt
L=lambda i: mcs.load(D + "/s%03d.mc"%i)
S={i:L(i) for i in (0,5,9,13,14,15,19,20,24,26,28,32,33,34,60)}
snd=lambda i: np.frombuffer(S[i]["SCSP/RAM"],np.uint8)
# 1. sound RAM changes vs state 0 outside the routine areas
routine=np.zeros(0x80000,bool); routine[0:0x2000]=1; routine[0x5000:0xA000]=1; routine[0x54000:0x64000]=1
for i in sorted(S):
    d=(snd(i)!=snd(0)); print("snd vs s000: state %03d all=%d outside-routine=%d"%(i,d.sum(),(d&~routine).sum()))
# 2. battle data: WRAM-L blocks that changed 15->19, chunked, searched in sound RAM of pre-battle states
wl15=np.frombuffer(S[15]["MAIN/WorkRAML"],np.uint8); wl19=np.frombuffer(S[19]["MAIN/WorkRAML"],np.uint8)
v15=np.frombuffer(S[15]["VDP1/VRAM"],np.uint8); v19=np.frombuffer(S[19]["VDP1/VRAM"],np.uint8)
def chunks(new,old,n=32):
    out=[]
    for o in range(0,len(new)-n,n):
        c=new[o:o+n]
        if (c!=old[o:o+n]).any() and len(set(c.tolist()))>8: out.append(bytes(c))
    return out
cw=chunks(wl19,wl15); cv=chunks(v19,v15)
print("new battle chunks: WRAM-L %d, VDP1 %d"%(len(cw),len(cv)))
for i in (0,5,9,13,14,15):
    sb=S[i]["SCSP/RAM"]
    hw=sum(1 for c in cw if c in sb); hv=sum(1 for c in cv if c in sb)
    print("state %03d sound RAM holds %d of the WRAM-L chunks, %d of the VDP1 chunks"%(i,hw,hv))
# same chunks found anywhere in WRAM-H before battle (where else could they come from)
for i in (13,15):
    wh=S[i]["MAIN/WorkRAMH"]; wl=S[i]["MAIN/WorkRAML"]
    print("state %03d: chunks already in WRAM-H %d, in WRAM-L %d (VDP1 chunks in WRAM-H %d)"%(i,sum(1 for c in cw if c in wh),sum(1 for c in cw if c in wl),sum(1 for c in cv if c in wh)))
# 3. SCU DSP
for i in sorted(S):
    s=S[i]
    st=struct.unpack('<I',s["SCU/DSP.State"])[0]
    print("SCU DSP state %03d: State=%08X PC=%d End=%d prog=%s data=%s"%(i,st,s["SCU/DSP.PC"][0],s["SCU/DSP.FlagEnd"][0],hashlib.md5(s["SCU/DSP_ProgRAM"]).hexdigest()[:6],hashlib.md5(s["SCU/&DSP.DataRAM[0][0]"]).hexdigest()[:6]))
