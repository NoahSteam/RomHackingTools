import pickle,numpy as np
S=pickle.load(open("S.pkl","rb"))
a=np.frombuffer(S[0]["SCSP/RAM"],np.uint8).reshape(-1,2)[:,::-1].reshape(-1)
rng=np.random.default_rng(0)
def ent(x):
    c=np.bincount(x,minlength=256)/len(x); c=c[c>0]; return float(-(c*np.log2(c)).sum())
print("uniform random 4K entropy ref %.2f"%ent(rng.integers(0,256,4096).astype(np.uint8)))
for lo,hi in ((0x1A000,0x1E000),(0x1F000,0x25000),(0x42000,0x50000),(0x64040,0x6A800)):
    x=a[lo:hi]; s=x.view(np.int8).astype(int); h=np.bincount((s+128),minlength=256)
    print("%05X-%05X ent %.2f  frac |s8|<32: %.2f (uniform=0.25)  std %.1f  even-byte ent %.2f odd-byte ent %.2f lag1 corr8 %.2f lag2 %.2f"%(lo,hi,ent(x),(abs(s)<32).mean(),s.std(),ent(x[0::2]),ent(x[1::2]),np.corrcoef(s[:-1],s[1:])[0,1],np.corrcoef(s[:-2],s[2:])[0,1]))
