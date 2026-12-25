# Answers PR #103 review points 1 and 4:
#  (1) search EVERY state s000-s028 (all of sound RAM, ring and driver area included) for battle data,
#      with 8-byte windows at every byte offset of the haystack and stated filters;
#  (4) check no captured state is a stale copy of an earlier slot.
import pickle, hashlib, numpy as np, os, json
S = pickle.load(open("S.pkl", "rb")); ids = sorted(S)
sw = lambda b: np.frombuffer(b, np.uint8).reshape(-1, 2)[:, ::-1].tobytes()
BE = lambda n, k: sw(S[n][k])
# --- (4) duplicates / stale slots
h = {n: {k: hashlib.md5(S[n][k]).hexdigest() for k in ("SCSP/RAM", "MAIN/WorkRAMH", "VDP1/VRAM") if k in S[n]} for n in ids}
dups = [(a, b) for i, a in enumerate(ids) for b in ids[i+1:] if h[a].get("MAIN/WorkRAMH") and h[a] == h[b]]
same_snd_next = [n for n in ids if n + 1 in h and h[n]["SCSP/RAM"] == h[n+1]["SCSP/RAM"]]
print("states identical in sound RAM + WRAM-H + VDP1:", dups)
print("consecutive states with identical sound RAM:", same_snd_next)
print("states whose gzip stream was incomplete:", [n for n in ids if not S[n]["ok"]])
# --- (1) battle data = every byte that changed in WRAM-L / VDP1 between s015 and s019 (or s024->s026 for the return)
def changed_grams(a, b, n=8, min_distinct=3):
    a = np.frombuffer(a, np.uint8); b = np.frombuffer(b, np.uint8)
    idx = np.nonzero(a != b)[0]; g = set(); total = 0
    for o in np.unique(idx - idx % n):
        x = b[o:o+n].tobytes()
        if len(x) == n:
            total += 1
            if len(set(x)) >= min_distinct: g.add(x)
    return g, total
gw, tw = changed_grams(BE(15, "MAIN/WorkRAML"), BE(19, "MAIN/WorkRAML"))
gv, tv = changed_grams(BE(15, "VDP1/VRAM"), BE(19, "VDP1/VRAM"))
print("battle 8-byte grams (aligned, >=3 distinct byte values): WRAM-L %d of %d windows, VDP1 %d of %d" % (len(gw), tw, len(gv), tv))
def grams_all(b, n=8):
    a = np.frombuffer(b, np.uint8)
    v = np.lib.stride_tricks.sliding_window_view(a, n)
    return set(np.ascontiguousarray(v).view("S%d" % n).ravel().tolist())
res = {}
for n in [i for i in ids if i <= 28]:
    hay = grams_all(BE(n, "SCSP/RAM"))
    res[n] = (len(gw & hay), len(gv & hay))
print("per state, battle grams found anywhere in sound RAM (any byte offset):")
print(" ", ", ".join("s%03d %d/%d" % (n, a, b) for n, (a, b) in res.items()))
hits = set()
for n in res:
    hay = grams_all(BE(n, "SCSP/RAM")); hits |= (gw | gv) & hay
print("distinct matching grams across s000-s028:", len(hits))
for x in sorted(hits): print("   ", x.hex(), "found at sound RAM", hex(BE(20, "SCSP/RAM").find(x)) if x in BE(20, "SCSP/RAM") else "(other state)")
# baseline: how often would random 8-grams from WRAM-H (not battle data) match? (chance-match control)
# Control (single state on each side): grams from an unrelated WRAM-H change, s000->s001, searched in
# the sound RAM of one state, s015. It only estimates how often unrelated non-trivial data matches by chance.
ctl, _ = changed_grams(BE(0, "MAIN/WorkRAMH"), BE(1, "MAIN/WorkRAMH"))
print("control (single state): WRAM-H s000->s001 grams found in s015 sound RAM: %d of %d" % (len(ctl & grams_all(BE(15, "SCSP/RAM"))), len(ctl)))
# The walk-up load: low work RAM 0x2E8000-0x2F135C changed between s006 (10.7 s) and s007 (12.6 s).
# Search its changed windows, the same way, in every state's sound RAM from s000 to s028.
gk, tk = changed_grams(BE(6, "MAIN/WorkRAML"), BE(7, "MAIN/WorkRAML"))
print("walk-up s006->s007 WRAM-L grams: %d of %d windows" % (len(gk), tk))
wk = {n: len(gk & grams_all(BE(n, "SCSP/RAM"))) for n in ids if n <= 28}
print("  per state hits:", ", ".join("s%03d %d" % kv for kv in wk.items()))
allk = set()
for n in wk: allk |= gk & grams_all(BE(n, "SCSP/RAM"))
for x in sorted(allk): print("   ", x.hex())
