import os,zlib,struct,pickle
import numpy as np
D=os.environ.get("SF3_TRACE_DIR", "states") + "/"
def load(n):
    d=zlib.decompressobj(31).decompress(open(D+"s%03d.mc"%n,'rb').read())
    w,h=struct.unpack('<II',d[24:32]); i=32+w*h*3; out={}
    while i+36<=len(d):
        name=d[i:i+32].split(b'\0')[0].decode('latin1'); size=struct.unpack('<I',d[i+32:i+36])[0]; j=i+36; end=j+size
        while j<min(end,len(d)):
            nl=d[j]; nm=d[j+1:j+1+nl].decode('latin1'); sz=struct.unpack('<I',d[j+1+nl:j+5+nl])[0]
            out[name+"/"+nm]=d[j+5+nl:j+5+nl+sz]; j+=5+nl+sz
        i=end
    return out
s=load(0)
print([(k,len(v)) for k,v in s.items() if k.startswith("SCSP/")][:80])
sw=lambda b: np.frombuffer(b,np.uint8).reshape(-1,2)[:,::-1].tobytes()
snd=sw(s["SCSP/RAM"])
for o in range(0x400,0x580,16): print("%05X %s"%(o,snd[o:o+16].hex(' ')))
