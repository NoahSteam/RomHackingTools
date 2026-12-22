/* Saturn Explorer — live-tap wire protocol, shared by the LiveDriver (client)
 * and the Yabause se_export module (server) so they can't drift.
 *
 * Transport: a local stream socket (Unix domain socket on POSIX, named pipe on
 * Windows). Request/response, one snapshot per request:
 *
 *   client -> server : an 8-byte command frame: a 4-byte verb + a 4-byte
 *                      little-endian argument. Verbs:
 *                        "GET\n" (arg 0)  request a snapshot
 *                        "PAU\n" (arg 0)  pause after the current frame
 *                        "RUN\n" (arg 0)  resume free-running
 *                        "STP\n" (arg n)  run n frames, then pause
 *                      Every verb replies with a full snapshot reflecting the
 *                      new run state, so the client stays in sync with one code
 *                      path.
 *   server -> client : a little-endian header (magic + version + N section
 *                      lengths), then the payloads in order: VDP1 VRAM, VDP2 VRAM,
 *                      CRAM, VDP2 struct, VDP1 regs, low work RAM, high work RAM,
 *                      VDP1 frame buffer, control block, and (v5+) SH-2 state.
 *
 * Byte conventions match what the core (and the savestate driver) expect:
 *   - VDP1/VDP2 VRAM : Saturn-native big-endian (Yabause stores it that way).
 *   - CRAM           : Yabause host byte order (client normalizes to big-endian).
 *   - VDP2 struct    : the raw 288-byte Yabause `Vdp2` register struct (client
 *                      rebuilds the hardware-offset image via BuildVdp2RegImage).
 *   - VDP1 regs      : a ready hardware-offset, big-endian VDP1 register image
 *                      (0x18 bytes) the server assembles from its Vdp1 struct.
 *   - Work RAM       : Yabause host order — 16-bit words in host (little-endian)
 *                      byte order (T2 access); the client byte-swaps each word to
 *                      Saturn-native big-endian, exactly like the savestate path.
 *                      1 MiB low @ 0x00200000, 1 MiB high @ 0x06000000.
 *   - Control block  : paused flag (u32 LE, 1 = paused) + frame counter (u64 LE),
 *                      then (v5+) stop reason (u32 LE, 0 = user/none, 1 = execution
 *                      breakpoint), stop CPU (u32 LE, 0 master / 1 slave), and stop
 *                      PC (u32 LE), so the client can jump to a breakpoint hit
 *                      without an extra round-trip.
 *   - SH-2 state     : (v5+) two Yabause sh2regs_struct blocks, master then slave,
 *                      each 23 host-order (LE) u32 in struct order R[0..15], SR,
 *                      GBR, VBR, MACH, MACL, PR, PC. The client maps these to
 *                      se_sh2_regs for the disassembler / Assembly panel.
 *
 * Breakpoints (v5+): the client syncs its whole execution-breakpoint set whenever
 * it changes, via a "BKP\n" command whose arg is the descriptor count, followed by
 * that many 12-byte descriptors: address(u32 LE) + size(u32 LE) + flags(u32 LE,
 * bits 0-1 kind {0 exec,1 read,2 write,3 rw}, bit 2 cpu {0 master,1 slave}, bit 3
 * enabled). The server replaces its set and installs them in the emulator; a hit
 * pauses the emulator and is reported through the control block's stop fields.
 *
 * Any section length may be 0 (that data unavailable this build/version).
 */
#ifndef SATURNEXPLORER_SE_LIVE_PROTOCOL_H
#define SATURNEXPLORER_SE_LIVE_PROTOCOL_H

#define SE_LIVE_MAGIC0 'S'
#define SE_LIVE_MAGIC1 'E'
#define SE_LIVE_MAGIC2 'X'
#define SE_LIVE_MAGIC3 'P'
#define SE_LIVE_VERSION      27u   /* +v27 profiler record frozen for the fix plan (Docs/ProfilerFixPlan.md): the perf
                                  * section header gains newestSeq and a lost range, and the record gets
                                  * a 64-bit sampleSeq, timelineId, 64-bit frameNo, the latched mode,
                                  * the cache mode, a 'valid' word, the per-CPU Other split and the
                                  * appended counters 55..61 (index 6 retired, 54 reserved). Not readable by a v26
                                  * parser, hence the bump. Layout at "Perf section" below.
                                  * +v26 profiler: a trailing perf block of per-frame hardware
                                  * counters (SePerfCounters.h) and the PRF verb, which switches
                                  * per-function SH-2 time attribution on and off
                                  * (SE_LIVE_CAP_PROFILER / SE_LIVE_CAP_PROF_FUNCTIONS).
                                  * +v25 ESV: have the emulator save one of its own numbered slots
                                  * (SE_LIVE_CAP_EMU_SAVE says the build can).
                                  * +v24 the capability word reports what this build really has:
                                  * the frame gate, rewind save/load, and the debugger hooks
                                  * (SE_LIVE_CAP_* below). A client gates those controls on the bits
                                  * from SE_LIVE_MINVER_CAPS on; older servers report only VDP_POKE.
                                  * A halt's stop is reported together with the snapshot taken at it,
                                  * and a publish from inside a halt keeps the current frame number.
                                  * +v23 pokes (WRM/WRS) are applied on the emulate thread at the frame
                                  * gate instead of on the server thread, and the control block
                                  * grows to 56 bytes: pokes_applied, pokes_dropped and a server
                                  * capability word. A WRM to the CRAM / VDP1 frame buffer windows
                                  * (which the emulator's own bus writer ignores: they are not in
                                  * its fast memory map) is applied through a VDP writer when the
                                  * capability bit SE_LIVE_CAP_VDP_POKE says one is wired.
                                  * +v22 each savestate block carries the number of state loads
                                  * the emulator had resolved when the state was captured (24
                                  * bits, in the block header's former padding), so a client that
                                  * has asked for a load can tell a block of the timeline the
                                  * load abandoned -- which reuses the new timeline's frame
                                  * numbers -- from one of the new, exactly. Reading the counts
                                  * off the reply that carries the block cannot: the counts and
                                  * the blocks are not captured together.
                                  * +v21 stop sequence number (control block +40): every
                                  * published halt takes the next number, so a client can tell
                                  * a NEW halt from a re-report of the one it already has --
                                  * which comparing PCs cannot, because a step can land on the
                                  * address it started from. Tracepoint descriptors also gain
                                  * repeat policy (SE_LIVE_TP_ONCE / SE_LIVE_TP_GUARDED / every-N
                                  * in the flags word) applied on the emulator side.
                                  * v20 step completion in the control block (latest_frame /
                                  * step_pending), so a client holding the display on a paused
                                  * emulator can tell when a frame step has actually been run
                                  * and published, instead of capturing for a guessed number
                                  * of UI frames.
                                  * v19 restore outcomes in the control block (restore_done /
                                  * restore_failed), so a client can tell when a load it asked
                                  * for (LST/ELS) has actually been applied.
                                  * v18 rewind capture is switchable at run time: the REW
                                  * verb. The per-frame savestate is the most expensive thing
                                  * the tap asks of the emulate thread, so the client turns it
                                  * off when the user has the feature disabled instead of the
                                  * emulator paying for it unconditionally.
                                  * v17 emulator-native save slots: the ELS verb + the
                                  * slot-inventory block below.
                                  * v16 savestate rewind: per-frame savestate delta stream
                                    * (trailing section) + LST load-state verb */
/* Command verbs are exactly 4 bytes; a request is a verb + 4-byte LE argument. */
#define SE_LIVE_REQUEST      "GET\n"   /* back-compat alias for the snapshot verb */
/* Snapshot request. arg = the client's last-seen frame number: the server keeps an N-deep
 * ring of snapshots and replies with the OLDEST one newer than the last this connection was served
 * (gap-free, so a client that keeps up never skips a snapshot), or the latest when arg is 0 or the
 * client has caught up. "Newer" is decided on a server-side delivery sequence that every snapshot
 * takes, halts included; a halt can show the same frame number as the frame it is inside, so the
 * frame number alone cannot order them. The reply's control block reports the emulated frame number
 * of the snapshot served (unchanged: it is the frame identity the client displays and rewinds to,
 * not the delivery sequence). A connection that names a frame other than the one it was last served
 * is ordered by frame number alone. arg 0 (an older client that doesn't track frames) always gets
 * the latest — the original behavior. */
#define SE_LIVE_VERB_GET     "GET\n"
#define SE_LIVE_VERB_PAUSE   "PAU\n"
#define SE_LIVE_VERB_RESUME  "RUN\n"
#define SE_LIVE_VERB_STEP    "STP\n"
#define SE_LIVE_VERB_ISTEP   "IST\n"   /* single-step SH-2 instructions (v12+): arg = count
                                        * (>=1). Runs the halted CPU that many instructions
                                        * then halts with SE_LIVE_STOP_STEP. Step-over/out
                                        * are built client-side from this + a temp bp. */
#define SE_LIVE_VERB_BKPTS   "BKP\n"   /* sync breakpoint set: arg = descriptor count */
#define SE_LIVE_VERB_WRITE   "WRM\n"   /* poke work RAM: arg = byte count N, payload
                                        * = address(u32 LE) + N big-endian bytes */
#define SE_LIVE_VERB_WRITESND "WRS\n"  /* poke sound RAM (v13+): arg = byte count N,
                                        * payload = offset(u32 LE, 0-based in the 512K
                                        * SCSP RAM) + N raw bytes */
#define SE_LIVE_VERB_INPUT   "INP\n"   /* inject controller state (v7+): arg = port(high
                                        * 16 bits) | button bitmask(low 16, SE_PAD_*). The
                                        * emulator glue drives the pad directly, bypassing
                                        * its own host-input mapping. No payload. */
#define SE_LIVE_VERB_TRACE   "TRC\n"   /* install tracepoints (v8+): arg = descriptor
                                        * count N, payload = N SE_LIVE_TRACE_DESC_LEN
                                        * descriptors {id,cpu,address,flags} (all u32 LE).
                                        * The emulator traps those PCs and, on a hit,
                                        * appends an event to the reply's events block. */
#define SE_LIVE_VERB_LOADSTATE "LST\n" /* rewind (v16+): atomically restore a full savestate,
                                        * apply memory edits on top, and resume from a past frame.
                                        * arg = payload byte count N; payload =
                                        *   frame_no(u32 LE) + edits_len(u32 LE) +
                                        *   edits[edits_len] + state[N-8-edits_len].
                                        * 'edits' is the SE_LIVE_EDIT_* blob below (may be empty);
                                        * 'state' is the opaque emulator image the client rebuilt
                                        * from its keyframe+delta ring. The emulator restores +
                                        * patches + adopts frame_no + resumes, all on the emulate
                                        * thread at the frame gate (so pokes can't race the load). */
#define SE_LIVE_VERB_EMULOAD "ELS\n" /* load an emulator-native save slot (v17+): arg = slot
                                        * index. Unlike LST this hands no state over -- the
                                        * emulator loads its OWN numbered slot, the one its
                                        * save-state hotkeys use, through its own code. So the
                                        * client cannot know the frame it lands on and must
                                        * treat its recorded history as gone. No payload. */
#define SE_LIVE_VERB_EMUSAVE "ESV\n" /* save to an emulator-native slot (v25+, SE_LIVE_CAP_EMU_SAVE):
                                        * arg = slot index. The counterpart of ELS: the emulator
                                        * writes its OWN numbered slot through its own code, at the
                                        * next frame boundary (the end of the running frame, or the
                                        * frame gate while paused). Nothing is restored, so the
                                        * session and its history carry on. No payload; the result
                                        * shows up in the slot inventory's mtime. */
#define SE_LIVE_VERB_REWIND  "REW\n" /* enable/disable rewind capture (v18+): arg 1 captures a
                                        * savestate per frame, arg 0 stops. No payload.
                                        *
                                        * The capture is the single most expensive thing the
                                        * emulate thread does per frame -- a full state through
                                        * MDFNSS -- so it is not something to pay for while the
                                        * user has rewind switched off. The server starts each
                                        * connection with capture ON, so a pre-v18 client that
                                        * never sends this keeps the old behavior; a v18 client
                                        * states its setting on connect and on every change. */
#define SE_LIVE_VERB_PROFILE "PRF\n" /* profiler options (v26+): arg = SE_LIVE_PROF_* flags. No payload.
                                        * The hardware counters of the perf block cost next to nothing
                                        * and are always produced; this verb only controls the
                                        * expensive half. SE_LIVE_PROF_FUNCTIONS makes the emulator
                                        * run its per-instruction loop (the one breakpoints use, several
                                        * times slower) so it can attribute SH-2 cycles to functions.
                                        * Like REW it is per connection: a server drops it when the
                                        * client leaves, so a game nobody is profiling runs at speed. */
#define SE_LIVE_PROF_FUNCTIONS 0x1u
#define SE_LIVE_VERB_HWEVENTS "HWE\n" /* hardware event log (SE_LIVE_CAP_HW_EVENTS; layout and compatibility
                                        * in "Hardware event section" below): arg = SE_HWEV_EN_* mask
                                        * (SeHwEvents.h), 0 = stop. No payload. Per connection, like PRF:
                                        * the server ORs the masks of all connections and drops a
                                        * connection's bits when it leaves. The FIRST HWE on a connection
                                        * also opts that connection into the trailing section. */
#define SE_LIVE_VERB_LEN     4
#define SE_LIVE_REQUEST_LEN  8    /* verb(4) + arg(4, little-endian) */

/* Tracepoint descriptor (v8+): id(4) + cpu(4) + address(4) + flags(4), all LE.
 * flags bit0 = enabled (matches SE_LIVE_TP_ENABLED). */
#define SE_LIVE_TRACE_DESC_LEN 16
#define SE_LIVE_TP_ENABLED     0x1u
/* v21 repeat policy, applied where the instruction executes so a hot tracepoint does not flood
 * the event queue with hits the user asked not to see. A descriptor with the GUARDED bit has a
 * condition the EMULATOR cannot evaluate, so it forwards every execution and leaves the policy to
 * the client (which counts only the executions whose condition held). Without it, the emulator
 * counts executions of the address: ONCE fires on the first and then disables itself; a repeat
 * count N > 1 (flags >> SE_LIVE_TP_EVERY_SHIFT) fires on every Nth. A server older than v21
 * ignores these bits and forwards every execution. */
#define SE_LIVE_TP_ONCE        0x4u
#define SE_LIVE_TP_GUARDED     0x8u
/* Re-arm token (bits 4..7): the client advances it each time it re-arms or disarms a
 * tracepoint, so a fire-once one that has spent itself is restarted by an explicit change in the
 * descriptor rather than by the emulator happening to see a disabled state in between. Updates are
 * latest-wins: a disable followed by an enable before the emulator next looks arrives as the final
 * enabled descriptor alone, which without a token is indistinguishable from the one already
 * installed. Wraps; any change in the descriptor's flags restarts its repeat state. */
#define SE_LIVE_TP_REARM_SHIFT 4u
#define SE_LIVE_TP_REARM_MASK  0xF0u
#define SE_LIVE_TP_EVERY_SHIFT 8u
#define SE_LIVE_TP_EVERY_MAX   0xFFFFFFu

/* Tracepoint events block (v8+). Appended AFTER the 10 snapshot sections + control +
 * SH-2 sections, as a version-gated trailing block so the 48-byte header and the
 * existing sections are unchanged (a v8 client reads the block only when the server
 * reports version >= 8). Layout: u32 eventCount (LE), then eventCount events. Each
 * event is SE_LIVE_EVENT_LEN bytes: id(4) + cpu(4) + frame(4) + 23 captured SH-2
 * registers (u32 LE, in se_sh2_regs order: r[0..15], pc, pr, sr, gbr, vbr, mach, macl).
 * The client formats the message from these captured registers, so no string handling
 * happens emulator-side. */
#define SE_LIVE_EVENT_REGS     23
#define SE_LIVE_EVENT_LEN      (12u + SE_LIVE_EVENT_REGS * 4u)   /* 104 */
#define SE_LIVE_EVENTS_MAX     64u   /* cap per reply; excess dropped with a marker */

/* Call-stack block (v9+). Appended AFTER the v8 events block, version-gated the same
 * way (a client reads it only when the server reports version >= 9). It carries the
 * emulator's recorded per-CPU shadow call stack — every frame here is ● Confirmed
 * (recorded from a real bsr/jsr...rts), unlike the client's heuristic reconstruction.
 * Layout: for CPU 0 (master) then CPU 1 (slave): u32 frameCount (LE, capped at
 * SE_LIVE_CALLSTACK_MAX), then frameCount frames, innermost (current) first. Each frame
 * is SE_LIVE_CALLFRAME_LEN bytes: callSite(4) + functionAddress(4) + returnAddress(4) +
 * stackPointer(4) + cycle(8, LE lo then hi) + frameNumber(4), all LE. */
#define SE_LIVE_CALLFRAME_LEN  28u
#define SE_LIVE_CALLSTACK_MAX  64u
/* Largest one CPU's block can be: the count plus a full complement of frames. */
#define SE_LIVE_CALLSTACK_BLOCK_MAX (4u + SE_LIVE_CALLSTACK_MAX * SE_LIVE_CALLFRAME_LEN)

/* Keyboard-map block (v10+). Appended AFTER the v9 call-stack block, version-gated the
 * same way (a client reads it only when the server reports version >= 10). It reports the
 * emulator's OWN live host keyboard bindings so a front end can mirror the user's keys
 * (e.g. WASD) automatically — no config-file export/upload. For port 0 then port 1:
 * SE_LIVE_KEYMAP_BUTTONS int32 (LE) values, one per Saturn pad button in ascending
 * SE_PAD_* order (UP, DOWN, LEFT, RIGHT, A, B, C, X, Y, Z, L, R, START). Each value is the
 * USB-HID keyboard scancode currently bound to that button, or a negative value when the
 * button has no keyboard binding (unbound, or mapped to a joystick/mouse). USB-HID
 * scancodes are exactly what SDL/ImGui use, so the client maps them straight across. */
#define SE_LIVE_KEYMAP_BUTTONS 13
#define SE_LIVE_KEYMAP_PORTS   2
#define SE_LIVE_KEYMAP_LEN     (SE_LIVE_KEYMAP_PORTS * SE_LIVE_KEYMAP_BUTTONS * 4u)

/* Saturn digital-pad buttons (v7+), an emulator-agnostic logical bitmask carried by
 * INP. The per-emulator glue maps these to that emulator's own pad bit order, so the
 * wire stays independent of any one emulator's input convention. Port is packed into
 * the high 16 bits of the INP arg: arg = (port << 16) | (buttons & SE_PAD_ALL). */
#define SE_PAD_UP     0x0001u
#define SE_PAD_DOWN   0x0002u
#define SE_PAD_LEFT   0x0004u
#define SE_PAD_RIGHT  0x0008u
#define SE_PAD_A      0x0010u
#define SE_PAD_B      0x0020u
#define SE_PAD_C      0x0040u
#define SE_PAD_X      0x0080u
#define SE_PAD_Y      0x0100u
#define SE_PAD_Z      0x0200u
#define SE_PAD_L      0x0400u
#define SE_PAD_R      0x0800u
#define SE_PAD_START  0x1000u
#define SE_PAD_ALL    0x1FFFu
#define SE_LIVE_INPUT_PORT(arg)     (((arg) >> 16) & 0xFFFFu)
#define SE_LIVE_INPUT_BUTTONS(arg)  ((arg) & 0xFFFFu)
#define SE_LIVE_BKPT_DESC_LEN 12  /* address(4) + size(4) + flags(4), all LE */
#define SE_LIVE_HEADER_LEN   48   /* magic(4) + version(4) + 10 section lengths(4 each) */

/* Debug log lines (v11+): a trailing block after the keymap. u32 count (LE, capped at
 * SE_LIVE_LOG_MAX), then that many fixed-length NUL-padded text records. The emulator
 * glue appends lines via SeExportLog(); the client drains them into its Log window. Lets
 * the emulator surface diagnostics (e.g. the controller input it actually receives) in
 * Saturn Explorer with no separate console. */
#define SE_LIVE_LOG_MAX       32u   /* max log lines carried per snapshot reply */
#define SE_LIVE_LOG_LINE_LEN  96u   /* bytes per record (NUL-terminated/padded) */

/* Sound-RAM block (v13+): a trailing block after the v11 log block, version-gated the same
 * way (a client reads it only when the server reports version >= 13). Carries the Saturn's
 * 512 KiB SCSP sound RAM — the 68000 sound-driver program + PCM tone bank + sequence data.
 * Layout: u32 length (LE); when length == SE_LIVE_SOUND_RAM_LEN it is followed by that many
 * raw bytes, and length 0 means this build/emulator didn't supply it (no bytes follow).
 * SCSP RAM is byte-addressed, so the bytes need no per-word swap. Kept as a trailing block
 * (not an 11th header section) so the 48-byte header and all existing sections are
 * unchanged. Poke it back with the WRS verb. */
#define SE_LIVE_SOUND_RAM_LEN 0x80000u   /* 512 KiB */

/* SCSP slot block (v14+): a trailing block after the v13 sound-RAM block, version-gated the
 * same way (read only when the server reports version >= 14). Carries the 32 SCSP voices as
 * DECODED state — the emulator glue fills each record from its own decoded slot struct,
 * because the "currently sounding" fields (eg_phase/eg_level/cur_addr) are not in the raw
 * SCSP registers. Layout: u32 length (LE); when length == SE_LIVE_SCSP_BLOCK_LEN it is
 * followed by SE_LIVE_SCSP_SLOTS records, else length 0 (no records). Each record is
 * SE_LIVE_SCSP_SLOT_LEN bytes, packed little-endian in this fixed order (matching the client
 * parser and the se_scsp_slot ABI struct):
 *   +0  key_on(u8) +1 active(u8) +2 eg_phase(u8) +3 format(u8) +4 loop_mode(u8) +5 octave(s8)
 *   +6  total_level(u8) +7 direct_level(u8) +8 direct_pan(u8) +9 effect_level(u8)
 *   +10 effect_pan(u8) +11 ar(u8) +12 d1r(u8) +13 d2r(u8) +14 rr(u8) +15 dl(u8)
 *   +16 eg_level(u16) +18 freq_num(u16)
 *   +20 start_addr(u32) +24 loop_start(u32) +28 loop_end(u32) +32 cur_addr(u32)  = 36 bytes */
#define SE_LIVE_SCSP_SLOTS     32u
#define SE_LIVE_SCSP_SLOT_LEN  36u
#define SE_LIVE_SCSP_BLOCK_LEN (SE_LIVE_SCSP_SLOTS * SE_LIVE_SCSP_SLOT_LEN)   /* 1152 */

/* CD-status block (v15+): a trailing block after the v14 SCSP slot block, version-gated the
 * same way (read only when the server reports version >= 15). Carries the live CD-block state
 * so the Disc Explorer can show the sector the drive is reading right now. Layout: u32 length
 * (LE); when length == SE_LIVE_CD_BLOCK_LEN it is followed by the fixed record below, else
 * length 0 (this build/emulator has no CD tap). Record, little-endian, matching se_cd_status:
 *   +0 current_fad(u32) +4 play_start_fad(u32) +8 play_end_fad(u32) +12 status(u8) +13 pad(3) */
#define SE_LIVE_CD_BLOCK_LEN   16u

/* Savestate-rewind section (v16+): a trailing section after the v15 CD block, version-gated
 * the same way (read only when the server reports version >= 16). Unlike the fixed blocks, it
 * carries a LAGGING stream of 0..N per-frame savestate blocks (the emulator diffs each frame on
 * a worker thread, so a block usually arrives a few frames behind its snapshot). Section layout:
 *   u32 count; then 'count' blocks, each:
 *     u8  kind            (SE_LIVE_STATE_KIND_*: 0 = delta, 1 = keyframe)
 *     u8  epoch[3]        (v22+; zero before) state loads, applied or refused, that the
 *                         emulator had resolved when this state was captured, little-endian,
 *                         modulo 2^24. A client that has submitted a load discards blocks whose
 *                         epoch is below the count that load will make.
 *     u32 frame_no        the frame this block reconstructs
 *     u32 base_keyframe   frame_no of the keyframe this delta is against (== frame_no if kind==keyframe)
 *     u32 payload_len     bytes of payload that follow
 *     u32 full_len        decoded full-savestate size (so the client can size its buffer)
 *     u8  payload[payload_len]   RLE(full state) for a keyframe; RLE(XOR(full, keyframe_full)) for a delta
 * count 0 = the worker had nothing ready this response, or the feature is off (no save hook).
 * The RLE + XOR codec is opaque byte-crunching (SeStateCodec.h); the client never interprets
 * the savestate contents, only reconstructs the full image to hand back via the LST verb. */
#define SE_LIVE_STATE_HDR_LEN     20u   /* kind(1)+epoch(3)+frame(4)+base(4)+payload_len(4)+full_len(4) */
#define SE_LIVE_STATE_KIND_DELTA   0u
#define SE_LIVE_STATE_KIND_KEYFRAME 1u
#define SE_LIVE_STATE_EPOCH_MINVER 22u   /* servers older than this send 0 in the epoch bytes */
#define SE_LIVE_STATE_MAX_PER_REPLY 4u  /* cap on blocks drained into one response */
#define SE_LIVE_STATE_MAX_PAYLOAD (64u * 1024u * 1024u) /* sanity bound on one block's payload */

/* Per-verb ceilings on the 32-bit command argument.
 *
 * The server sizes receive loops and allocations directly from that argument, so every verb
 * that does needs a maximum: without one, a single request claiming 0xFFFFFFFF descriptors or
 * payload bytes makes the emulator loop or allocate for it. These are the protocol's limits,
 * not the client's -- the client's own sends are far below them -- so a request past one is
 * malformed, and the server caps what it acts on and drains the rest to keep the stream
 * aligned rather than closing the connection.
 *
 * TRACE's 256 was already enforced in the handler; it moves here so all of them read together. */
/* Minimum server version for each verb that attaches a payload.
 *
 * A server older than the verb does not recognize it and falls through to its GET path WITHOUT
 * consuming the attached bytes, so its next reply is read starting from the middle of our
 * payload and the session desyncs. The failure is not "the feature quietly does nothing" -- it
 * is a broken connection -- so a payload verb must be checked against the negotiated version
 * before it ships, not merely guarded in the UI that usually calls it. */
#define SE_LIVE_MINVER_TRACE      8u    /* TRC */
#define SE_LIVE_MINVER_WRITESND  13u    /* WRS */
#define SE_LIVE_MINVER_LOADSTATE 16u    /* LST */
#define SE_LIVE_MINVER_REWIND    18u    /* REW */
#define SE_LIVE_MINVER_EMUSAVE   25u    /* ESV (no payload, but an older server would read it as a GET) */
#define SE_LIVE_MINVER_PROFILE   26u    /* PRF, and the v26 perf block */
#define SE_LIVE_MINVER_PERF27    27u    /* the v27 perf section and record layout */
#define SE_LIVE_MINVER_HWEVENTS  27u    /* HWE: no version bump, so this is a second guard only; the real gate
                                         * is SE_LIVE_CAP_HW_EVENTS (a v27 server without it treats HWE as GET) */

#define SE_LIVE_MAX_BKPT_DESCS   1024u              /* BKP: descriptors in one install */
#define SE_LIVE_MAX_TRACE_DESCS  256u               /* TRACE: descriptors in one install */
#define SE_LIVE_MAX_WRITE_BYTES  (1024u * 1024u)    /* WRM/WRS: one poke; largest region is 1 MiB */

/* Emulator save-slot inventory (v17+): a trailing section after the v16 savestate section,
 * version-gated the same way. Lets the client list the emulator's own numbered slots without
 * having to find them on disk -- their path depends on the emulator's base directory, its
 * state-path setting and a hash of the disc, none of which the client knows. Layout:
 *   u32 count   (0 = this build has no emulator-slot hook; else SE_LIVE_EMU_SLOTS)
 *   then 'count' records: u8 present + u8 pad[3] + u64 mtime (unix seconds, LE; 0 unknown) */
#define SE_LIVE_EMU_SLOTS     10u
#define SE_LIVE_EMU_SLOT_LEN  12u

/* Perf section (v26+): a trailing section after the v17 slot inventory, version-gated the same
 * way. It carries the profiler counters of COMPLETED emulated frames -- one record per frame,
 * produced when the emulator's frame function returns. Like the savestate stream it is a queue,
 * not a field of the snapshot: the server keeps the most recent frames and each reply carries the
 * ones this connection has not been sent yet (oldest first), so a client that skips a snapshot
 * still receives every frame's record, and a paused emulator sends none. A connection's first
 * reply carries at most the newest frame. All integers little-endian, no padding.
 *
 * ---- v27 form (server version >= 27) -- FROZEN; later work fills fields, it does not move them
 *
 *   section header
 *     u32 count        records that follow (<= SE_LIVE_PERF_MAX_PER_REPLY); 0 = nothing new, or
 *                      this build produces no counters
 *     u64 newestSeq    the newest sampleSeq the server has published (0 = none yet). Lets a client
 *                      drain to a known sequence instead of sleeping.
 *     u64 lostFirst    }  the inclusive range of sampleSeq values the server dropped for THIS
 *     u64 lostLast     }  connection immediately before the first record of this reply (its ring
 *                      overwrote them before they were sent). Both 0 = nothing lost. When count > 0
 *                      and the range is non-empty, lostLast + 1 == the first record's sampleSeq.
 *                      Records merely deferred by SE_LIVE_PERF_MAX_PER_REPLY are not lost.
 *   then per record
 *     u32 length       bytes of this record that follow (<= SE_LIVE_PERF_MAX_LEN)
 *     u64 sampleSeq    orders perf publications within one exporter run; never 0; 64-bit, so a
 *                      32-bit wrap is not a restart
 *     u32 timelineId   changes on every successful replacement of machine state (rewind, slot load,
 *                      native load); valid only with SE_PERF_VALID_IDENTITY
 *     u64 frameNo      the emulated frame within that timeline; valid only with
 *                      SE_PERF_VALID_IDENTITY
 *     u32 mode         the SE_LIVE_PROF_* flags LATCHED for this frame (the frame ran in exactly
 *                      this mode); with SE_PERF_VALID_MODE clear it is only the flags in force when
 *                      the record was published
 *     u32 cacheMode    SE_PERF_CACHE_*; valid only with SE_PERF_VALID_CACHE
 *     u32 valid        SE_PERF_VALID_* (SePerfCounters.h): which v27-only fields are real. A clear
 *                      bit means "not available", never a measured zero
 *     u32 satFlags     SE_PERF_SAT_*; valid only with SE_PERF_VALID_OTHER
 *     u64 otherNotAdmitted[2]   master, slave: cycles of functions the per-frame table refused to
 *                      admit (table full)
 *     u64 otherEvicted[2]       master, slave: cycles of functions evicted from the top
 *                      SE_LIVE_PERF_FN_MAX when the table was truncated. Both Other arrays valid
 *                      only with SE_PERF_VALID_OTHER; 0 is a measurement only then
 *     u32 counterCount (<= SE_LIVE_PERF_MAX_COUNTERS) then counterCount u64 counters, in
 *                      SePerfCounters.h order (62 from a v27 server). A newer server may send more;
 *                      the client skips the surplus and treats missing ones as not available.
 *     u32 fnCount      (<= SE_LIVE_PERF_FN_MAX) then fnCount { u32 key, u32 cycles }: the functions
 *                      the SH-2s spent the most cycles in, hottest first. Empty unless
 *                      SE_LIVE_PROF_FUNCTIONS was in force. Key: SePerfCounters.h.
 *     u32 fnOtherCycles  attributed cycles that did not fit in the fnCount records. With
 *                      SE_PERF_VALID_OTHER it equals the sum of the four Other words, saturated at
 *                      0xFFFFFFFF; otherwise it is the producer's single remainder, as in v26
 *   Fixed part: 80 bytes (8+4+8+4+4+4+4+32 = 68, +4 counterCount +4 fnCount +4 fnOtherCycles).
 *
 * ---- v26 form (server version == 26) -- still parsed by a v27 client
 *   section header: u32 count only (<= SE_LIVE_PERF_MAX_PER_REPLY)
 *   per record: u32 length, u32 seq (completed frames, monotonic per emulator run, never 0),
 *               u32 flags (SE_LIVE_PROF_* in force), u32 counterCount + u64 counters (54 from a
 *               v26 server; index 6 is the ELAPSED VDP1 figure), u32 fnCount + fn records,
 *               u32 fnOtherCycles.
 *   A v27 client presents such a record as: sampleSeq = seq, no identity, no latched mode, no cache
 *   mode, no Other split, every v27-only counter "not available", and index 6 as the old
 *   "VDP1 drawing" figure under its old label.
 *
 * Compatibility: a v27 client reads both forms by the negotiated server version. A v26 client
 * rejects a v27 server at its version check (and a v25 client already rejects v26): emulator and
 * app are updated together. A client reads 'length' bytes per record whatever it understands of
 * them, so fields appended to a record by a newer server are skipped rather than desynchronizing
 * the stream. The section HEADER is not length-delimited, which is why its change needed v27. */
#define SE_LIVE_PERF_MAX_PER_REPLY 8u
#define SE_LIVE_PERF_FN_MAX      64u
#define SE_LIVE_PERF_FN_LEN      8u
#define SE_LIVE_PERF_MAX_COUNTERS 256u   /* sanity bound a client applies to counterCount */
#define SE_LIVE_PERF_FIXED_LEN   80u     /* v27 record bytes outside the counter and function arrays */
#define SE_LIVE_PERF_FIXED_LEN_V26 20u
#define SE_LIVE_PERF_MAX_LEN     (SE_LIVE_PERF_FIXED_LEN + SE_LIVE_PERF_MAX_COUNTERS * 8u + SE_LIVE_PERF_FN_MAX * SE_LIVE_PERF_FN_LEN)

/* ---- Hardware event section (opt-in, no version bump: protocol stays v27) ----
 *
 * Presence is per connection and sticky. From the reply to a connection's first HWE verb onward,
 * every reply on that connection ends with this section, after the perf section. A connection that
 * never sends HWE gets byte-identical v27 replies. Record layout: SeHwEvents.h (SeHwEvent, 32 bytes).
 *
 *   u32 count          records that follow (<= SE_LIVE_HWEV_MAX_PER_REPLY)
 *   u32 recordLen      32 today. A client reads recordLen bytes per record and ignores what it does
 *                      not know; < SE_LIVE_HWEV_REC_LEN or > 256 means a broken stream.
 *   u64 firstSeq       sequence of the first record (records are consecutive); with count 0, the
 *                      next sequence owed
 *   u64 newestSeq
 *   u64 lost           records the ring dropped for THIS connection immediately before firstSeq
 *   u32 appliedMask    the mask the emulate thread is running with (a UI shows "pending" until it
 *                      matches what was requested)
 *   u32 supportedMask  SE_HWEV_EN_* bits this build has hooks for. 0 on a connection the server had no
 *                      request slot for: its HWE is accepted but can never take effect (a UI shows the
 *                      chips as unavailable rather than pending)
 *   then count records (header = SE_LIVE_HWEV_HDR_LEN bytes)
 * Record body per SeHwEvent field order, little-endian: kind, source, cpu, flags (u8 each), frame,
 * ts, pc, arg[0..3] (u32 each). The server stamps 'frame' itself. Records deferred by the per-reply
 * cap are not lost.
 *
 * Compatibility:
 *   Old v27 client + new server   never sends HWE, never sees the section: unaffected.
 *   New client + old v27 server   SE_LIVE_CAP_HW_EVENTS is clear, so the client MUST NOT send HWE:
 *                                 an old server answers it as GET with no section and the client
 *                                 would block waiting for one. The gate is in the driver's single
 *                                 send point, not only the UI.
 *   New client + new server       the section flows after the first HWE.
 * The wire limits below are the single definition; SeHwEvents.h deliberately carries none. */
#define SE_LIVE_HWEV_REC_LEN        32u
#define SE_LIVE_HWEV_HDR_LEN        40u
#define SE_LIVE_HWEV_MAX_PER_REPLY  512u   /* 16 KiB of records */

/* Memory-edit blob (v16), carried inside an LST payload and applied by the emulator right
 * after the savestate restore. Layout:
 *   u32 count; then 'count' edits, each:
 *     u8  type            (SE_LIVE_EDIT_*: 0 = work RAM @ Saturn bus address, 1 = sound RAM offset)
 *     u8  pad[3]
 *     u32 addr            work-RAM Saturn bus address, or 0-based sound-RAM offset
 *     u32 len             number of bytes
 *     u8  bytes[len]      the new bytes (work RAM: written big-endian byte-by-byte as usual)
 * These are the edits the user made while scrubbed; applying them post-restore is what makes
 * the game re-simulate from frame N *with the modifications*. */
#define SE_LIVE_EDIT_HDR_LEN   12u   /* type(1)+pad(3)+addr(4)+len(4) per edit */
#define SE_LIVE_EDIT_TYPE_WRAM  0u
#define SE_LIVE_EDIT_TYPE_SOUND 1u

/* Breakpoint descriptor flag bits (v5+). */
#define SE_LIVE_BP_KIND_MASK  0x3u   /* 0 exec, 1 read, 2 write, 3 read/write */
/* Set = slave SH-2, clear = master. RESERVED and ignored for kind 0 (execution): a PC
 * breakpoint halts whichever SH-2 reaches the address, so an installer must arm both cores
 * and must not read this bit. The bit stays in the descriptor rather than being removed,
 * because dropping a field is a protocol version bump for no gain -- senders leave it clear
 * for execution breakpoints. It remains meaningful for the memory-watchpoint kinds. */
#define SE_LIVE_BP_CPU_SLAVE  0x4u
#define SE_LIVE_BP_ENABLED    0x8u

/* Control-block stop reasons (v5+). */
#define SE_LIVE_STOP_NONE     0u     /* not stopped, or paused by the user */
#define SE_LIVE_STOP_EXEC_BP  1u     /* halted on an execution breakpoint */
#define SE_LIVE_STOP_STEP     2u     /* halted after an instruction step (IST) completed */
/* Halted by a data watchpoint that SCU DMA hit. The PC is where the CPU stood when the DMA ran: no
 * instruction made the access and the one at the PC has not run, so nothing about that instruction
 * says what stopped it -- and an execution breakpoint there has not been reached. A client must
 * treat this as a watchpoint halt, not infer the cause from the PC. (Watchpoints hit by an SH-2
 * instruction are reported as SE_LIVE_STOP_EXEC_BP, with the PC of the accessing instruction.)
 * Added without a version bump: the reason is an open value, and a client that does not know it
 * shows a plain halt. */
#define SE_LIVE_STOP_DMA_WATCH 3u

/* Canonical section sizes (bytes). The header still carries the actual lengths,
 * so a client validates rather than assumes; these are the expected values. */
#define SE_LIVE_VDP1_VRAM_LEN   0x80000u
#define SE_LIVE_VDP2_VRAM_LEN   0x80000u
#define SE_LIVE_CRAM_LEN        0x1000u
#define SE_LIVE_VDP2_STRUCT_LEN 288u
#define SE_LIVE_VDP1_REGS_LEN   0x18u
#define SE_LIVE_WRAM_LOW_LEN    0x100000u
#define SE_LIVE_WRAM_HIGH_LEN   0x100000u
#define SE_LIVE_VDP1_FB_LEN     0x40000u   /* VDP1 frame buffer (drawn output) */
#define SE_LIVE_CONTROL_LEN     60u       /* paused(u32) + frame(u64) + stop{reason,cpu,pc}(u32 each)
                                           * + (v19) restore_done(u32) + restore_failed(u32). Every
                                           * accepted LST/ELS ends in exactly one: done counts once
                                           * the first frame of the restored timeline is in the
                                           * reply stream (so the reply that reports it carries
                                           * post-restore data), failed when the load was refused
                                           * or could not be applied. Monotonic per emulator run.
                                           * (v20) latest_frame(u32 @+32): the newest frame in the
                                           * server's ring, which a gap-free GET may be behind;
                                           * step_pending(u32 @+36): frames a STP granted that have
                                           * not been published yet. A client that has caught up
                                           * (served frame == latest_frame) with step_pending == 0
                                           * is looking at the end of the step.
                                           * Both are emulated-FRAME labels. Since the server
                                           * orders the ring by its own delivery sequence (a halt
                                           * and the frame it is inside can carry the same label),
                                           * served frame == latest_frame means "the same frame
                                           * label", NOT "every snapshot has been consumed": a
                                           * caller must keep issuing GETs to receive a snapshot
                                           * that is queued behind one with an equal label.
                                           * (v21) stop_seq(u32 @+40): the sequence number of the
                                           * stop in {reason,cpu,pc}; it advances with every halt
                                           * the emulator publishes and is not reset by a resume
                                           * (28 bits, wrapping). 0 = no halt yet.
                                           * (v23) pokes_applied(u32 @+44): WRM/WRS/LST-edit bytes
                                           * runs the emulate thread has written, counted per poke
                                           * request; pokes_dropped(u32 @+48): pokes the server could
                                           * not apply (mailbox full, no writer wired, or a window
                                           * the emulator cannot write); caps(u32 @+52): the
                                           * SE_LIVE_CAP_* bits below. Both counters are monotonic
                                           * per emulator run and wrap at 2^32.
                                           * (v27, no version bump) snapshot_timeline(u32 @+56): the
                                           * machine-state timeline (the perf record's timelineId, bumped
                                           * on every replacement of machine state) of THE SNAPSHOT THIS
                                           * REPLY CARRIES -- stamped when the slot was written, not when
                                           * the reply was built. 0 = unknown. It is the one number that
                                           * says which timeline the memory bytes in this very reply
                                           * belong to: the perf records beside them are drained from a
                                           * separate queue and can be of a newer timeline than a slot a
                                           * lagging GET is still serving, and a native load leaves the
                                           * pre-load slots in the ring. Compatibility: the control block's
                                           * length is in the header and a parser reads only the fields it
                                           * knows (a v27 parser accepts up to 64 bytes and reads 56), so a
                                           * server that sends 60 bytes still works with a client that
                                           * does not know the field, and a client reading a 56-byte block
                                           * from an older server reports the timeline as unknown. No
                                           * version bump on purpose: one would make every v27 client
                                           * refuse the server at its version check. */
#define SE_LIVE_CONTROL_TIMELINE_OFFSET 56
/* Server capability bits (control block +52, v23+). */
#define SE_LIVE_CAP_VDP_POKE    1u   /* a poke to the CRAM (0x05F00000..) or VDP1 frame buffer
                                      * (0x05C80000..) window is applied; without it the emulator's bus
                                      * writer drops those bytes silently, so a client must not offer
                                      * the edit. Also covers LST edits of type 0 in those windows. */
#define SE_LIVE_CAP_FRAME_GATE  2u   /* the top-of-frame gate is wired (apply.py --with-pause): pause,
                                      * frame step, LST and ELS take effect. Set once it has run. */
#define SE_LIVE_CAP_STATE_REWIND 4u  /* real savestate save + load hooks: the rewind stream is produced and
                                      * LST can be applied. Clear when the save hook is a stub. */
#define SE_LIVE_CAP_EXEC_BP     8u   /* execution breakpoints halt */
#define SE_LIVE_CAP_MEM_WATCH   16u  /* data (read/write) watchpoints halt */
#define SE_LIVE_CAP_INSN_STEP   32u  /* IST single-steps the halted CPU */
#define SE_LIVE_CAP_TRACEPOINTS 64u  /* TRC tracepoints fire */
#define SE_LIVE_CAP_EMU_SAVE   128u  /* ESV saves the emulator's own slots (v25+) */
#define SE_LIVE_CAP_PROFILER    256u  /* the perf block carries real counters (v26+). Semantics (v27, F14):
                                       * set from the FIRST reply of any counter-capable build, before
                                       * its first sample exists -- a build that will produce counters
                                       * says so up front. Independent of SE_LIVE_CAP_PROF_FUNCTIONS. */
#define SE_LIVE_CAP_PROF_FUNCTIONS 512u /* PRF's SE_LIVE_PROF_FUNCTIONS works: the emulator has the
                                      * per-instruction hook (a debugger build) to attribute with.
                                      * Set from the first reply of a debugger-enabled build; a
                                      * counter-capable build WITHOUT debugger support advertises
                                      * only SE_LIVE_CAP_PROFILER (before its first sample) and
                                      * leaves this clear. A debugger-enabled build advertises both.
                                      * Both bits are right in the very first reply: the emulator
                                      * registers its hooks and declares counters (SeExportPrepare /
                                      * SeExportSetPerfCapable) before listeners are admitted
                                      * (SeExportStart). */
#define SE_LIVE_CAP_HW_EVENTS  1024u /* HWE works and the hardware event section is produced (see "Hardware
                                      * event section"). Set from the first reply when the emulator
                                      * registered its enable hook (SeExportSetHwEventHook); a build
                                      * without hooks leaves it clear and the verb is never sent. */
#define SE_LIVE_CAP_TIMELINE   2048u /* reserved for the timeline profiler's TLN verb (Hardware mode). Not
                                      * advertised by any server yet: the recorder exists (SeTimeline.h,
                                      * se_timeline_capture.c) but the verb is not served. Contract:
                                      * Docs/ProfilerTimelineSchema.md. */
#define SE_LIVE_CAP_TIMELINE_FUNCTIONS 4096u /* reserved: the timeline's Hardware + functions mode */
#define SE_LIVE_MINVER_CAPS     24u  /* servers older than this report only SE_LIVE_CAP_VDP_POKE */
#define SE_LIVE_MINVER_POKEINFO 23u  /* servers older than this send no poke counters or caps */
#define SE_LIVE_SH2_REGS_LEN    92u        /* one CPU: 23 u32 (R[16],SR,GBR,VBR,MACH,MACL,PR,PC) */
#define SE_LIVE_SH2_LEN         (2u * SE_LIVE_SH2_REGS_LEN)   /* master + slave */

/* ---- What connecting to this endpoint grants (HOOK-03) ----
 *
 * This protocol is a PRIVILEGED LOCAL CONTROL CHANNEL, not a read-only viewer feed. Anything
 * that can connect can, by design: write any bus address through the emulator's debug/cheat
 * path (WRM -- work RAM and VDP VRAM; CRAM and the framebuffer too when the server has a VDP writer, SE_LIVE_CAP_VDP_POKE), write sound RAM (WRS), install
 * breakpoints and tracepoints, pause, step and resume the CPUs, inject controller input, and
 * restore a savestate (LST). That is what a debugger needs, and none of it is authenticated:
 * there is no handshake, no token, and no distinction between a viewer and a controller.
 *
 * So the transport is the only access control there is. The Unix socket and Windows named pipe
 * are reachable only by local users with filesystem/pipe permission to them. The TCP listener
 * binds loopback, which means every local process and every local user -- and, if a WebSocket
 * bridge is run with a wider bind or a permissive origin policy, whatever can reach that
 * bridge. Treat opening the TCP port as handing over write access to the emulated machine:
 * keep it on loopback, do not forward or expose it, and do not leave it listening on a shared
 * or multi-user host.
 *
 * Default endpoints. The TCP port is used for the web bridge: the browser build
 * tunnels a normal TCP connect over a WebSocket proxy to this port (the client
 * writes the endpoint as "tcp:host:port"). */
/* Overridable (-D) only so a test can listen somewhere of its own instead of on the endpoints a
 * running emulator is using; nothing else defines these. */
#ifndef SE_LIVE_DEFAULT_SOCK_PATH
#define SE_LIVE_DEFAULT_SOCK_PATH "/tmp/saturn_explorer.sock"
#endif
#define SE_LIVE_DEFAULT_PIPE_NAME "\\\\.\\pipe\\SaturnExplorer"
#ifndef SE_LIVE_DEFAULT_TCP_PORT
#define SE_LIVE_DEFAULT_TCP_PORT  6845
#endif
/* The browser build has no local socket, so it defaults to this TCP endpoint, which
 * the WebSocket->TCP bridge forwards to the emulator's export port (see the Yabause
 * README "Web (browser) live viewing"). */
#define SE_LIVE_DEFAULT_TCP_ENDPOINT "tcp:127.0.0.1:6845"

#endif /* SATURNEXPLORER_SE_LIVE_PROTOCOL_H */
