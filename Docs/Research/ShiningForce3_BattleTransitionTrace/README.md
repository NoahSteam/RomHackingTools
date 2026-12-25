# Shining Force III: does a battle preload models through the sound chip?

A trace of one transition from the tactical map into a 3D close-up battle and back. It was made
for the Shining Force III deep-dive video on 2026-12-25. It was then re-checked by an
independent reviewer model (Claude Fable) against the raw save states.

## The claim tested

A SEGA SATURN, SHIRO! article says that while a unit moves up to an enemy, the game preloads the
close-up battle models into the sound system, meaning the SCSP's 512 KB sound RAM. The article
gives no source. On SegaXtreme, Knight0fDragon says from reverse engineering that this is not
true: the models load into low work RAM and are decompressed on the fly.

## Method

- Mednafen (the Saturn Explorer build) replayed a recorded input movie of one turn in the Quonos
  graveyard battle, starting from a fan-made save (G.Buster, 2021 Halloween battles pack).
  - G.Buster walks up and ends his turn.
  - A Kyon-shi attacks, and the 3D close-up plays.
  - "G.Buster was defeated" appears, and play returns to the map.
- [`scripts/trace.ps1`](scripts/trace.ps1) saved a full Mednafen state about every 1.6 s for
  237 s, 150 states in all. It rotates through state slots 1–4 and copies each one out at once.
  [`data/times.txt`](data/times.txt) gives each state's time since playback began.
- Each state holds:
  - sound RAM (512 KB)
  - the SCSP DSP program (MPROG) and its echo-buffer registers (RBP and RBL)
  - the SCU DSP's program RAM and data RAM
  - low and high work RAM
  - VDP1 VRAM
  - the CD block's sector buffers
- [`scripts/mcs.py`](scripts/mcs.py) parses the state format. The file is gzip. A 32-byte header
  gives the preview size at bytes 24–31, followed by the preview, then sections. Each section is
  a 32-byte name and a u32 size, followed by entries of a u8 name length, the name, a u32 size
  and the data.
- **Byte order.** Mednafen stores its 16-bit RAMs (sound RAM, work RAM and VDP1) byte-swapped. It
  does not swap the CD buffers. Comparisons among the swapped RAMs are unaffected. Anything
  compared with the CD buffers has to be swapped first.
- 13 states were copied while Mednafen was still writing them, so their gzip is truncated. The
  review scripts recover them by streaming zlib. All 13 yield sound RAM, the DSPs, VDP1 and the
  CD buffers, and 11 of the 13 yield low work RAM.

The save states themselves (269 MB) are not in the repo, because they hold game memory. Every
number below can be reproduced from them with the scripts. Set `SF3_TRACE_DIR` to the states'
folder.

**Timeline of this run:**

| Time | Scene |
|---|---|
| until 33 s | walk-up on the map |
| 33–35 s | fade to black |
| by 42 s | the 3D close-up is on screen |
| about 50 s | fade out |
| 55 s | back on the map |

## Measured

1. **Sound RAM held no battle data.** Outside two areas that change in every state, sound RAM was
   byte-identical from the first state through the close-up and the return to the map (s000 to
   s028, including the recovered states).
   - 0x00000–0x0A000 is the sound driver's work area. Only 3,191 bytes in it ever changed through
     s028, and 0x2000–0x5000 never changed.
   - 0x54000–0x64000 is the SCSP DSP's echo ring buffer: RBP = 0x2A × 8 KB = 0x54000, and RBL = 2
     means 32K words, or 64 KB. About 65,000 of its 65,536 bytes turn over between consecutive
     states.
   - The first change outside those areas comes after the battle, at 59.0 s (s029), at
     0x7C000–0x7DFEA. Next come 0x7083E–0x75DBC at s033 and 0x6A800–0x6AEE2 at s034, about 30 KB
     in all. Nothing changes after that, through s149.
2. **None of the fighters' data was in sound RAM.**
   - The close-up added 3,116 new 32-byte blocks to VDP1. None of them was in sound RAM in any
     state from s000 to s019.
   - It added 3,367 new blocks to low work RAM. Two of them were in sound RAM, at 0x4879 and
     0x4883, inside the driver area. Both are plain counting tables (0x18, 0x19, 0x1A …).
   - At 8 bytes the result is the same: 0 of 6,184 work-RAM 8-grams and 0 of 3,523 VDP1 8-grams
     occur anywhere in sound RAM. The CD buffers hold 3,488 of the 6,184.
3. **The SCSP DSP program never changed.** All 150 states have the same MPROG hash, and RBP and RBL
   stay constant.
4. **The SCU DSP program never changed.** Its program RAM has the same hash in all 150 states, so
   it was loaded before the trace began.
   - Its data RAM differs between every pair of consecutive states on the map.
   - It is identical in all 12 states from s015 to s026 (35.2–52.6 s), the fade, the close-up and
     the fade back.
   - Most snapshots caught the DSP stopped at PC 0. One, s125 on the map, caught it running at
     PC 138.
5. **The battle data lands in low work RAM.** Between s015 (black screen) and s019 (close-up),
   these areas of low work RAM were rewritten, 144,701 bytes in all:

   | Area | Size |
   |---|---|
   | 0x290000–0x2A37FD | 77 KB |
   | 0x2B8000–0x2BE000 | 24 KB |
   | 0x2D0000–0x2D6800 | 26 KB |
   | 0x2E8000–0x2ED000 | 20 KB |

   - In the same interval, 173,804 bytes of VDP1 VRAM changed.
   - 936 of the 3,116 new VDP1 blocks (30%) also sit verbatim in low work RAM, all of them in
     0x290000–0x2A37FD.
   - On the way back to the map, 0x290000–0x2A37FD and 0x2B8000–0x2BE000 are rewritten again,
     along with 0x2C4030–0x2CE200.
6. **The data comes from the CD during the fade.** 1,577 of the 3,367 new low-work-RAM blocks
   (47%) are verbatim in the CD buffers, compared in matching byte order.
   - The match count rises from 454 (s014) to 872 (s015, 35.2 s) to 1,379 (s016, 37.2 s).
   - 0x2B8000 and 0x2E8000 are about 92% verbatim from the CD, so they are stored uncompressed.
   - 0x290000 (textures) is 24% verbatim and 0x2D0000 is 21%, so those are decompressed after
     loading.
   - 856 matching blocks were already in the CD buffers at s000. They are either stale from an
     earlier battle or were read before the trace began; the snapshots cannot tell which.
7. **Load timing.**
   - VDP1 had 153 KB of its change by s016 (37.2 s).
   - Low work RAM had 136 KB by s017 and the last 11 KB (0x2A0000–0x2A37FD) by s018.
8. **The sound driver's own table, at sound RAM 0x500, accounts for all of sound RAM:**
   - tone banks at 0x0B000 (+0x34000), 0x3F000 (+0x13000) and 0x70800 (+0xB800)
   - sequences at 0x52000, 0x64040, 0x66C00 and 0x6A800
   - the DSP program at 0x53AC0
   - DSP work RAM at 0x54000 (+0x10040), which confirms the ring buffer independently
   - an unloaded type-4 buffer at 0x7C000 (+0x4000)

   The changes at 59–68 s are exactly that type-4 buffer, tone bank 2 and sequence 3. In other
   words, the music is swapped after the fight.
9. **The static parts of sound RAM look like audio.** Most 4 KB blocks are smooth, the way 16-bit
   PCM is. The high-entropy blocks (0x1A000–0x25000) have a high-byte entropy of 6.7–6.9 bits and a
   low-byte entropy of 7.97–7.99 bits, which is the signature of 16-bit PCM, not of compressed
   data.
10. **A walk-up load does exist, but into low work RAM.** 37 KB lands at 0x2E8000–0x2F135C between
    10.7 and 12.6 s. None of it is in sound RAM, and the close-up load later overwrites it. What it
    is has not been identified.

## Inferred

- For this transition, the "battle models are preloaded into sound RAM" claim does not hold. The
  battle data is read from the CD during the fade to black, after the walk-up. It lands in low
  work RAM, partly verbatim and partly decompressed, and VDP1 is reloaded at the same time.
- This fits Knight0fDragon's description, except that this run shows four areas of low work RAM,
  not two.
- The SCU DSP works on the map and does no observable work during the close-up, judged by its
  frozen data RAM. That supports the video's line "In town and in battle, it's idle. On the
  graveyard map, it wakes up."

## Not covered

- **Which processor or DMA wrote anything.** Snapshots show what changed, not who wrote it.
- **Anything that came and went inside one 1.6 s step,** and anything before s000 (0.3 s into the
  replay).
- **Other battles and other fighters.** This is one transition. It does not prove the game never
  uses sound RAM this way.
- **What reads the SCU DSP's output,** the small green and blue glow on the graveyard map. Finding
  that needs a read or write watch, not snapshots.

## Files

| File | What it does |
|---|---|
| `scripts/trace.ps1` | Takes the snapshots. Pass `-Disc`, `-MednafenDir` and `-OutDir`. Expects the input movie in Mednafen movie slot 9. |
| `scripts/mcs.py` | Mednafen state parser. Use it on complete states only. |
| `scripts/diff.py`, `a2.py`, `a3.py`, `a4.py` | The first analysis: per-state diffs, the sound-RAM search, load ranges and texture staging. These do not swap bytes and do not recover truncated states. |
| `scripts/review/r1.py` … `r6.py` | The review's re-analysis. Covers truncated-state recovery, the byte-order-aware CD comparison, the driver's area map and the entropy checks. `r1.py` builds a cache (`S.pkl`) that the others read. |
| `data/times.txt` | State index and seconds since playback started. |
| `data/diff.txt` | Output of `diff.py`. |
