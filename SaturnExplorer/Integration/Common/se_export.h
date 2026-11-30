/* Saturn Explorer — portable live-tap memory-export server (drop-in module).
 *
 * Emulator-agnostic: SeExportSnapshot takes raw pointers, so this module needs none
 * of any emulator's headers or types. Each emulator's patcher (Integration/<emu>/)
 * copies this file + se_export.c + SeLiveProtocol.h into that emulator's source and
 * wires four calls into its frame loop:
 *   - SeExportInit()       at emulator init
 *   - SeExportSnapshot(...) once per frame, after the frame is drawn
 *   - SeExportGateFrame()  in the run loop, to honor pause / single-step
 *   - SeExportDeinit()     at emulator shutdown
 * (For Yabause those hook sites are YabauseInit / Vdp2VBlankOUT / the run loop /
 * YabauseDeInit — see Integration/Yabause/README.md.)
 *
 * It serves the current VDP1/VDP2 VRAM, CRAM, and VDP2 register struct to Saturn
 * Explorer's LiveDriver over a local socket (Unix domain socket / named pipe).
 */
#ifndef SE_EXPORT_H
#define SE_EXPORT_H

#include <stddef.h>
#include "SeLiveProtocol.h"
#include "SeHwEvents.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SaturnExplorer tap version — the "SE version" shown in the patched emulator's
 * window title. Bump when the tap's behaviour changes. */
#define SE_EXPORT_VERSION "1.0"

/* Returns a static, reusable string to append to the emulator's window title,
 * marking the build as SaturnExplorer-tapped, e.g.
 *   "(SaturnExplorer Enabled. 1.0 / Mednafen 1.32.1)"
 * emu_name / emu_rev are the emulator's own name + version it was built against
 * (pass its version macro, e.g. MEDNAFEN_VERSION or VERSION); either may be NULL.
 * The returned pointer is to a shared static buffer — copy it if you need to keep it. */
const char* SeExportTitleSuffix(const char* emu_name, const char* emu_rev);

/* Start the export server (background thread + local socket). Returns 0 on
 * success, non-zero on failure (Yabause keeps running either way). */
int SeExportInit(void);

/* The same startup in two steps, for an emulator that has hooks to install (F14).
 *   SeExportPrepare()  locks, state and the savestate machinery, with the server marked running (a
 *                      save hook registered now can start its worker). No listener exists yet, so
 *                      nothing can ask for capabilities or race the registrations.
 *   ... register every hook: SeExportSet*Hook, SeExportSetDebugCaps, SeExportSetPerfCapable ...
 *   SeExportStart()    admit listeners. The first reply already describes everything registered.
 * SeExportInit() is Prepare + Start. Prepare clears everything a previous init/deinit cycle left
 * behind (profiler records and sequence, declared capabilities, the profiler hook). */
int SeExportPrepare(void);
int SeExportStart(void);

/* Declare that this build produces profiler counters (SeExportPublishPerf), so
 * SE_LIVE_CAP_PROFILER is advertised from the first reply instead of after the first sample.
 * Call between Prepare and Start. A build without counters never calls it. */
void SeExportSetPerfCapable(int capable);

/* The identity of the emulated frame now executing, for stamping its profiler record
 * (SeExportPerfInfo.timelineId / frameNo, SE_PERF_VALID_IDENTITY). Emulate thread. The number is
 * reserved at the top-of-frame gate, after any pending load was applied, and committed when
 * SeExportEndFrame runs, so it is correct whether the frame took no snapshot, one, or several
 * halts. Returns 1 (always available once initialized). */
/* The sampleSeq of the newest profiler record published so far (0 = none). The reply header carries
 * the same number as newestSeq; this is the producer-side view, for a test that publishes a known
 * workload and drains the client until it has seen exactly this sequence. */
unsigned long long SeExportPerfNewestSeq(void);

/* Read-only, for a test's stand-in emulator: the most records any attached connection has not been
 * sent yet (0 = none attached, or none has had a reply). The ring is 16 deep; a producer that waits
 * while this approaches it cannot overrun a slow reader. Not part of the protocol. */
unsigned long long SeExportPerfBacklog(void);

/* One connection's position in the profiler ring, and the builder of its reply section (the
 * server's own code path, exposed so a test can drive it without a socket). Zero-initialize a
 * cursor per connection: 'started' stays 0 until the first reply is built, which is what decides
 * "this connection starts at the newest record" (not a loss) even when that reply is empty. */
typedef struct SeExportPerfCursor { unsigned long long sent; int started; } SeExportPerfCursor;
#define SE_EXPORT_PERF_HEADER_LEN 28u
#define SE_EXPORT_PERF_SECTION_MAX (SE_EXPORT_PERF_HEADER_LEN + SE_LIVE_PERF_MAX_PER_REPLY * (4u + SE_LIVE_PERF_MAX_LEN))
size_t SeExportBuildPerfSection(SeExportPerfCursor* cursor, unsigned char* out);

int SeExportFrameIdentity(unsigned int* timelineId, unsigned long long* frameNo);

/* ---- Hardware event log (opt-in HWE verb; layout in SeLiveProtocol.h "Hardware event section") ----
 *
 * SeExportSetHwEventHook: register the routine that applies the union of the connections' enable
 * masks (SE_HWEV_EN_*) in the emulator, plus the bits this build has hooks for. Call before
 * SeExportStart, like SeExportSetProfilerHook; registering is what advertises
 * SE_LIVE_CAP_HW_EVENTS. 'set' runs on the emulate thread at a frame boundary or gate.
 *
 * SeExportQueueHwEvent: emulate thread. Appends to the event ring; 'frame' is overwritten here.
 * A no-op when no client is connected.
 *
 * SeExportHwEventMask: the mask the emulate thread is running with (for tests).
 *
 * SeExportBuildHwSection: the server's own builder of one reply's section for a connection,
 * exposed so a test can drive it without a socket (as SeExportBuildPerfSection). Zero-initialize
 * the cursor per connection. 'out' must hold SE_EXPORT_HW_SECTION_MAX bytes; returns bytes written. */
void SeExportSetHwEventHook(void (*set)(unsigned int mask), unsigned int supportedMask);
void SeExportQueueHwEvent(const SeHwEvent* ev);
unsigned int SeExportHwEventMask(void);
/* noSlot: the connection's request cannot be recorded (all connection slots taken); its section then reports
 * supportedMask 0, which a client reads as "unavailable". */
typedef struct SeExportHwCursor { unsigned long long sent; int started; int noSlot; } SeExportHwCursor;
#define SE_EXPORT_HW_SECTION_MAX (SE_LIVE_HWEV_HDR_LEN + SE_LIVE_HWEV_MAX_PER_REPLY * SE_LIVE_HWEV_REC_LEN)
size_t SeExportBuildHwSection(SeExportHwCursor* cursor, unsigned char* out);

/* The emulator replaced its machine state by itself (a native savestate load, not one the server
 * asked for): the next frame belongs to a new timeline. Call from the emulator's post-load path, on
 * any thread. A load the server itself ordered (rewind, slot load) is recognized and counted once. */
void SeExportNotifyStateLoaded(void);

/* Non-zero while at least one client (Saturn Explorer) is attached. SeExportSnapshot already
 * skips everything when nothing is attached; this lets the emulator's frame hook also skip the
 * work it does to BUILD the arguments (byte-swapping VRAM into big-endian scratch, serializing
 * SCSP voices) instead of preparing a snapshot that would be dropped. Safe before
 * SeExportInit -- returns 0. */
int SeExportHasClient(void);

/* Install what the server thread has published -- breakpoints, watchpoints, tracepoints -- by
 * running the install hooks on the CALLING thread, which must be the emulate thread: the only one
 * that reads what they change. SeExportGateFrame and SeExportSnapshot do this themselves; a glue
 * that returns before reaching either on frames where nothing is attached (so that a client leaving
 * has its breakpoints dropped promptly) calls this first. Cheap when nothing is pending.
 *
 * This form declares a FRAME BOUNDARY (F6): a pending profiler request (function attribution on /
 * off) is applied too, for the next frame. The mode is latched per frame, so a request is never
 * applied part-way through one: call SeExportApplyInstallsMidFrame from anywhere inside a frame
 * (a snapshot hook, a halt), which installs everything but leaves the profiler request pending. */
void SeExportApplyInstalls(void);
void SeExportApplyInstallsMidFrame(void);

/* Copy the current Saturn memory into the export double-buffer. Call once per
 * frame, e.g. at the end of Vdp2VBlankOUT(), passing Yabause's globals:
 *   sh2regs_struct m, s;
 *   SH2GetRegisters(MSH2, &m); SH2GetRegisters(SSH2, &s);
 *   SeExportSnapshot(Vdp1Ram, Vdp2Ram, Vdp2ColorRam, Vdp2Regs,
 *                    Vdp1Regs, LowWram, HighWram, VIDSoftGetVdp1FrameBuffer(),
 *                    &m, &s);
 * Sizes are fixed by the hardware. 'vdp1_regs_struct' is Yabause's `Vdp1` struct
 * (its first 11 u16 fields TVMR..MODR); this module builds the hardware-offset
 * register image from it. 'vdp1_fb_256k' is the VDP1 frame buffer (drawn output,
 * 256 KiB RGB555). Note: the *global* `Vdp1FrameBuffer` is only a fallback in
 * Yabause — real pixels live in the active video core, so apply.py adds a tiny
 * VIDSoftGetVdp1FrameBuffer() accessor returning VIDSoft's displayed front bank.
 * (VIDOGL keeps pixels on the GPU and would need a read-back instead.) 'msh2_regs'
 * and 'ssh2_regs' are Yabause `sh2regs_struct` values (R[16], SR, GBR, VBR, MACH,
 * MACL, PR, PC — 23 u32) for the master and slave SH-2, feeding the disassembler /
 * Assembly panel. Any argument may be NULL (that section is zeros). */
/* 'sound_ram_512k' (v13+) is the emulator's 512 KiB SCSP sound RAM (the 68000 sound
 * program + PCM tone bank + sequences); NULL zero-fills the sound-RAM block. It is the
 * last argument so older call sites that don't pass it still compile if recompiled — but
 * the wire block is only served when the argument is non-NULL. */
/* 'scsp_slots_block' (v14+) is SE_LIVE_SCSP_BLOCK_LEN bytes: 32 decoded SCSP voice records
 * in the fixed little-endian layout documented in SeLiveProtocol.h. The emulator glue builds
 * it from its own decoded slot struct. NULL omits the slot block (the Sound panel then shows
 * no voices). Last arg for the same forward-compat reason as sound_ram_512k. */
/* 'cd_status_block' (v15+) is SE_LIVE_CD_BLOCK_LEN bytes: the CD-block status record in the
 * fixed little-endian layout documented in SeLiveProtocol.h (current FAD + play range +
 * state). NULL omits it (Disc Explorer shows no live read position). Last arg, same forward-
 * compat reason. */

void SeExportSnapshot(const void* vdp1_vram_512k, const void* vdp2_vram_512k,
                      const void* cram_4k, const void* vdp2_regs_struct_288,
                      const void* vdp1_regs_struct, const void* wram_low_1m,
                      const void* wram_high_1m, const void* vdp1_fb_256k,
                      const void* msh2_regs, const void* ssh2_regs,
                      const void* sound_ram_512k, const void* scsp_slots_block,
                      const void* cd_status_block);

/* Call once per frame, when the emulator has FINISHED it -- after the last of its own end-of-frame
 * work -- on the emulate thread. Takes the savestate (rewind, v16+) for the frame SeExportSnapshot
 * published. It is separate because the savestate has to be taken at the point a load reproduces
 * (the end of a frame), which is not where an emulator necessarily has the frame's pictures ready
 * (Mednafen has them part-way through the frame's run loop). A glue that never calls this records
 * pictures but no savestates. */
void SeExportEndFrame(void);

/* Wire the module's breakpoint installers to Yabause's SH2 breakpoint API (v5+).
 * 'add' installs one execution breakpoint: add(cpu, address). 'clear' removes all
 * breakpoints. Both may be NULL (breakpoints then round-trip over the protocol but don't
 * install). Call once after SeExportInit, e.g.
 * SeExportSetBreakpointHooks(SeYabauseAddExecBp, SeYabauseClearBps).
 *
 * 'cpu' is RESERVED: execution breakpoints are shared across both SH-2s, so an installer
 * must arm BOTH cores and ignore this argument. An emulator whose breakpoint API is
 * per-core (Yabause's SH2AddCodeBreakpoint takes the core) must therefore call it twice --
 * honouring 'cpu' there would make a breakpoint master-only, since the client always sends
 * 0 for an execution breakpoint. The argument is kept so the signature does not change. */
void SeExportSetBreakpointHooks(void (*add)(int cpu, unsigned int address),
                                void (*clear)(void));

/* Wire the module's memory (data) breakpoint installer (v5+). add(cpu, address, size,
 * kind) installs one watchpoint over [address, address+size) with kind 1 = read,
 * 2 = write, 3 = read/write; size is 1/2/4 bytes (the Saturn's 8/16/32-bit accesses).
 * SeExportSetBreakpointHooks' 'clear' also clears these. May be NULL (memory
 * breakpoints then round-trip over the protocol but don't install). */
void SeExportSetMemBreakpointHook(void (*add)(int cpu, unsigned int address,
                                              unsigned int size, unsigned int kind));

/* Call from Yabause's SH2 breakpoint callback when the master/slave core hits an
 * execution breakpoint (cpu 0 = master, 1 = slave; pc = the halted PC). Latches a
 * stop event and holds the emulator paused; the next snapshot reports it so the
 * debugger can jump to the PC. A resume / single-step from the debugger clears it. */
void SeExportNotifyStop(int cpu, unsigned int pc);

/* Instruction stepping (v12+). The emulator's per-instruction debug hook drives these:
 *  - SeExportNotifyStep(cpu, pc): latch a stop as SE_LIVE_STOP_STEP (a completed step),
 *    the step analog of SeExportNotifyStop.
 *  - SeExportNotifyDmaStop(cpu, pc): a halt that did NOT come from the per-instruction hook --
 *    an SCU-DMA watchpoint, which stops between instructions. Latched as SE_LIVE_STOP_DMA_WATCH,
 *    so the client knows the cause without inferring it from the instruction at 'pc'. 'pc' is the instruction the CPU is
 *    about to execute, which has not run yet (so its first presentation after a step is not a
 *    retirement, unlike the hook's own halts, where the instruction at the halt PC runs next).
 *  - SeExportInsnStepBegin(): call right after the halt gate releases; returns 1 if an
 *    instruction step (IST verb) was requested, activating its budget -- the caller then
 *    arms continuous per-instruction hooking.
 *  - SeExportInsnStepTick(cpu, pc, selfBranchTaken): call from the per-instruction hook with the
 *    CPU's current PC; returns 1 when the step budget is spent (halt here). Only the stepped CPU
 *    is counted, and only retired instructions count: a repeated PC (the SH-2 bus-stalled behind
 *    a DMA) does not spend budget, so a step from a DMA-watchpoint halt advances one real
 *    instruction instead of pinning the PC. A PC alone cannot say whether an instruction
 *    retired when it branches to itself, so the caller -- which can decode it -- passes
 *    selfBranchTaken = 1 when the instruction at 'pc' is a branch that will be taken back to
 *    'pc'; a repeated PC then is a retirement. Pass 0 when unknown.
 * Every halt also ends the step that was in progress and advances the stop sequence number
 * (control block +40), which is how a client tells a new halt from the one it already has. */
void SeExportNotifyStep(int cpu, unsigned int pc);
void SeExportNotifyDmaStop(int cpu, unsigned int pc);
int  SeExportInsnStepBegin(void);
int  SeExportInsnStepTick(int cpu, unsigned int pc, int selfBranchTaken);

/* Wire the module's work-RAM poke to the emulator's byte writer (v6+), so the Hex
 * Editor can edit a running game: write(address, value) writes one byte. On this
 * Yabause that's MappedMemoryWriteByteNocache(MSH2, addr, val) — MappedMemoryWriteByte
 * is only a function-pointer field on SH2_struct, not a callable function. May be
 * NULL (writes are then dropped). Writing byte-by-byte at Saturn addresses preserves
 * big-endian order without a manual swap. Call once after SeExportInit, e.g.
 * SeExportSetMemWriteHook(SeYabauseWriteByte).
 *
 * Wiring this hook is what turns the export channel from a viewer into a write channel: any
 * client that can connect can then write any bus address the emulator's writer accepts, with no
 * authentication anywhere in the protocol. Leave it NULL for a read-only tap. See
 * SeLiveProtocol.h ("What connecting to this endpoint grants") before exposing the TCP port. */
void SeExportSetMemWriteHook(void (*write)(unsigned int address, unsigned char value));

/* Wire a sound-RAM byte poke (v13+), so the Hex Editor's Sound RAM tab / the music-swap
 * prototype can write the running game's SCSP RAM. write(offset, value) writes one byte at
 * a 0-based offset within the 512 KiB sound RAM. May be NULL (sound-RAM writes are then
 * dropped). Call once after SeExportInit, e.g. SeExportSetSoundWriteHook(SeMednafenWriteSoundByte). */
void SeExportSetSoundWriteHook(void (*write)(unsigned int offset, unsigned char value));
/* VDP write hook (v23+): writes one byte at a Saturn bus address in the CRAM (0x05F00000..) or
 * VDP1 frame-buffer (0x05C80000..) window, which the emulator's ordinary bus writer does not
 * reach. Setting it advertises SE_LIVE_CAP_VDP_POKE to clients. NULL (the default) leaves those
 * windows unwritable. Called on the emulate thread. */
void SeExportSetVdpWriteHook(void (*write)(unsigned int address, unsigned char value));

/* Wire full-savestate save/load (v16+), enabling the rewind timeline's "Play from here":
 * a per-frame savestate ring (delta-compressed on a worker thread) that the client can ask
 * the emulator to restore. Setting the SAVE hook is what turns the feature on.
 *   save(buf, cap): write the current full emulator savestate into buf (up to cap bytes) and
 *     return the number of bytes written; when buf is NULL, return the required size (probe).
 *     Runs on the emulate thread at a frame boundary (called from SeExportSnapshot).
 *   load(buf, len): restore the emulator from a full savestate image; return 0 on success.
 *     Runs on the emulate thread at the frame gate (via the LST verb). May be NULL.
 * Both are byte-opaque to se_export; the glue maps them to e.g. MDFNSS_SaveSM/MDFNSS_LoadSM.
 * Requires the pause gate (SeExportGateFrame) to be installed. Call once after SeExportInit. */
void SeExportSetSaveStateHook(size_t (*save)(unsigned char* buf, size_t cap));
void SeExportSetLoadStateHook(int (*load)(const unsigned char* buf, size_t len));

/* Wire the emulator's OWN numbered save slots (v17+) -- the ones its save-state hotkeys
 * use -- so the client can list and load them without knowing where they live on disk.
 *   info(slot, mtime): 1 if that slot holds a state, else 0; *mtime gets its modification
 *     time in unix seconds (0 if unknown). Called once per slot while building a reply.
 *   load(slot): have the emulator load its own slot; return 0 on success. Runs on the
 *     emulate thread at the frame gate, like the LST restore.
 * Either may be NULL, in which case the inventory reports no slots and the ELS verb is a
 * no-op. Call once after SeExportInit. */
void SeExportSetEmuSlotHooks(int (*info)(unsigned int slot, unsigned long long* mtime),
                             int (*load)(unsigned int slot));
/* The save half (v25, ESV): save(slot) has the emulator write its own slot; return 0 on success.
 * Runs on the emulate thread between frames (SeExportEndFrame, or the frame gate while paused).
 * NULL = not offered (no SE_LIVE_CAP_EMU_SAVE). Call once after SeExportInit. */
void SeExportSetEmuSlotSaveHook(int (*save)(unsigned int slot));

/* Wire controller input injection (v7+), so the Saturn Explorer controller panel can
 * drive the running game directly. set(port, buttons) receives the emulator-agnostic
 * SE_PAD_* bitmask; the glue latches it and feeds the emulated pad for `port`,
 * bypassing the emulator's own host-input mapping. May be NULL (input is dropped).
 * Call once after SeExportInit, e.g. SeExportSetInputHook(SeMednafenSetPad). */
void SeExportSetInputHook(void (*set)(unsigned int port, unsigned int buttons));

/* Wire the emulator's live host keyboard bindings (v10+), so the Saturn Explorer
 * controller panel can mirror the user's keys (e.g. WASD) automatically — no config-file
 * upload. get(port, out[13]) fills out with the USB-HID scancode bound to each Saturn pad
 * button (ascending SE_PAD_* order: UP,DOWN,LEFT,RIGHT,A,B,C,X,Y,Z,L,R,START), -1 where no
 * keyboard key is bound; returns the count matched. May be NULL (the keymap block is then
 * all -1 and the client keeps its own defaults). Call once after SeExportInit. */
void SeExportSetKeyMapHook(int (*get)(unsigned int port, int out[13]));

/* Wire a port device-type query (v12+), so Saturn Explorer can report the emulator's
 * controller configuration for ports 1 & 2 whenever a client connects. get(port) returns
 * a short human-readable device name ("Digital Control Pad", "3D Control Pad", "Mouse",
 * ...) for port 0/1. May be NULL (nothing is logged). Call once after SeExportInit. */
void SeExportSetPortInfoHook(const char* (*get)(unsigned int port));

/* Wire tracepoint installation (v8+). set(count, descs) receives 'count'
 * SE_LIVE_TRACE_DESC_LEN descriptors {id,cpu,address,flags} (u32 LE) whenever the
 * client's tracepoint set changes; the glue arms a PC trap at each enabled address.
 * May be NULL (tracepoints then never fire). */
void SeExportSetTracepointHook(void (*set)(unsigned int count, const unsigned char* descs));

/* Queue a fired tracepoint event (v8+). The glue calls this from the CPU thread when a
 * tracepoint PC is hit, passing the tracepoint id, cpu (0/1), and the captured SH-2
 * registers (23 u32 in se_sh2_regs order: r[0..15],pc,pr,sr,gbr,vbr,mach,macl; NULL
 * queues zeros). The frame is stamped internally. The server drains these into the
 * reply; the client formats the message from the captured registers. */
void SeExportQueueTraceEvent(unsigned int id, unsigned int cpu, const unsigned int* regs);

/* Queue a diagnostic log line (v11+). Any-thread safe; 'msg' is copied and truncated to
 * SE_LIVE_LOG_LINE_LEN-1 characters (NULL ignored). The server drains these into each
 * reply's log block and the client shows them in its Log window — a console-free way for
 * the emulator glue to surface diagnostics (e.g. the controller input it receives). */
void SeExportLog(const char* msg);

/* Shadow call stack (v9+). The glue records control flow as it executes so the client
 * gets a dependable (● Confirmed) call stack instead of reconstructing one heuristically.
 * Call from the CPU thread. 'callSite' is the calling/trapping instruction, 'func' the
 * call target (the frame's function entry), 'ret' the return address, 'sp' R15 for the
 * frame, 'cycle' a monotonic cycle stamp (0 if unavailable). cpu is 0 master / 1 slave.
 * The frame number is stamped internally.
 *
 * A frame is tagged with what created it, and only the matching return may remove it:
 *
 *   bsr/bsrf/jsr    -> SeExportPushFrame           rts -> SeExportPopFrame
 *   exception entry -> SeExportPushExceptionFrame  rte -> SeExportPopExceptionFrame
 *
 * That pairing is not bookkeeping pedantry, it is SH-2 semantics: `rts` returns to PR,
 * which only a call wrote, while `rte` returns to the PC the *hardware* pushed onto R15
 * when it took the exception. An interrupt executes no call instruction, so nothing is
 * ever pushed for it; letting its `rte` pop deleted a frame belonging to the interrupted
 * program, and a Saturn takes many interrupts per emulated frame (VBlank in/out, HBlank,
 * SCU timers, SCSP), so the stack drained to empty within a frame or two. A handler's own
 * calls still push and pop normally, so the depth is back to the interrupted program's by
 * the time the handler returns.
 *
 * SeExportPopExceptionFrame takes R15 at the `rte`. SH-2 `rte` pops PC and SR from R15,
 * so that value equals the 'sp' recorded at the entry it returns from; requiring the
 * match keeps an exception we never observed (an interrupt taken inside a handler we did
 * record) from unwinding a frame that is not its own. An `rte` matching nothing therefore
 * leaves the stack exactly as it is — which is the normal case for a glue that can only
 * see exception entries that are instructions (`trapa`, whose return address is PC+2 and
 * whose entry leaves the handler running at R15 - 8) and not asynchronous interrupts.
 *
 * Depth saturates at SE_CALLSTACK_CAP. Frames past it are counted rather than stored, so
 * their returns unwind the counter instead of deleting a stored frame that is still live.
 * Only `rts` consumes that counter: an overflowed frame kept no kind and no sp, so `rte`
 * cannot tell whether one is its own and declines to guess.
 *
 * SeExportResetCallStack drops a CPU's stack at a discontinuity — anything that replaces
 * the emulated machine's own stack wholesale, e.g. a savestate restore or a rewind.
 * Recorded frames describe a timeline that no longer exists after one. */
#define SE_CALLSTACK_CAP 256u
void SeExportPushFrame(int cpu, unsigned int callSite, unsigned int func,
                       unsigned int ret, unsigned int sp, unsigned long long cycle);
void SeExportPushExceptionFrame(int cpu, unsigned int site, unsigned int handler,
                                unsigned int ret, unsigned int sp, unsigned long long cycle);
void SeExportPopFrame(int cpu);
void SeExportPopExceptionFrame(int cpu, unsigned int sp);
/* The same two, told where the return LANDED (the first PC presented after its delay slot). Function
 * ownership (F9) is restored to the parent only when the landing is the frame's recorded return
 * address and the parent was known when the call was made; the plain forms never restore it.
 * Frames are removed identically by both. */
void SeExportPopFrameAt(int cpu, unsigned int landing);
void SeExportPopExceptionFrameAt(int cpu, unsigned int sp, unsigned int landing);
/* F9. The code running on 'cpu' is no longer provably the innermost frame's function (an exception
 * was entered, a computed jmp / braf that may be a tail call completed): SeExportCurrentFunction says
 * 0 until a call or a matching return proves ownership again. 'lostObservation' (instructions ran
 * unwatched, e.g. the continuous hook was dropped) additionally distrusts every frame recorded so far,
 * since any of them may have returned unseen. A call pushed while ownership is unknown names the
 * callee, and a return to that unknown parent makes ownership unknown again. */
void SeExportOwnershipInvalidate(int cpu, int lostObservation);
/* F9 follow-up: unconditional jumps (bra / jmp @Rn / braf). SeExportNoteExecuted is called for every
 * instruction presented while attribution is on (it extends the owner's observed extent);
 * SeExportUncondJumpLanded when a jump completes at 'landing' (rules in se_export.c). It returns
 * SE_JUMP_NEED_REGS, with nothing changed, when only SP / PR at the landing can decide: ask again with
 * haveRegs = 1 and those values. */
#define SE_JUMP_DONE       0
#define SE_JUMP_NEED_REGS  1
void SeExportNoteExecuted(int cpu, unsigned int pc);
int SeExportUncondJumpLanded(int cpu, unsigned int landing, int haveRegs, unsigned int sp, unsigned int pr);
void SeExportResetCallStack(int cpu);

/* A number that changes every time a stack is reset. A glue that keeps control flow in flight
 * between two instructions (a call or return waiting out its delay slot) compares it to drop what
 * it was holding when the timeline it belonged to has been replaced. */
unsigned int SeExportCallStackEpoch(int cpu);   /* per CPU: moves when THAT CPU's stack is reset */

/* Serialize one CPU's shadow stack into the v9 wire block: u32 frameCount (capped at
 * SE_LIVE_CALLSTACK_MAX) then that many SE_LIVE_CALLFRAME_LEN frames, innermost first.
 * 'out' must hold SE_LIVE_CALLSTACK_BLOCK_MAX bytes; returns the bytes written. The
 * whole read happens under one lock hold — the CPU thread pushes and pops between
 * instructions, so a depth sampled and then released would index slots above the live
 * top and ship frames that had already been popped. Exposed (rather than inlined into
 * the server loop) so the recording model is testable without an emulator. */
unsigned int SeExportSerializeCallStack(int cpu, unsigned char* out);

/* Frame gate for pause / single-step. Call once at the top of each emulated
 * frame in Yabause's run loop; returns 1 if the frame should run, 0 if the
 * debugger is holding it paused. When it returns 0 it has already slept ~2 ms
 * internally, so just spin on it — no host sleep needed:
 *   while (!SeExportGateFrame()) { }
 * When resumed or single-stepped from Saturn Explorer, it releases frames again.
 * Returns 1 when the server isn't running, so an un-paused build is unaffected. */
int SeExportGateFrame(void);

/* The same gate, for an emulator that holds a debugger halt INSIDE its CPU hook (an instruction
 * breakpoint, a step, a watchpoint): spin on it there instead of on SeExportGateFrame. It applies
 * breakpoint/tracepoint edits and honours resume and instruction steps, but never a state load --
 * loading mid-instruction resumes a different machine from the one saved. A load that arrives
 * while halted releases the halt instead, and the next SeExportGateFrame applies it. */
int SeExportGateHalt(void);

/* What the emulator's debugger hooks can really do, as SE_LIVE_CAP_* bits (EXEC_BP, MEM_WATCH,
 * INSN_STEP, TRACEPOINTS). Reported to the client (v24) so it offers only working controls; a
 * build whose hooks compile to stubs passes 0. Call once after SeExportInit. Defaults to 0. */
void SeExportSetDebugCaps(unsigned int caps);

/* ---- Profiler (v26, record v27). See SePerfCounters.h for the counters and the function key. ----
 *
 * SeExportPublishPerf: call once per emulated frame, on the emulate thread, with that frame's
 * totals. It is what makes the server advertise SE_LIVE_CAP_PROFILER.
 *
 * SeExportSetProfilerHook: register the routine that arms or disarms function attribution in the
 * emulator (flags = SE_LIVE_PROF_*). It is called on the emulate thread, at a frame boundary or a
 * gate, and only when the flags change. Register it only when the emulator really has a
 * per-instruction hook: registering is what advertises SE_LIVE_CAP_PROF_FUNCTIONS.
 *
 * SeExportProfilerFlags: the flags in force. SeExportCurrentFunction: entry address of the
 * function the shadow call stack says 'cpu' is in, or 0 when it cannot say; emulate thread only. */
/* The v27 per-record fields beyond the counters and the function list (layout: SeLiveProtocol.h,
 * "Perf section"). 'valid' (SE_PERF_VALID_*) says which of the others are real; a producer that
 * has not implemented one leaves its bit clear and the field zero. sampleSeq is assigned by the
 * server, not here. */
typedef struct SeExportPerfInfo
{
    unsigned int       valid;            /* SE_PERF_VALID_* */
    unsigned int       timelineId;       /* SE_PERF_VALID_IDENTITY */
    unsigned long long frameNo;          /* SE_PERF_VALID_IDENTITY */
    unsigned int       mode;             /* SE_PERF_VALID_MODE: SE_LIVE_PROF_* latched for the frame */
    unsigned int       cacheMode;        /* SE_PERF_VALID_CACHE: SE_PERF_CACHE_* */
    unsigned int       satFlags;         /* SE_PERF_VALID_OTHER: SE_PERF_SAT_* */
    unsigned long long otherNotAdmitted[2];   /* SE_PERF_VALID_OTHER: master, slave */
    unsigned long long otherEvicted[2];       /* SE_PERF_VALID_OTHER: master, slave */
} SeExportPerfInfo;

/* 'info' may be NULL: nothing beyond the counters is available (valid = 0). */
void SeExportPublishPerf(const unsigned long long* counters, unsigned int count,
                         const unsigned int* fnKeys, const unsigned int* fnCycles,
                         unsigned int fnCount, unsigned int fnOtherCycles,
                         const SeExportPerfInfo* info);
void SeExportSetProfilerHook(void (*set)(unsigned int flags));
unsigned int SeExportProfilerFlags(void);
unsigned int SeExportCurrentFunction(int cpu);

/* Stop the server thread and free resources. */
void SeExportDeinit(void);

#ifdef __cplusplus
}
#endif

#endif /* SE_EXPORT_H */
