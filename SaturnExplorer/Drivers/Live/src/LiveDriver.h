/* Saturn Explorer — Live driver (Seam A). Connects to a running, patched Yabause
 * over a local socket (see SeLiveProtocol.h) and serves its VDP state to the core
 * as an se_data_source, refreshed on a background thread. Native only (threads +
 * sockets) — not part of the WASM/web build.
 */
#ifndef SATURNEXPLORER_LIVE_DRIVER_H
#define SATURNEXPLORER_LIVE_DRIVER_H

#include "saturnexplorer/SeDataSource.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Edits are aimed at the session the calling thread last captured. Writes, loads, steps and
 * slot loads made after the connection has been replaced -- but before the thread has captured
 * the new emulator's first snapshot -- are refused (0 bytes / nonzero), because they were made
 * against a display of a machine that is no longer there. */

/* Open a live connection. 'endpoint' is the local socket path (POSIX) or named
 * pipe (Windows); pass NULL for the platform default (SE_LIVE_DEFAULT_*). On
 * success returns SE_OK and fills '*out' (whose 'close' stops the poll thread on
 * se_destroy). Returns SE_ERR_IO if the emulator isn't reachable. */
se_result se_live_open(const char* endpoint, se_data_source* out);

/* The live protocol version last reported by the connected server, or 0 if not
 * connected / not a live source. Compare against SE_LIVE_VERSION to detect a
 * client/emulator version mismatch. 'ds' must be an se_data_source filled by
 * se_live_open. */
uint32_t se_live_server_version(const se_data_source* ds);

/* How many times the poll thread has attached to an emulator: 1 once the first snapshot has
 * arrived, then one more for every reconnect that gets one. The number advances together with
 * the first snapshot of the new connection (not at connect time), so a client that sees it
 * change captures the NEW emulator's data and never the previous one's; edits and loads queued
 * for a connection that ended are discarded rather than carried to the next. The thread reconnects on its own when the emulator goes
 * away and comes back, and the protocol carries nothing identifying the process, so a
 * client that watches only for errors never learns it is now talking to a different
 * emulator -- stop one game, launch another on the same endpoint, and the same se_context
 * keeps streaming. Anything the client derived from the previous run (recorded frames, a
 * call stack, a scrub position) belongs to a run that has ended: poll this and drop that
 * state when it changes. 0 if 'ds' is not a live source. */
uint32_t se_live_connection_generation(const se_data_source* ds);

/* 1 while the poll thread holds a working connection to an emulator (it has completed an exchange on it
 * and no read on it has failed since), 0 while it is waiting to reconnect -- the emulator exited, or has
 * not started yet -- or if 'ds' is not a live source. The source itself stays open across that gap and
 * reattaches on its own, so this, not the source being open, says whether an emulator is there now. */
int se_live_attached(const se_data_source* ds);

/* The connection generation of the snapshot the CALLING THREAD last captured -- the session the
 * display it is drawing belongs to -- or 0 before its first capture. Differs from
 * se_live_connection_generation while the connection has been replaced and the thread has not yet
 * captured the new emulator. A client that reconciles per-session state (pending edits, recorded
 * history) must key it to THIS number, read after its capture: the connection generation can
 * advance between a check and the capture that follows it, so reconciling against it leaves a
 * window in which the display belongs to a session the client has not adopted. Edits are
 * accepted only while this equals the connection generation. */
uint32_t se_live_captured_generation(const se_data_source* ds);

/* The identity the SERVER stamped on the snapshot the CALLING THREAD last captured (or is
 * capturing): the machine-state timeline its memory belongs to, and its frame number. Returns 1
 * and fills both when the server states a timeline for that snapshot (control block +56, sent by
 * servers built after the field was added; the field is within the v27 control block's tolerated
 * length, so no version bump). Returns 0 when the capture's timeline is unknown -- an older
 * server, no capture yet, or a source that is not live -- and then 'frame' is still filled when
 * a capture exists, 'timeline' is 0. A client that pairs the capture's bytes with an identity must
 * use THIS one: the perf stream's identity is delivered separately and can belong to a newer
 * timeline than a lagging capture. */
int se_live_captured_identity(const se_data_source* ds, uint32_t* timeline, uint64_t* frame);

/* The content revision of the snapshot the CALLING THREAD last captured (the one being captured,
 * inside a begin/end capture pair), or 0 before its first capture or for a source that is not
 * live. Two captures of the same source that report the same non-zero value hold byte-identical
 * content -- memory, registers, frame, stop, call stacks, restore counters -- because the number
 * moves exactly when a published snapshot differs from the one before it (the same test as
 * se_live_capture_unchanged, taken after the capture instead of before it, so a snapshot
 * published between the check and the capture cannot be counted as a repeat). A client that
 * keys a result on the context's derive serial, which moves on every capture, reads this after
 * each capture to learn that the serial moved for nothing. */
uint64_t se_live_captured_revision(const se_data_source* ds);

/* How many state loads (rewind LST, emulator slot ELS) the emulator has applied and refused
 * since this run started (v19+). Every load request ends in exactly one of the two, and "done"
 * is counted only once the first frame of the restored timeline is in the reply stream, so a
 * client that reads these and THEN captures holds a snapshot at least as new as the counts.
 * Returns 1 and fills both when known; 0 for a pre-v19 server, no snapshot yet, or a source
 * that is not live -- the caller then has no completion signal and must say so. */
int se_live_restore_state(const se_data_source* ds, uint32_t* done, uint32_t* failed);

/* Poke accounting (the Hex Editor's emulator edits). 'applied' and 'dropped' are what the
 * emulator's own thread reports having written / not been able to write (v23+, per emulator run);
 * 'lost' counts pokes this side accepted and definitely never sent -- queued when the connection
 * dropped, or refused by a version gate -- and 'unconfirmed' the one that was on the wire when the
 * connection failed before its reply: the emulator may or may not have applied it. Both keep
 * counting across reconnects, so a client that remembers the last value it showed never misses one. 'caps' is the server's
 * SE_LIVE_CAP_* word (0 until known). Any pointer may be null. Returns 1 when the server reports
 * poke info (v23+), 0 otherwise -- 'lost' is still filled then. */
int se_live_poke_info(const se_data_source* ds, uint32_t* applied, uint32_t* dropped,
                      uint32_t* lost, uint32_t* unconfirmed, uint32_t* caps);

/* Whether the display of a PAUSED live source still has frames to catch up on (v20+): a frame
 * step that has been posted but not yet answered, granted by the emulator but not yet
 * published, published but not yet fetched, or fetched but not yet captured. Returns 1 when a
 * capture would show something new, 0 when the display is at the end of the stream, and -1 when
 * the server cannot say (pre-v20, no snapshot yet, not a live source) -- the caller then falls
 * back to capturing for a fixed number of frames. Replaces counting UI frames after a step,
 * which gave up on a step the emulator was still working on. */
int se_live_capture_pending(const se_data_source* ds);

/* Whether capturing now would show exactly what this thread last captured: 1 when the newest
 * published snapshot has the same content (every byte, the frame, the stop, the call stacks) as
 * the one the calling thread's display was taken from, 0 when it differs, when the thread has not
 * captured yet, or for a source that is not live. A halted emulator republishes the same state
 * every poll, so without this a client re-copies several MB per UI frame to display nothing new.
 * Only a 1 is a promise; treat 0 as "capture". */
int se_live_capture_unchanged(const se_data_source* ds);

/* Push the whole execution/memory breakpoint set to the emulator (v5+). 'descs'
 * points at 'count' 12-byte descriptors (address u32 LE + size u32 LE + flags u32
 * LE; see SeLiveProtocol.h SE_LIVE_BP_*). The poll thread ships them on its next
 * cycle; the server replaces its set and installs them. No-op if 'ds' isn't a live
 * source. Call whenever the local breakpoint set changes. */
void se_live_set_breakpoints(const se_data_source* ds, const uint8_t* descs,
                             uint32_t count);

/* Single-step the halted SH-2 'count' instructions then halt again (v12+). The server
 * steps whichever CPU the last stop latched; on completion the control block reports
 * SE_LIVE_STOP_STEP with the new PC. Used to build Step Into (count = 1). No-op if 'ds'
 * isn't a live source. */
void se_live_step_insn(const se_data_source* ds, uint32_t count);

/* Inject controller state into the running emulator (v7+): 'port' (0 = controller 1)
 * and 'buttons' (an SE_PAD_* bitmask). The poll thread drives the emulated pad
 * directly, bypassing the emulator's host-input mapping. Send it whenever the held
 * buttons change (0 releases all). No-op if 'ds' isn't a live source. */
void se_live_send_input(const se_data_source* ds, uint32_t port, uint32_t buttons);

/* Push the tracepoint set to the emulator (v8+). 'descs' points at 'count' 16-byte
 * descriptors {id,cpu,address,flags} (u32 LE; SE_LIVE_TRACE_DESC_LEN each). The poll
 * thread ships them (TRC) on its next cycle. Call whenever the local set changes.
 * No-op if 'ds' isn't a live source. */
void se_live_set_tracepoints(const se_data_source* ds, const uint8_t* descs, uint32_t count);

/* The emulator's own numbered save slots (v17+) -- the ones its save-state hotkeys use.
 * se_live_emu_slots fills 'present' (and 'mtime', unix seconds, if non-NULL) for up to 'max'
 * slots and returns how many it reported; 0 means the emulator does not offer them (an older
 * server, or a build without the hook), so the caller should not show them at all.
 * se_live_emu_load_slot asks the emulator to load one through its own code. Nothing comes
 * back about where it lands: the client cannot know the resulting frame, so it must treat
 * its recorded history as gone -- unlike a rewind, which carries the frame it restores.
 * Returns 0 when the request was queued and nonzero when it was refused -- no emulator
 * attached, aimed at a previous session (the caller's last capture is of an emulator that has
 * since been replaced), another load still waiting to be sent, or not a live source. A caller
 * that waits for the load's outcome must only do so on 0. */
uint32_t se_live_emu_slots(const se_data_source* ds, uint8_t* present,
                           uint64_t* mtime, uint32_t max);
int se_live_emu_load_slot(const se_data_source* ds, uint32_t slot);
/* Have the emulator save one of its own slots (v25+, SE_LIVE_CAP_EMU_SAVE), the one its save
 * hotkey for that slot writes. It is written at the emulator's next frame boundary and the game
 * carries on; the slot inventory above shows it once written (present, newer mtime). Saves to
 * different slots before that boundary are each written. Returns 0 when queued;
 * SE_LIVE_EMUSAVE_HALTED while halted at a breakpoint (a halt reaches no frame boundary);
 * SE_LIVE_EMUSAVE_LOADING while a state load has not yet been applied (it would be overwritten
 * first); -1 for the rest (same reasons as a load, or a server older than v25). */
#define SE_LIVE_EMUSAVE_HALTED  1
#define SE_LIVE_EMUSAVE_LOADING 2
int se_live_emu_save_slot(const se_data_source* ds, uint32_t slot);

/* Turn rewind capture on or off in the emulator (v18+). The emulator saves a FULL state every
 * frame to feed the rewind timeline, which is the most expensive thing the live tap asks of its
 * emulate thread -- so when the user has the feature switched off, the right thing is for the
 * emulator to stop doing it, not for the client to drop the results. Pass the user's setting on
 * connect and on every change; the poll thread ships it (REW) on its next cycle. Harmlessly
 * ignored against a pre-v18 server, which always captures. No-op if 'ds' isn't a live source. */
void se_live_set_rewind_enabled(const se_data_source* ds, int enabled);

/* ---- Profiler (v26+, record v27) ----
 *
 * The emulator counts, for every emulated frame, where the Saturn's time went (SH-2 sleep and
 * bus-stall cycles, VDP1 drawing, the SCU DSP, the 68000), what crossed its buses (SH-2 accesses
 * per device, SCU DMA bytes per level and route) -- Integration/Common/SePerfCounters.h lists the
 * counters and is the index into 'counters' below. These cost the emulator next to nothing and
 * arrive whenever the server has SE_LIVE_CAP_PROFILER (se_live_poke_info reports the caps).
 *
 * One record per completed emulated frame; a frame is never reported twice. A record's frame
 * is identified by (timeline_id, frame_no) when SE_PERF_VALID_IDENTITY is set -- the producer
 * stamps it, so it is right whatever snapshots the reply happened to carry. 'frame' (the snapshot
 * frame number of the reply that delivered the record) is kept only for old callers and is NOT
 * the record's frame. 'counter_count' is how many leading entries of 'counters' the server filled;
 * the rest are zero.
 *
 * Lost records. sample_seq is the 64-bit publication order within one emulator run; records
 * arrive in strictly increasing order (a 32-bit v26 sequence is extended wrap-aware, so a wrap is
 * not a restart). When records were lost between the emulator and this queue -- the server's
 * 16-deep ring overwrote them before this connection was sent them, or this queue's 600-record
 * bound evicted them undrained -- the next record that is delivered carries the exact missing
 * range in gap_first..gap_last (inclusive; both 0 = nothing missing), so gap_last + 1 ==
 * sample_seq. The range is kept even across replies that carry no record, and eviction
 * extends it. newest_seq is the server's newest published sample_seq when the record was sent:
 * a consumer has seen everything up to that point once it holds a record whose sample_seq equals it.
 *
 * A v27 client also reads a v26 server. The struct says which fields are real:
 *   wire_version  26 or 27, the protocol form the record arrived in.
 *   valid         bitmask of what this record can be trusted for. Every field marked below with
 *                 a SE_PERF_VALID_* bit (SePerfCounters.h) is "not available" -- present as zero,
 *                 but not a measurement -- unless that bit is set. A v26 record sets no
 *                 SE_PERF_VALID_* bit; wire_version < 27 says counters[6] is the elapsed VDP1
 *                 drawing figure (retired in v27, where counters[6] is always 0). Counter
 *                 indices >= counter_count are not available
 *                 whatever 'valid' says. A counter index added in v27 is "not available" unless its
 *                 own bit is set: SSH2_INT says counter 5 is the integrated figure (54 is reserved), 55+56 VDP1_WORK, 57 M68K_IDLE, 58..61 BUS_X.
 *   Always valid: seq/sample_seq, flags, counters 0..53 (except 6 as above), the function list. */
#define SE_LIVE_PERF_COUNTERS 64u   /* room for SePerfCounters.h's SE_PERF_COUNT, with headroom */
#define SE_LIVE_PERF_FUNCTIONS 64u  /* == SE_LIVE_PERF_FN_MAX */
typedef struct se_live_perf_frame
{
    uint32_t seq;               /* low 32 bits of sample_seq (the whole v26 sequence) */
    uint32_t flags;             /* SE_LIVE_PROF_* in force for the frame (v27: == mode) */
    uint32_t frame;             /* snapshot frame of the delivering reply; superseded by frame_no (F3) */
    uint32_t counter_count;
    uint64_t counters[SE_LIVE_PERF_COUNTERS];
    uint32_t fn_count;          /* hottest functions, hottest first (see SE_PERF_FN_* for the key) */
    uint32_t fn_other_cycles;   /* attributed cycles beyond those fn_count entries */
    uint32_t fn_key[SE_LIVE_PERF_FUNCTIONS];
    uint32_t fn_cycles[SE_LIVE_PERF_FUNCTIONS];
    /* ---- v27 ---- */
    uint32_t wire_version;      /* 26 or 27 */
    uint32_t valid;             /* SE_PERF_VALID_*, see above */
    uint64_t sample_seq;        /* 64-bit; == seq for a v26 record. Always valid */
    uint32_t timeline_id;       /* SE_PERF_VALID_IDENTITY */
    uint32_t pad0;
    uint64_t frame_no;          /* SE_PERF_VALID_IDENTITY: the emulated frame within the timeline */
    uint32_t mode;              /* SE_PERF_VALID_MODE: attribution mode latched for the frame */
    uint32_t cache_mode;        /* SE_PERF_VALID_CACHE: SE_PERF_CACHE_* */
    uint32_t sat_flags;         /* SE_PERF_VALID_OTHER: SE_PERF_SAT_* */
    uint32_t pad1;
    uint64_t other_not_admitted[2];   /* SE_PERF_VALID_OTHER: master, slave */
    uint64_t other_evicted[2];        /* SE_PERF_VALID_OTHER: master, slave */
    uint64_t newest_seq;        /* the server's newest published sample_seq when this was sent (0 unknown / v26) */
    uint64_t gap_first;         /* v27: sample_seq range the server dropped for this connection just */
    uint64_t gap_last;          /*      before this record; both 0 = none (always 0 from a v26 server) */
    uint64_t evict_first;       /* sample_seq range THIS CLIENT's bounded queue evicted, undrained, just */
    uint64_t evict_last;        /*      before this record; both 0 = none. Distinct from gap_*: the server */
                                /*      did deliver these, the application did not drain them in time */
    uint32_t gap_only;          /* 1 = not a frame: a reply carried a lost range (gap_*) or a newer */
    uint32_t pad2;              /*     newest_seq and no record to attach it to. Only gap_*, evict_*, */
                                /*     newest_seq and wire_version are meaningful; sample_seq is 0 */
    /* Exact COUNTS of records lost just before this one, by cause. gap_* / evict_* above are only the
     * plot-break span (several losses merge into their enclosing interval, which may contain
     * delivered records); the number of missing frames is never derived from a span. */
    uint64_t gap_count;         /* records the server's ring dropped for this connection */
    uint64_t evict_count;       /* records this client's bounded queue evicted undrained */
} se_live_perf_frame;

/* Move up to 'max' queued records into 'out', oldest first; returns how many. The queue is
 * bounded (ten seconds of frames), dropping the oldest, and is emptied on a reconnect. */
uint32_t se_live_drain_perf(const se_data_source* ds, se_live_perf_frame* out, uint32_t max);

/* Where the perf stream stands, for a consumer that must know it has everything the emulator has
 * published (a test draining in lockstep, a panel that wants to say "up to date"). All values are
 * as of the last reply the poll thread has fully ingested.
 *   newest_seq      the server's newest published sample_seq (0 = none / pre-v27 server)
 *   queued_seq      the newest sample_seq placed in the queue (0 = none on this connection)
 *   replies         replies ingested on this connection; counts replies that carried nothing,
 *                   so "two more replies after I acted" is a deterministic wait
 *   server_lost     records the server's ring dropped for this connection, in total
 *   driver_evicted  records this queue evicted undrained, in total
 * Returns 0 when 'ds' is not a live source. */
typedef struct se_live_perf_status
{
    uint64_t newest_seq;
    uint64_t queued_seq;
    uint64_t replies;
    uint64_t server_lost;
    uint64_t driver_evicted;
} se_live_perf_status;
int se_live_perf_status_get(const se_data_source* ds, se_live_perf_status* out);

/* ---- Hardware event log (needs SE_LIVE_CAP_HW_EVENTS; record layout in SeHwEvents.h) ---- */

/* One hardware event drained from the server, with its position in the server's sequence.
 *   lost_before  records lost immediately before this one: the server's ring loss plus this
 *                queue's evictions, so a panel can place the "N lost" row at the gap. */
typedef struct se_live_hw_event
{
    uint64_t seq;
    uint64_t lost_before;
    uint32_t frame, ts, pc;
    uint8_t  kind, source, cpu, flags;   /* SE_HWEV_K_*, bit index of SE_HWEV_EN_*, cpu, SE_HWEV_F_* */
    uint32_t arg[4];
} se_live_hw_event;

/* Ask for the SE_HWEV_EN_* sources in 'mask'; 0 = none. Call every frame with the wanted value: it
 * is sent only on change and restated on reconnect. Never sent to a server without
 * SE_LIVE_CAP_HW_EVENTS, and a connection whose wanted mask never became non-zero never opts in. */
void se_live_set_hw_events(const se_data_source* ds, uint32_t mask);

/* Move up to 'max' queued events into 'out', oldest first; returns the count. */
uint32_t se_live_drain_hw_events(const se_data_source* ds, se_live_hw_event* out, uint32_t max);

/* Where the stream stands. applied_mask is what the emulate thread runs with (compare with the
 * requested mask to show "pending"); supported_mask is what the build can produce. Returns 1 when
 * the status is real, 0 when 'ds' is not a live source or the server has no hardware events
 * (the struct is then zeroed). */
typedef struct se_live_hw_status
{
    uint64_t newest_seq, server_lost, driver_evicted;
    uint32_t applied_mask, supported_mask;
} se_live_hw_status;
int se_live_hw_status_get(const se_data_source* ds, se_live_hw_status* out);

/* Set the profiler options: SE_LIVE_PROF_FUNCTIONS (1) asks the emulator to attribute SH-2 time
 * to functions, which makes it run its per-instruction loop -- several times slower -- for as
 * long as the flag is set, so pass 0 when the user is not looking. Needs SE_LIVE_CAP_PROF_FUNCTIONS;
 * ignored by a server without it, and not sent to one older than v26. Restated on reconnect. */
void se_live_set_profiler(const se_data_source* ds, uint32_t flags);

/* A fired tracepoint event drained from the server (v8+): the tracepoint id, the CPU
 * (0 master / 1 slave), the frame it fired on, and the captured SH-2 register file
 * (23 u32 in se_sh2_regs order: r[0..15], pc, pr, sr, gbr, vbr, mach, macl). */
typedef struct se_live_event
{
    uint32_t id;
    uint32_t cpu;
    uint32_t frame;
    uint32_t regs[23];
} se_live_event;

/* Drain up to 'max' received tracepoint events into 'out'; returns the number written
 * (0 if none or not a live source). Call each frame to feed the Log. */
uint32_t se_live_poll_events(const se_data_source* ds, se_live_event* out, uint32_t max);

/* One recorded shadow-stack frame from the server (v9+): the calling instruction, the
 * frame's function entry, its return address, R15 at the call, a cycle stamp, and the
 * emulated frame it was recorded on. Every such frame is genuinely observed, so the
 * client presents them as ● Confirmed. */
typedef struct se_live_call_frame
{
    uint32_t call_site;
    uint32_t func;
    uint32_t ret;
    uint32_t sp;
    uint64_t cycle;
    uint32_t frame_no;
} se_live_call_frame;

/* Copy up to 'max' frames of the last-received shadow call stack for 'cpu' (0 master /
 * 1 slave) into 'out', innermost (current) frame first. Returns the number written (0 if
 * none, not a live source, or the server predates v9). Reads the latest snapshot's
 * stack; call after a stop to populate the Call Stack panel. */
uint32_t se_live_poll_callstack(const se_data_source* ds, int cpu,
                                se_live_call_frame* out, uint32_t max);

/* Copy the emulator's live host keyboard bindings for 'port' (0/1) into 'out' (v10+):
 * up to 'max' USB-HID scancodes, one per Saturn pad button in ascending SE_PAD_* order
 * (UP,DOWN,LEFT,RIGHT,A,B,C,X,Y,Z,L,R,START), -1 where no keyboard key is bound. Returns
 * the number written (0 if not a live source or the server predates v10). Lets the
 * controller panel mirror the user's keys with no config-file upload. */
uint32_t se_live_poll_keymap(const se_data_source* ds, uint32_t port,
                             int32_t* out, uint32_t max);

/* Drain diagnostic log lines the emulator sent (v11+) into 'out', a caller-provided
 * buffer of 'maxLines' rows each 'lineLen' bytes (each row NUL-terminated). Returns the
 * number of lines written (0 if not a live source or the server predates v11). Lets the
 * emulator surface diagnostics — e.g. the controller input it receives — in the client's
 * Log window with no separate console. */
uint32_t se_live_poll_log(const se_data_source* ds, char* out, uint32_t lineLen,
                          uint32_t maxLines);

/* Drain the savestate blocks the emulator sent (v16+) — the per-frame delta/keyframe stream
 * that powers rewind "Play from here". 'cb' is called once per block, oldest first, with the
 * block kind (SE_LIVE_STATE_KIND_*), its frame number, the base keyframe frame it deltas
 * against (== frame for a keyframe), the number of state loads the emulator had resolved when
 * it captured the state ('epoch', from v22; 0 before -- see se_live_server_version), and its
 * opaque RLE payload. A client that has submitted a load discards blocks whose epoch is below
 * the count that load will make: they are of the timeline it abandoned. Returns the number drained
 * (0 if not a live source or the server predates v16). Call each frame to feed the client's
 * FrameRecorder ring. */
typedef void (*se_live_state_block_cb)(void* user, uint8_t kind, uint32_t frame,
                                       uint32_t base, uint32_t full_len, uint32_t epoch,
                                       const uint8_t* payload, uint32_t len);
uint32_t se_live_drain_state_blocks(const se_data_source* ds,
                                    se_live_state_block_cb cb, void* user);

/* Read the last stop event reported by the server's control block (v5+). Fills
 * '*reason' (SE_LIVE_STOP_*), '*cpu' (0 master / 1 slave), and '*pc' when non-NULL.
 * Returns 1 if the emulator is halted on a breakpoint, 0 otherwise (or not live). */
int se_live_get_stop(const se_data_source* ds, uint32_t* reason, uint32_t* cpu,
                     uint32_t* pc);

/* The sequence number (v21+) of the stop se_live_get_stop reports, from the same displayed frame.
 * Every halt the emulator publishes takes the next number and a resume does not reset it, so two
 * reports with the same number are the same halt and different numbers are different halts --
 * even at the same PC, which a step over a branch to itself produces. Fills '*seq' and returns 1
 * when the server supplies one; 0 for a pre-v21 server (the caller must fall back to comparing
 * PCs) or a source that is not live. The number is meaningful only while the connection
 * generation is unchanged. */
int se_live_get_stop_seq(const se_data_source* ds, uint32_t* seq);

/* Testing only: replace the host-name resolver used for "tcp:host:port" endpoints (NULL
 * restores getaddrinfo). Lets a test make a lookup stall without needing a stalling DNS server.
 * POSIX only; a no-op elsewhere. */
struct addrinfo;
void se_live_test_set_resolver(int (*fn)(const char* host, const char* port,
                                         const struct addrinfo* hints, struct addrinfo** res));

#ifdef __cplusplus
}
#endif

#endif /* SATURNEXPLORER_LIVE_DRIVER_H */
