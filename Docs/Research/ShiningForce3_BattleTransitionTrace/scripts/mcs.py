import gzip,struct
def load(path):
    d=gzip.open(path).read()
    w,h=struct.unpack('<II',d[24:32]); i=32+w*h*3
    out={}
    while i < len(d)-36:
        name=d[i:i+32].split(b'\0')[0].decode(); size=struct.unpack('<I',d[i+32:i+36])[0]
        j=i+36; end=j+size
        while j<end:
            nl=d[j]; nm=d[j+1:j+1+nl].decode('latin1'); sz=struct.unpack('<I',d[j+1+nl:j+5+nl])[0]
            out[name+"/"+nm]=d[j+5+nl:j+5+nl+sz]; j+=5+nl+sz
        i=end
    return out
if __name__=="__main__":
    import sys
    s=load(sys.argv[1])
    for k,v in s.items():
        if len(v)>=1024 or any(t in k.upper() for t in ("DSP","PROG","MPRO","MEMS","COEF")): print(k,len(v))
