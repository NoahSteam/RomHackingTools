import mcs, numpy as np
import os
D = os.environ.get("SF3_TRACE_DIR", "states")  # folder holding s000.mc ... s149.mc and times.txt
a,b=mcs.load(D + "/s015.mc"),mcs.load(D + "/s019.mc")
v15=np.frombuffer(a["VDP1/VRAM"],np.uint8); v19=np.frombuffer(b["VDP1/VRAM"],np.uint8)
cv=[bytes(v19[o:o+32]) for o in range(0,0x80000-32,32) if (v19[o:o+32]!=v15[o:o+32]).any() and len(set(v19[o:o+32].tolist()))>8]
for k in ("MAIN/WorkRAML","MAIN/WorkRAMH","CDB/Buffers->Data"):
    m=b[k]; print(k, sum(1 for c in cv if c in m), "of", len(cv))
s7,s6=mcs.load(D + "/s007.mc"),mcs.load(D + "/s006.mc")
x=np.frombuffer(s7["MAIN/WorkRAML"],np.uint8)[0xE8000:0xF2000]; print("2E8000 at 12.6s, first bytes", x[:48].tobytes().hex())
