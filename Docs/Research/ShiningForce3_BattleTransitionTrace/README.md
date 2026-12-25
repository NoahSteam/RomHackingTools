# Shining Force III: does a battle preload models through the sound chip?

This is a trace of one transition from the tactical map into a 3D close-up battle and back. It
was made on 2026-12-25 for the Shining Force III deep-dive video. A second model (Claude Fable)
then re-checked it against the raw save states, and ChatGPT reviewed it on PR #103.

**Short answer:** in this recorded battle there is no evidence that the game staged the close-up
models in sound RAM. Sampled sound RAM did not change outside the sound driver's and the sound
DSP's working areas. The battle data showed up in low work RAM and VDP1 memory around the
transition. A brief transfer between snapshots, or different behaviour in other battles, is still
possible.

## The claim tested

- **Sega of America, press release, 22 December 1997.** It lists "Accelerated Gameplay": "By
  funneling the game code through the Sega Saturn's sound chip processor for faster transfer of
  polygons". This is marketing copy. It does not say what data passes through the sound chip, or
  when. ([Sega Retro copy](https://segaretro.org/Press_release:_1997-12-22:_Sega_Adds_%22Shining_Force_III%22_To_Saturn_Line-Up))
- **A SEGA SATURN, SHIRO! article.** It says that while a unit moves up to an enemy, the game
  preloads the close-up battle models into the sound system. The article gives no source.
- **Knight0fDragon on SegaXtreme.** From reverse engineering, he says this is not true: the models
  load into two sections of low work RAM and are decompressed on the fly.
- The last two are as relayed to this investigation. Neither site could be fetched to link or
  quote them here.

This trace tests one concrete reading of the claim: that battle model data sits in SCSP sound RAM
during the walk-up or the transition. It does not test other readings of "funneling through the
sound chip", such as sound-RAM DMA used briefly as a transfer path inside one frame.

## Method

- Mednafen replayed a recorded input movie of one turn in the Quonos graveyard battle. The movie
  starts from a fan-made save, G.Buster from the 2021 Halloween battles pack.
  - G.Buster walks up and ends his turn.
  - A Kyon-shi attacks, and the 3D close-up plays.
  - "G.Buster was defeated" appears, and play returns to the map.
- A script saved a full Mednafen state about every 1.6 s for 237 s, 150 states in all. It rotated
  through state slots 1–4 and copied each one out. [`data/times.txt`](data/times.txt) gives each
  state's time since playback began.
- Each state holds:
  - sound RAM (512 KB)
  - the SCSP DSP program (MPROG) and its echo-buffer registers (RBP and RBL)
  - the SCU DSP's program RAM and data RAM
  - low and high work RAM
  - VDP1 VRAM
  - the CD block's sector buffers
- **Byte order.** Mednafen stores its 16-bit RAMs (sound RAM, work RAM and VDP1) byte-swapped. It
  does not swap the CD buffers. Comparisons among the swapped RAMs are unaffected. Anything
  compared with the CD buffers has to be swapped first. The `review/` scripts do this.

**Provenance**

| Item | Value |
|---|---|
| Emulator | Mednafen 1.32.1, Saturn Explorer build (v1.6) |
| Disc, Shining Force III (USA), Mednafen ID `e311d215758a7ffeacce54b7adef8424` | `.cue` MD5 `B36A870EACF55D95C0A98A6BDD4AD36F`; track 1 `.bin` MD5 `51CC5502A3D6192CDE39E9F4001EC701`; track 2 `.bin` MD5 `740D0C4A5889EAF72A76268BBCB498C8` |
| Emulator executable | `mednafen.exe` MD5 `CF3B20116F4E1863AF8C568806A7E362` |
| Input movie, slot 9, recorded 2026-12-23 | `.mcm` MD5 `EE961C0B6EC409C9AB9F358B122EBF5C` |

Snapshot times are wall-clock seconds since playback began. Mednafen's save states hold no frame
counter that we could find, and the movie's playback position was not recorded, so no frame
numbers are available for this run. For the same reason, an index from a future capture is not
guaranteed to be the same scene phase as the same index here. Match states by content or by scene,
not by index.

**Capture integrity in the original run.** The original script copied each slot after a fixed
350 ms wait, with no check that the save was new or complete.

- 19 of the 150 copies have an incomplete gzip stream (`review/r7.py` lists them).
- `review/r1.py` recovers them by streaming zlib. It rejects any entry that runs past its section
  or the data, and keeps a field only at its expected size. Re-run with these guards, it extracts
  every field exactly as before.
- Sound RAM, the DSPs, VDP1 and the CD buffers come back from every truncated state. Low work RAM
  comes back from all but two.
- A stale copy (an older save left in the slot) would show up as a duplicate. No two states are
  identical in sound RAM, high work RAM and VDP1 together, and no two consecutive states have
  identical sound RAM (`review/r7.py`).
- `scripts/trace.ps1` now waits for each save to be new and stable in size. It then checks that
  the gzip stream is complete: it must decompress to exactly the length recorded in the gzip
  trailer. It checks the slot file and the copy. On this run's 150 files, that check flags exactly
  the 19 truncated ones.
- A save that never confirms is logged and skipped. The script then reports how many states it
  captured, and exits with an error if any are missing. `review/r1.py` reports coverage too.
- `trace.ps1` also writes per-state MD5s and a provenance file. Future runs therefore don't depend
  on the recovery step.

The save states themselves (269 MB) are not in the repo, because they hold game memory. See
**Reproducing** below.

**Timeline of this run:**

| Time | Scene |
|---|---|
| until 33 s | walk-up on the map |
| 33–35 s | fade to black |
| by 42 s | the 3D close-up is on screen |
| about 50 s | fade out |
| 55 s | back on the map |

## Measured

1. **Sound RAM outside two working areas did not change.** Outside 0x00000–0x0A000 and
   0x54000–0x64000, sound RAM was byte-identical in every state from s000 to s028. That covers the
   walk-up, the fade, the close-up and the return to the map.
   - 0x00000–0x0A000 is the sound driver's work area. Only 3,191 bytes in it changed through s028,
     and 0x2000–0x5000 never changed.
   - 0x54000–0x64000 is the SCSP DSP's echo ring buffer. RBP = 0x2A selects 0x54000, given RBP's
     8 KB unit. RBL = 2 selects 32K words, or 64 KB. About 65,000 of its 65,536 bytes turn over
     between consecutive states, as an echo buffer's would.
   - The first change outside those areas comes after the battle, at 59.0 s (s029), at
     0x7C000–0x7DFEA. Next come 0x7083E–0x75DBC at s033 and 0x6A800–0x6AEE2 at s034, about 30 KB
     in all. Nothing changes after that, through s149.
2. **No non-trivial window of the battle data matches sound RAM in any state from s000 to s028.**
   `review/r7.py` ran the search.
   - **The battle data:** every 8-byte-aligned window containing a byte that changed between s015
     (black screen) and s019 (close-up). That is 18,937 windows in low work RAM and 23,703 in
     VDP1. Windows with fewer than 3 distinct byte values were dropped as uninformative, leaving
     11,491 and 9,091 distinct 8-byte values.
   - **The search:** every state from s000 to s028, the whole 512 KB of sound RAM including the
     driver area and the echo buffer, at every byte offset.
   - **Result:** no VDP1 value occurs in sound RAM in any state. 26 or 27 of the work-RAM values
     occur in every state. All 27 are trivial patterns: counting sequences (0x0015, 0x0016,
     0x0017 …), small integers, and runs of 0xFFFF and 0xFFFE. `r7.py` prints every one, with
     where it sits in sound RAM. 24 of the 27 are one counting table at 0x4873–0x48AB, inside the
     driver's work area.
   - **Control:** 863 values from an unrelated change in high work RAM (s000→s001) found 0 matches
     in the sound RAM of one state, s015. Chance matches of non-trivial data are therefore rare. The
     control covers a single state on each side; it estimates the chance rate and is not a second
     search.
   - **Limits:** a byte search finds data stored as-is. It cannot find the same data compressed or
     transformed, and it cannot see data that came and went between two snapshots.
3. **The SCSP DSP program never changed.** All 150 states have the same MPROG hash, and RBP and RBL
   stay constant.
4. **The SCU DSP program never changed,** so it was loaded before the trace began.
   - Its program RAM has the same hash in all 150 states.
   - Its data RAM differs between every pair of consecutive states on the map.
   - It is identical in all 12 states from s015 to s026 (35.2–52.6 s), the fade, the close-up and
     the fade back.
   - Most snapshots caught the DSP stopped at PC 0. One, s125 on the map, caught it running at
     PC 138.
5. **The battle data appears in low work RAM.** Between s015 and s019, these areas of low work RAM
   changed, 144,701 bytes in all:

   | Area | Size |
   |---|---|
   | 0x290000–0x2A37FD | 77 KB |
   | 0x2B8000–0x2BE000 | 24 KB |
   | 0x2D0000–0x2D6800 | 26 KB |
   | 0x2E8000–0x2ED000 | 20 KB |

   - In the same interval, 173,804 bytes of VDP1 VRAM changed.
   - 936 of the 3,116 new 32-byte VDP1 blocks (30%) also sit verbatim in low work RAM, all of them
     in 0x290000–0x2A37FD.
   - On the way back to the map, 0x290000–0x2A37FD and 0x2B8000–0x2BE000 change again, along with
     0x2C4030–0x2CE200.
6. **Much of it also appears in the CD block's buffers.** 1,577 of the 3,367 new 32-byte
   low-work-RAM blocks (47%) are verbatim in the CD buffer storage of some snapshot from s000 to
   s019, compared in matching byte order.
   - Per snapshot, the match count rises from 454 (s014) to 872 (s015, 35.2 s) to 1,379 (s016,
     37.2 s).
   - By area: 0x2B8000 and 0x2E8000 are about 92% verbatim, 0x290000 is 24% and 0x2D0000 is 21%.
   - 856 matching blocks were already in the buffers at s000.
   - Buffer contents show what was in the buffers at each snapshot, not when sectors were read or
     consumed.
   - The per-area shares search snapshots s013–s019 joined end to end, so a block spanning a join
     could match by accident. At 32 bytes per block this is unlikely, but it was not excluded.
7. **Load timing, from the snapshots.**
   - VDP1 had 153 KB of its change by s016 (37.2 s).
   - Low work RAM had 136 KB by s017 and the last 11 KB (0x2A0000–0x2A37FD) by s018.
8. **The sound driver's table at sound RAM 0x500 lists every region.** `review/r4.py` and
   `review/r5.py` decode it as 8-byte entries. In the first word, the top byte's high nibble is the
   type, its low nibble numbers entries of that type, and the low 20 bits are the address. In the
   second word, the low 20 bits are the size and the top bit is a flag. This layout was
   decoded here. It has not been checked against Sega's sound-driver documentation. Decoded that
   way, the table lists:
   - type-0 banks at 0x0B000 (+0x34000), 0x3F000 (+0x13000) and 0x70800 (+0xB800)
   - type-1 entries at 0x52000, 0x64040, 0x66C00 and 0x6A800
   - a type-2 entry at 0x53AC0
   - a type-3 entry at 0x54000 (+0x10040), which matches the echo buffer the RBP and RBL registers
     place there
   - a type-4 entry at 0x7C000 (+0x4000)

   Only the type-3 and type-4 entries have the flag clear; every other entry has it set.

   We read types 0–3 as tone bank, sequence, DSP program and DSP work RAM, which is the usual Sega
   sound-driver scheme. The changes at 59–68 s fall exactly on the type-4 region, the third type-0
   bank and the fourth type-1 entry. That is audio assets being replaced after the fight. The data
   alone doesn't say whether they are music or other sounds.
9. **The unchanged parts of sound RAM look like audio.** Most 4 KB blocks are smooth, the way
   16-bit PCM is. The high-entropy blocks (0x1A000–0x25000) have a high-byte entropy of 6.7–6.9
   bits and a low-byte entropy of 7.97–7.99 bits, the pattern of 16-bit PCM. This supports the
   table above. It does not prove that every byte is audio.
10. **A walk-up load exists, but into low work RAM.** 37 KB changes at 0x2E8000–0x2F135C between
    s006 (10.7 s) and s007 (12.6 s), and the close-up load later overwrites it. `review/r7.py`
    searched this load's own changed windows the same way as the battle data. That is 4,700
    distinct 8-byte values, searched in every state's sound RAM from s000 to s028. There were 0
    matches. What the load is has not been identified.

## Inferred

- **The preload claim.** For this transition, nothing supports the reading that battle models are
  preloaded into sound RAM. No battle data is found in sound RAM in any sampled state, and the
  areas that hold sound data do not change until after the battle.
- **Where the data comes from.** The data is consistent with CD-backed loading into low work RAM
  around the fade. Some areas match the CD buffers verbatim. Others match only in part, which
  fits decompression but would also fit conversion or generated data. Confirming decompression,
  and when sectors are read, needs CD transfer tracing or the decoder code itself.
- **Knight0fDragon's account.** This is consistent with it, though this run shows four areas of low
  work RAM changing, not two.
- **The SCU DSP.** Its data RAM stayed unchanged in all 12 sampled states across the close-up.
  That is an observation, not proof that it did not run. Snapshots cannot exclude work between
  them, work that leaves the data RAM unchanged, or repeated identical results.
  - This trace contains no town scene, so it says nothing about the town.
  - The video's line "In town and in battle, it's idle" needs other evidence for both halves.

## Not covered

- **Which processor or DMA wrote anything.** Snapshots show what changed, not who wrote it.
- **Anything that came and went inside one 1.6 s step,** and anything before s000 (0.3 s into
  the replay).
- **Compressed or transformed copies** of the battle data in sound RAM.
- **Other battles and other fighters.** This is one transition. It does not prove the game never
  uses the sound chip this way.
- **What reads the SCU DSP's output,** the small green and blue glow on the graveyard map. Finding
  that needs a read or write watch.

## Reproducing

You need Windows PowerShell 5.1 or later, Python 3 with numpy, and the Saturn Explorer build of
Mednafen with the input movie in movie slot 9 for this disc.

```powershell
# 1. Capture (needs the disc and the movie; the output folder must be new)
.\scripts\trace.ps1 -Disc "<path to Shining Force III (USA).cue>" -MednafenDir "<mednafen-se folder>" -OutDir "<new folder>"
```

```powershell
# 2. Analyse: point SF3_TRACE_DIR at that folder (s000.mc ... and times.txt live there together)
$env:SF3_TRACE_DIR = "<new folder>"
```

```powershell
# Run from inside the review folder: r1.py writes S.pkl there, and r2.py-r7.py read it
cd scripts\review; python r1.py; python r3.py; python r5.py; python r7.py
```

```powershell
# First pass (complete states only)
cd ..; python diff.py; python a2.py; python a3.py; python a4.py
```

`r7.py` holds the per-state sound-RAM search and the duplicate check. The state files from the
2026-12-25 run are kept outside the repo, with the author.

## Files

| File | What it does |
|---|---|
| `scripts/trace.ps1` | Takes the snapshots, checks each save is new and complete, and writes times, hashes and provenance. |
| `scripts/mcs.py` | Mednafen state parser. Use it on complete states only. |
| `scripts/diff.py`, `a2.py`, `a3.py`, `a4.py` | First pass: per-state diffs, a sound-RAM search, load ranges and texture staging. These don't swap bytes and don't recover truncated states. |
| `scripts/review/r1.py` | Extracts the fields from every state, including truncated ones, checks their sizes, and caches them in `S.pkl`. |
| `scripts/review/r2.py`–`r6.py` | Fable's re-analysis: CD comparison in matching byte order, the driver table, entropy and timing. |
| `scripts/review/r7.py` | The full sound-RAM search in every state, for the battle data and for the walk-up load. Also the stale-copy check. Prints every hit. |
| `data/times.txt` | State index and seconds since playback started. |
| `data/diff.txt` | Output of `diff.py`. |
