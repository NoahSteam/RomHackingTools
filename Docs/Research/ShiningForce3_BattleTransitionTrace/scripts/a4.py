import mcs, numpy as np
a,b=mcs.load("st/s015.mc"),mcs.load("st/s019.mc")
v15=np.frombuffer(a["VDP1/VRAM"],np.uint8); v19=np.frombuffer(b["VDP1/VRAM"],np.uint8)
cv=[bytes(v19[o:o+32]) for o in range(0,0x80000-32,32) if (v19[o:o+32]!=v15[o:o+32]).any() and len(set(v19[o:o+32].tolist()))>8]
for k in ("MAIN/WorkRAML","MAIN/WorkRAMH","CDB/Buffers->Data"):
    m=b[k]; print(k, sum(1 for c in cv if c in m), "of", len(cv))
s7,s6=mcs.load("st/s007.mc"),mcs.load("st/s006.mc")
x=np.frombuffer(s7["MAIN/WorkRAML"],np.uint8)[0xE8000:0xF2000]; print("2E8000 at 12.6s, first bytes", x[:48].tobytes().hex())
