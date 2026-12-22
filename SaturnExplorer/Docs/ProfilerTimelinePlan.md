# Saturn Explorer timeline profiler implementation plan

Prepared 2026-12-05, revised the same day after a source review and a second review of the revision. Implementation proposal following source inspection. Suggested defaults and APIs below are design decisions for review.

## 1. Baseline and intended result

Repository inspected at `d22f0f0a17607f706cc58fe68c145106302ce82b` on master. Pinned Mednafen source inspected at `783518d9f596fe2d363bd5c3904f9a02ec39c897`, version 1.32.1. Read the project instructions, profiler and hardware-event documentation, and the implementation paths listed below. This investigation used source inspection. Whole-machine timing and capture overhead still require measurement.

Add a Timeline tab to the existing Profiler. It records a bounded number of upcoming emulated display frames, then provides a zoomable view of concurrent CPU and device activity. The horizontal axis uses guest time. VBlank, framebuffer changes and display-frame boundaries remain visible while zooming into CPU work.

Two explicit capture modes use the same patched Mednafen executable.

| Mode | Recorded detail | Expected cost to measure |
|---|---|---|
| Hardware | SH-2 execution/sleep/stall/off intervals, interrupts, VDP1 draw lifecycle, SCU DMA, DSP state, display markers | Conditional hooks and interval coalescing, without requesting continuous CPU callbacks |
| Hardware + functions | Hardware tracks plus nested observed SH-2 calls and returns | Continuous instruction observation through the existing debug callback, with bounded event output |

Default to 60 upcoming display frames, with presets 1, 2, 10 and 60 and a maximum of 300. Limit the first version to one capture owner per emulator, a 64 MiB record budget and a separate small control/metadata reserve. Complete recording before downloading it. These choices make CPU slowdown, connection ownership and memory use easier to measure and verify. The frame default and byte budget are provisional until step 0 measures real event rates (section 6).

A display frame here means one emulator frame, one `Emulate()` call. It ends when VDP2 requests main-loop exit one line before top blanking (`vdp2.cpp`, `SS_RequestMLExit`), which is neither VBlank edge, and its length `end_ts` includes the final instruction's overshoot. Frame boundaries are therefore an emulator bookkeeping line. VBlank IN/OUT are separate markers inside the frame.

## 2. What the existing implementation supplies

| Current implementation | Reuse | Required addition |
|---|---|---|
| `Integration/Mednafen/apply.py`, `se_mednafen_glue.c` | Reversible anchored patching, frame-close and restore hooks, CPU reset/power hooks, delayed-flow tracker | Capture guards, timestamped transitions, bounded recording builder |
| `Integration/Common/se_export.c` | `SeExportPrepare`/`SeExportStart`, cross-platform connection lifetime, emulate-thread request application, reserved frame identity | Single-owner capture session and immutable chunk reader |
| `Integration/Common/SeHwEvents.h` | Kind definitions and device hook locations | A dedicated timeline schema with frame identity and source timestamps |
| `Drivers/Live/src/LiveDriver.cpp` and `.h` | Capability-gated verbs, parsing bounds, connection generation, control mutex and poll thread | Capture commands, download state and bounded immutable result |
| `FrontEnd/src/Debug/ProfilerModel.*` | Current frame summaries, identity matching and loss presentation | A separate trace model for spans, markers, intervals and selection |
| `FrontEnd/src/ProfilerPanel.*`, `App::UpdateProfiler`/`DrawProfiler` | Existing Profiler window, host callbacks, naming/navigation and scrub identity | Timeline view, capture status, pan/zoom and details |
| `FrameRecorder::FrameTimeline`, `FrameKey` | Match a captured frame to available rewind history | Identity-based navigation and an explicit unavailable state |
| `Integration/Mednafen/component`, `check_component.py`, `Integration/Validation/V1`, V3 harness | Tests using real patched CPU/device code, deterministic guest, overhead procedure | Timeline oracles, malformed-stream tests, capture lifecycle tests and benchmarks |

The existing Hardware Events log cannot directly become the timeline. `SeMdfnHwEvEmit` stamps every source with the master CPU timestamp. `SeExportQueueHwEvent` uses the committed frame counter, while the profiler uses the reserved frame identity. The log also applies a 64-record per-source/per-CPU/frame cap, uses an overwrite ring, and preserves neither timeline identity nor state across loads. These semantics are suitable for the present diagnostic log. Build a dedicated capture sink at the actual source hook locations, before the log's cap and serialization. Reuse semantic kind definitions where they match.

The current Functions tab retains aggregated self-time for a bounded set of keys. Those totals cannot reconstruct nested execution order. `SeMdfnFlowAdvance` and `SeMdfnApplyFlow` provide observed transfer completion, including delay slots, which the new function capture can consume. Existing ownership invalidation remains necessary.

## 3. Timing contract and first implementation spike

Step 0 is complete and its results are applied below and in section 5. The measurements behind them are in [ProfilerTimelineStep0.md](ProfilerTimelineStep0.md).

Resolve this contract before implementing the UI. Incorrect timing would make aligned tracks misleading.

Each capture records the emulator run identity, capture id, source timeline id, requested mode, actual mode, cache mode, timestamp schema and clock metadata. Each display frame records its reserved `(timelineId, frameNo)`, cumulative start tick, pre-rebase `end_ts`, clock divisor and actual master-clock frequency. Obtain frame identity on the emulate thread with `SeExportFrameIdentity`. Frame-close data must be collected before `RebaseTS` and `AdjustTS`, at the existing `FRAME_CLOSE_HOOK` after `SMPC_EndFrame`.

Use cumulative SH-2 cycles as the canonical storage axis. Maintain a 64-bit frame base by adding the actual completed frame lengths. A source timestamp is its signed frame-relative SH-2 timestamp plus this base. Preserve the signed value while converting, since CPUs may retain a negative carry after rebase. Add checked arithmetic and explicit handling for pre-capture time. Base addition is valid for every clock the timeline records at a transition. `ForceEventUpdates(end_ts)` brings every running device up to the frame end before the rebase, so the clamps in `SCU_AdjustTS` (`DSP.LastTS` at 0) and `SH7095::AdjustTS` (`DMA_Timestamp` and related at -1,000,000) only move the stale clock of an idle producer, which has no open interval. The rule is that a producer records its clock at the transition and never recomputes an old transition's time from a clock read later. `CDB_ResetTS` and `SMPC_ResetTS` set their clocks to 0, so those are not usable as a source across a frame close. Clock changes are piecewise, so conversion into milliseconds uses each frame's real clock frequency and divisor. The Display Rate dropdown is insufficient for converting cycles to time.

Read timestamps from each producer's own context.

| Producer | Timestamp source and precision |
|---|---|
| Master/slave instruction and idle steps | That CPU's `timestamp`, including its own rebase carry |
| Slave power | Actual `SetActive` edge and the CPU timestamp already used by lifecycle accounting |
| CPU exceptions | Actual exception-entry hook with CPU timestamp and vector metadata |
| VDP1 start by PTMR write | `VDP1::lastts` at the site, equal to the bus time of the write. Exact |
| VDP1 swap-driven start and frame-buffer swap | The `event_timestamp` argument of `SetHBVB`. `lastts` is stale at that site and must not be used. Exact |
| VDP1 draw end | `VDP1::lastts` at the site, the timestamp of the `Update` that ended the draw. Exact as emulated completion |
| SCU DMA start by enable write | `SCU_DMA_TimeCounter` at the site, equal to the bus time. Exact |
| SCU DMA start by interrupt factor | `SH7095_mem_timestamp` at the site. Scheduler-observed, within one DMA granule (127 cycles) plus one instruction |
| SCU DMA end | The level's `FinishTime` at the site. Exact |
| SCU DSP control-register start, stop, pause, resume | `DSP.LastTS` after the write's own update, equal to the bus time. Exact |
| SCU DSP END/ENDI | `DSP.LastTS` when `SCU_UpdateDSP` finds it stopped. Exact as emulated stop |
| 68000, if added later | Sound-domain timestamp converted through the actual clock-ratio accumulator |

Different CPU clocks can lead or lag the current scheduler event. Preserve event order per source and allow cross-source timestamp ordering to differ from hook-call order. Give records a producer ordinal for equal timestamps. Avoid globally clamping timestamps to the most recent event from another track. A CPU step that crosses a frame boundary must carry its tail into the following frame. Draw spans may cross any number of display frames.

Classify timestamps as exact modeled transition, scheduler-observed, or inferred/clipped boundary. VDP1 command work is charged ahead in resumable budget chunks, and `StartDrawing` seeds a 263-cycle budget, so two times could be called the end of a draw: emulated completion, when the machine sets the end bit and raises the draw-end interrupt, and the work-model end, the start plus every cycle debited. They are related exactly by budget conservation (`t0 + W = T_end + (263 - c_end) - L - H - S`, terms on the step 0 page). The work-model end is later than emulated completion by exactly `263 - c_end - L - H - S`, a signed value with no fixed bound: it is under one 263-cycle quantum only when nothing was lost at the cap, held or slowed, and goes arbitrarily negative when updates arrive late (`L`), a DMA holds VDP1 (`H`) or the CPU slows the draw (`S`). That lost time is real elapsed time the guest sees and command work does not count. The relation does not apply in instant-draw mode. The timeline draws a VDP1 span from its start clock to emulated completion and labels it exact (emulated). That is the time the guest observes and the one that decides whether a draw finished before a swap. The work-model end is not drawn. The SCU DSP follows the same rule with its 64-cycle quantum. Keep command-work counts as separate span details.

Spike deliverables are a short timing table from real patched component tests and a capture containing master/slave events, a delayed VDP1 completion, a multi-frame draw and a mode/clock boundary. Record any measured source resolution in the capture metadata. A track without a trustworthy timestamp remains explicitly unavailable until its source adapter is validated.

## 4. Capture state machine and ownership

Proposed states are Idle, Armed, Recording, Finalizing, Ready, Downloading, Complete, Cancelled and Failed. Finalizing seals metadata and any open intervals. Terminal results state the cause and the number of complete and partial frames recorded.

1. The UI requests a mode, frame limit and byte limit. The driver submits a bounded request with a monotonic request id.
2. The exporter reserves one owner in `SeServeClient`. The exporter has two locks: `SE_LOCK` guards the per-connection profiler/hardware-event slots and rings, `SE_SLOCK` the state pipeline and mailboxes. Guard the owner slot with `SE_LOCK`, beside `sProfSlotUsed`, and never take it on a recording path. Other clients receive Busy and can continue ordinary debugging. A retry with the same request id returns the existing result. A competing request cannot replace it.
3. The emulate thread arms at a safe boundary. Begin after pending loads and after Mednafen has established the actual frame clock, before `rltab[...][DBG_NeedCPUHooks()]` selects the run loop. Add an anchored begin hook just before run-loop selection. The top-of-frame gate cannot serve: it is optional (`apply.py --with-pause`) and it runs before `SMPC_StartFrame`, which sets `cur_clock_div` and performs a pending whole-machine reset. Seed all tracks from real device state.
4. Record the next N completed display frames. Only their guest time contributes duration. A breakpoint or host pause adds zero emulated time. A request arriving at a mid-frame halt remains visibly pending until the next boundary.
5. At the final boundary, close spans with a capture-end flag, seal the result and remove timeline's callback demand. Retain callback demands from the existing Functions profiler, tracepoints, stepping and breakpoints.
6. Download immutable chunks and acknowledge release. Completed data stays available until explicit release, replacement by the owner, or disconnect. UI capture results already downloaded remain inspectable after disconnect.

Explicit lifecycle rules

- Stop records up to the next safe boundary. Cancel discards the active session. While halted, show the pending state and allow cancellation metadata to be processed by the emulate thread's halt gate. Hook teardown must follow the existing handler-exit protection. Do not make the host wait indefinitely for a frame to finish merely to acknowledge cancellation.
- A successful rewind/native slot/state load terminates the active capture as interrupted, closes observed spans with truncation flags, and starts no replacement recording automatically. Failed loads preserve the current timeline. Route SE and native loads through the existing single notification owner to prevent duplicate invalidation.
- CPU reset or power-off closes that CPU's open states and functions. It does not imply a whole-machine timeline change. A whole-machine reset is `SS_Reset`, run from `SMPC_StartFrame` when `ResetPending` is set, so it always lands at a frame start, before the begin hook. Decision for the first version: it terminates the capture as interrupted with reason MachineReset, the same path as a state load, keeping the frames completed before it. An in-capture discontinuity record is a later extension.
- Disconnect cancels that connection's capture and removes its callback demand. Release ownership in `SeServeClient` next to `SeProfRelease`, which runs for every connection. `SeOnClientDisconnect` runs only when the last client leaves and would leave the capture owned while a passive peer stays attached. Releasing the slot does not make the recorder storage reusable: the emulate thread may still be writing, and has not yet consumed the cancellation. Every capture has a generation number. A Begin that arrives before the emulate thread has acknowledged the previous generation's cancellation receives Busy with a retry indication, and the storage is handed to a new generation only after that acknowledgement, at a safe boundary. A cancellation names its generation and is ignored for any other, so a late cancellation from the old owner cannot touch the new capture. Apply teardown safely from the emulate thread. Reconnect negotiates capabilities and starts Idle, with no automatic expensive capture restart.
- Native debugger callback takeover invalidates function coverage for the affected interval. Hardware recording may continue. Emit a visible function observation gap and reseed ownership when SE's callback returns.
- At capacity, stop early and keep a bounded partial result with reason BufferFull. Do not overwrite oldest records or silently continue pairing unmatched events. Reserve enough control space to report the final valid position and every open span's truncation.

## 5. Producer hooks and track semantics

All mutations to recording buffers occur on the emulate thread. Disabled hooks perform a local enabled test. Recording paths use preallocated storage and numeric ids, with no per-event strings, allocation, socket send or exporter-wide lock. Seal data at safe boundaries and expose it to readers under a short publication lock.

The existing hardware-event hooks cannot be shared as they stand. Each tests `SeSsHwEvMask`, calls `SeMednafenHwEvent` without a timestamp argument, and that function applies the Log's per-frame cap. Timeline sites are new insert-only fences under their own keys, testing a separate `SeSsTimelineMask` and passing the producer's own timestamp. They may sit at the same anchors as the Log's hooks. Add the new keys to the hook, migration and component checks.

Code that runs per idle step or per device update must be visible in the translation unit that contains the hook, as injected code or a `static inline` function in a header that `ss.cpp` includes. A function defined in `se_timeline_capture.c` is a cross-file call on every step unless the build uses LTO, which it does not assume. Only the cold append and seal paths live in the capture source file.

### SH-2 state tracks

Add instrumentation beside the existing SLEEP `timestamp += 3`, standby `+= 7`, and burst/external-halt `+= 7` sites in `sh7095_ops.inc`. Pass the actual pre/post timestamps and a reason. Coalesce adjacent intervals of the same state. Every supported copy of `sh7095_ops.inc`, including `sh7095s_rsu.inc`, must compile and behave consistently.

The complement of known sleep/stall/off intervals is labeled execution including waits. Keep polling loops in that category unless the user supplies a named wait scope. Avoid implying that every bus wait is separately modeled. Preserve exact pseudo-step intervals rather than stretching them across transition work between idle steps. At each frame close, clip the portion within that display frame and retain any advanced tail. Validate integrated durations against the corresponding raw counters with documented edge clipping.

Sleeping CPUs can execute the pseudo-step hundreds of thousands of times across a short recording. Use an inline coalescer with per-CPU pending state, placed as described above, and append only when the interval changes or closes. Its repeated local timestamp updates still have a cost, which the hardware-mode benchmark must measure. Do not claim negligible overhead merely because the final event count is small.

### Interrupts and exceptions

Reuse exception hook locations in `apply.py::HWEV_EXC`. Capture CPU, saved PC, vector, handler PC and source timestamp before loss of ownership can erase context. Mark entry immediately. A handler span needs a matching exception return, and the return is not complete at the RTE instruction. `BEGIN_OP(RTE)` in `sh7095_ops.inc` pops PC and SR and calls `DelayBranch`, which only redirects the pipeline. The delay-slot instruction executes in a later dispatch, so a hook anywhere inside the RTE op fires before the slot has run. Detailed mode already waits for the slot through `SeMdfnFlowAdvance`. Hardware mode has no per-instruction presentation to wait on.

Hardware mode therefore records entry markers plus an RTE-observed marker from an anchored hook placed in the RTE op after both stack reads have succeeded. The hook carries the CPU timestamp, the popped PC and the pre-pop SP. A handler interval drawn from these is labeled as ending at RTE, before its delay slot, with inferred precision. It is never reported as an exact handler end. Step 0 measured the gap at the slot's own cost (1 cycle for a register-only slot against 17 for the RTE), which does not justify a completion test on the instruction path, so no completion hook is built. Exact handler ends are a Hardware + functions result, where the flow tracker already waits for the slot.

Pair an RTE with an entry by evidence, the popped PC and SP against the entry's saved PC and SP, and never by simply popping the newest entry. `DelayBranch` re-decodes the slot so an interrupt is not accepted there, but an illegal-slot or address-error exception can still be raised by the slot. That exception is a new entry while the return is pending and must not close or pop the returning handler incorrectly. CPU reset, capture cancel and capture end close an open handler span with a truncation flag. Nested interrupts require their own stack and saved return/SP evidence. An unmatched `rte` produces a marker and unknown coverage. SCU interrupt delivery and SH-2 acceptance are separate events and must remain separately labeled.

### VDP1 and display

Reuse the `HWEV_VDP1` sites for draw start, natural END, swap abort and framebuffer swap. None of the existing sites reports a draw ended by an ENDR write, by an invalid command, or by a restart, so each needs a new timeline fence; these are required, since a start with no end would otherwise stay open. Reset and state load need the same. On restart, end the prior draw as restarted before starting the next (the start site already knows the previous draw was active). Track draw id and framebuffer bank. Seed an already-active draw as started before capture, with an open-left marker.

Use draw activity spans and explicit completion reasons. Include command fetch count and command-work cycle deltas as details. These counts do not define elapsed span width. The draw work counter excludes CPU-access slowdown penalties and can exceed a display frame in instant-draw mode. Preserve that meaning.

VBlank IN/OUT and framebuffer swaps are markers. A Display track records the bank selected for display until the next swap, with draw provenance when observed. A bank switch does not guarantee new pixels or a completed draw. Do not infer a universal game-frame rate or declare a missed frame from a fixed utilization threshold. Let users see whether the relevant draw finished before the observed swap. A 30 FPS game's draw can visibly span two refresh intervals.

### DMA

Record SCU descriptor start/end at the validated transfer sites in `scu.inc`, maintaining identity by level plus descriptor generation. Indirect chains create separate descriptors. A forced stop through SCU register 0x60 deactivates a level with no end event today and needs a required new fence. A non-final indirect descriptor has no end event today, forced or not: close each descriptor at its own boundary with a required site in `UpdateDMAInner` before `NextIndirect`, and the final one once at the existing end site. A CPU access to the A-bus or B-bus during a transfer ends the current descriptor at once through `ForceDMAFinish`, where the level's `FinishTime` is wrong for it; a required site there sets a forced context carrying the bus time, which the close and any following start use. Add restart, reset and rejected-transfer outcomes. A descriptor interval means transfer lifetime and may include waiting. It cannot be labeled continuous bus ownership. Retain source, destination, bus route and requested byte count. Record actual transferred bytes only after independently validating a transfer-unit hook.

The current SH-2 DMAC log seeds a run shadow and may omit a start when capture begins mid-transfer. Timeline capture must emit initial state or an unknown-start interval. Its interval is on the DMAC's own clock, which is not bus time and can place a short transfer's end before the write that enabled it. Start at the bus time of the enabling write, exact. The run condition also falls when a control write clears DE or DME, on NMI and on an address error; none is a completion and each has its own end reason. A control-write end is at the write's bus time, exact; the others are at the DMAC clock of the recalc, scheduler-observed. A reset or power-off of one CPU closes both of its channels once, at the existing reset fence, and leaves the capture running. No end is earlier than its start, and a re-enable is a new span. Add a read-only accessor for initial channel state if required.

### SCU DSP

Seed from `DSP.IsRunning()` and observe changes at the DSP control register path in `scu.inc` (including its single-step branch), in `SCU_UpdateDSP`, at reset and at load. Observe END/ENDI as the running-to-stopped edge inside `SCU_UpdateDSP`, which already tests `IsRunning()` before and after its instruction loop. Do not hook `scu_dsp_misc.cpp`: `apply.py` neither patches nor reverts that file today, and the edge is fully visible from `scu.inc`. No existing hook reports a DSP start or stop, so both are new sites. A span runs from the start clock to the emulated stop and is labeled exact (emulated), with instruction-work cycles as a separate detail. A pause ends a span and a resume starts one, both at the bus time. A manual step never makes the DSP run and is a marker at its bus time. END with a program-RAM DMA pending does not stop the DSP and is not an edge. Per-instruction DSP nesting and exact execution micro-timing are later extensions.

### Nested SH-2 functions

Use `SeMdfnTrackFlow`/`SeMdfnFlowAdvance` and emit completed calls and returns when transfer completion is observed after a delay slot. Call and slot time remain in the caller. A callee's return and slot remain inside its span. A call back to the same function still creates a new span id so recursion works.

Maintain a trace-owned stack of span ids per CPU using observed flow notifications. The exporter shadow stack currently performs locked mutations and holds debugger-specific ownership state. Avoid inserting a new exporter lock on every instruction. Share flow decoding and ownership evidence, with an optional trace consumer called only for relevant changes.

Unknown roots display address ranges. Tail transfers split a span only when evidence supports the new owner. Unproven transfers mark ownership unknown. After exception entry, observation loss, reset, stack overflow or missing records, close uncertain spans and display a gap. A freshly observed call from unknown code can establish a named child, whose return resumes the unknown parent. Repeated PCs during a stall must never push duplicate calls. Track function self time as execution intervals intersected with the span, while inclusive elapsed duration includes observed waits and descendants. Show both with their units.

Extend `SeSyncCpuHook` with an independent timeline-function demand. Combine it with existing callback demands. Review `SeSsHookNeedsSync`, foreign callback handling and handler-exit deferral together. Timeline capture must not silently change the current profiler's requested attribution mode or the native debugger's callback ownership.

## 6. Protocol and memory layout

Recommended first version uses the existing v27 capability-gated opt-in extension pattern. Add `SE_LIVE_CAP_TIMELINE` and separate function-timeline support. Advertise only supported tracks. A client must read capabilities before sending new verbs. A connection without timeline opt-in receives the existing reply layout. If implementation changes unconditional reply framing, increase the protocol version instead.

Freeze exact encoding before hooks land. The frozen encoding, lifecycle table and record schema are in [ProfilerTimelineSchema.md](ProfilerTimelineSchema.md), which is authoritative where it and the summary below differ.

| Operation | Contract |
|---|---|
| Begin | Length/version checked request containing request id, mode, track mask, frame count and byte limit |
| Status/stop/cancel | Capture id and request id, applied only on the emulate thread, idempotent results |
| Read chunk | Capture id and explicit byte offset, available only for a sealed result, repeatable reads |
| Release | Owner releases result after validated download or discard |

Use a sticky optional reply section only after successful opt-in. Parse its presence from the sent request and capability state, as Hardware Events already does. State in the protocol exactly where it follows existing optional sections. Reject oversized payloads and unsupported versions before consuming an ambiguous body. Capture data must not ride the ordinary reply. Every reply today carries a full snapshot unconditionally (VDP1/VDP2 VRAM, both work RAMs, the framebuffer: about 3.3 MiB, `se_export.c` `SeServeClientRequests`), so a 64 MiB capture in 64 KiB chunks would cost about 1,024 replies and 3.4 GB of traffic. Read chunk gets its own reply: a short header (magic, capture id, offset, length, status) followed by the bytes, with no snapshot and no optional sections. Status, stop and cancel results may stay in a small sticky section of the ordinary reply. Because this is a new reply shape, send the verb only to a server that advertises the capability, and decide when freezing the encoding whether it also warrants a protocol version increase. Use chunks of up to 1 MiB, interleaved with ordinary polls so control replies stay responsive, and give step 3 a download-time target to measure.

Capture header contains schema version, source build ids, mode/support flags, clock metadata, terminal reason, completed frame count, record count, byte count and integrity checksum. Frame descriptors carry full identities and timing. Proposed event records have a fixed 48-byte base encoding with explicit kind, track, precision/flags, frame descriptor index, producer ordinal, 64-bit start and end ticks, span id, parent id, address and numeric payload. Events needing more arguments use length-delimited typed extensions. A record holds both start and end, so a span is written once, when it closes. Buffer order is therefore append order, which is not chronological: children precede their parents, `parent id` may name a span not yet written, and a coalesced interval is appended when it closes, after immediate markers that occurred during it. A producer is one emitting state machine with its own ordinal counter, defined in the schema per record kind: each CPU's state coalescer, each CPU's exception hooks, each CPU's function stack, VDP1, each SCU DMA level, the DSP and the display markers are separate producers. Within one producer, ordinals increase with append order and end ticks do not decrease, except in the DMA producers, which close on two clocks (schema section 6). No ordering holds across producers, including two producers that draw on the same track. The client builds its chronological indices after download from timestamp plus ordinal, and resolves parents then. The validator rejects a record only for a violation inside its own producer, never for append order relative to another. Spans still open at seal are written then, with truncation flags, from the reserved control space, whose size is fixed by the maximum function depth per CPU plus one open interval per device track. Freeze field offsets and include C/C++ size and serialization tests. Never serialize native structs directly.

A 64 MiB record budget holds approximately 1.39 million 48-byte base events before extensions, about 23,000 per frame over the default 60 frames. Step 0 measured the streams that can be counted today (step 0 page, "Event rates"): the busiest game frame found has about 600 hardware log records and 6,600 function calls, far below that. Those figures are estimates for a subset. CPU-state intervals, tail-call splits, ownership gaps, DSP state and slave-line markers are not counted yet, so 60 frames and 64 MiB stay provisional defaults for both modes, and the recorder steps verify them by summing encoded bytes per frame on the same scenes. The known exception is an interrupt storm such as the V1 guest's phase 9, 13,508 slave interrupts per frame at 112 bytes each, which reaches BufferFull after about 44 frames in either mode. Enforce the byte budget including extensions. Reserve frame/control metadata separately with its own maximum. Frame snapshots are not required to inspect a capture. Downloading and indexing must avoid keeping multiple full copies on the client. Set a client allocation ceiling and count both raw buffers and derived indices.

Single-owner capture avoids trying to merge incompatible frame counts and modes from two clients. Existing PRF/HWE per-connection OR rules continue to apply to their streams. Shared source hook locations fan out independently to each sink, so disabling the Log does not stop Timeline and stopping Timeline does not disarm Log or Functions.

## 7. Front-end model and interaction

Add `Debug/TimelineModel.h/.cpp` and `TimelineView.h/.cpp`. Keep parsing/capture control in the driver and recording logic in emulator glue. `ProfilerPanel` owns tab/view controls and delegates drawing. `App` owns capture results and lifecycle integration.

TimelineModel owns immutable frame descriptors, events, per-track interval indices, nested span relationships and gap markers. It supports time-window queries, hit testing, selected-region totals and exact identity lookup. Validate ordering per source as the schema defines it (ordinals for every producer; end ticks too, except for the DMA producers, which close on two clocks), parent/child relations and clipping flags once on ingestion. Do not reconstruct continuity across loss or timeline replacement.

Timeline controls are mode, display-frame count, Capture, Stop, Cancel and recording status. After capture, show completed frames, duration and terminal reason. Provide Fit Capture, Fit Frame, zoom under cursor, horizontal pan, track expansion and a time-range selection. Use cycles by default and milliseconds when actual clock metadata exists. Frame boundaries and VBlank markers remain distinct.

Show Master SH-2, Master interrupts, Slave SH-2, Slave interrupts, VDP1, SCU DMA levels, SCU DSP, Display and display-frame boundaries. Add child function rows only in detailed captures. Color by source/state, show names only where known, and explain uncertain/clipped spans in tooltips. Selecting a span shows start/end, elapsed/self cycles, CPU, PC/function, frame identity, reason and related draw/DMA id. Double-click navigates to the existing Assembly view when the current source matches. A frame selection can seek available rewind history by FrameKey. If no matching frame remains, keep the timeline usable and show that navigation is unavailable.

Use one canvas interaction region for time gestures, clipped draw-list rendering for spans, visible-track clipping and binary searches for visible time ranges. Collapse dense subpixel detail into density indicators until zoomed. Reuse `RowSelectable`, `ComboWidth` and `HorizontalSplitter` for label rows, controls and details. Avoid submitting one ImGui widget for every recorded function.

Resolve names through existing `FunctionNames` at display time. Generic scope names such as render, batch or wait require annotation or symbols. Initial detailed capture shows observed function names/addresses. A later named-region feature can associate begin/end addresses with labels and use the same trace semantics. Captures contain the information that established each label so stale code mappings are detectable.

## 8. Work breakdown and completion gates

| Step | Changes | Completion evidence |
|---|---|---|
| 0. Clock and event semantics | Audit source timestamps and every rebase clamp, derive the VDP1/DSP completion rule, measure per-frame event rates, freeze lifecycle, schema and defaults | Real patched component tests prove timestamp ordering, boundary carry, the rebase rule and declared precision. Event-rate table justifies the frame defaults and byte budget |
| 1. Recorder core | New `Integration/Common/SeTimeline.h`, `Integration/Mednafen/se_timeline_capture.c/.h`, finite state machine and bounded builder | Exact N-frame capture, capacity stop, seeded states, reset/load/foreign-hook handling without sockets |
| 2. Hardware capture | Anchored hook additions in `apply.py` and glue, timing metadata | Exact event/spans in real SH-2, VDP1, SCU and DMA harnesses, no continuous CPU callback required |
| 3. Transport and driver | Timeline capability, owner slot, commands, snapshot-less chunk reply, parse bounds, reconnect behavior | Real exporter/driver tests on local socket plus TCP, Windows named-pipe CI coverage, measured download time for a full-budget capture |
| 4. First Timeline UI | TimelineModel, TimelineView, App and ProfilerPanel wiring | Headless interaction tests and one real window capture showing a multi-refresh draw and display swaps |
| 5. Detailed functions | Flow consumers, trace span stack, callback demand and gaps | Exact call/slot/return ownership, interrupts, tail jumps, recursion and native-debugger takeover |
| 6. Whole-machine verification | V1 guest extensions, repeatable game scene, V3 comparisons | Expected guest results in both cache modes, actual overhead and artifact report |
| 7. Documentation and release | Subsystem page, feature map, user guide, wire/build docs | Old/new client compatibility, patch migration/revert and normal desktop checks pass |

Each step includes its tests in the same change. Proposed new files are implementation targets, not files created by this investigation. Update `COMMON_FILES`/source-copy lists and generated Mednafen build rules when adding capture files. Register sources across GLFW, SDL, DirectX and applicable web targets in `CMakeLists.txt`, including the App.cpp compile checks. Update the feature map and relevant subsystem documentation as behavior lands.

## 9. Verification cases with independently expected outcomes

- Capture a 1,000-cycle frame with slave on for [0,200) and [800,1000). The union of on intervals is exactly 400 cycles. A stall interval crossing the boundary contributes only its in-frame portion, with the rest in the following frame. Power-off time receives no function ownership.
- Run a known call, slot, child body, return and slot. Verify named child duration and caller ownership at both transfers. Repeat with recursion, repeated stalled PCs, IRQ between slot and target, unknown root, tail jump and unmatched exception return.
- Start VDP1 late in frame A and finish in frame B. There is one draw id crossing the boundary. Restart, swap abort, ENDR and invalid command each close with the right reason. An already-active capture-start draw has an unknown beginning. Work totals reconcile to exact command debits, independently of observed elapsed duration.
- Start a DMA at one frame's end and finish after the next. Retain descriptor identity and waiting time. An indirect next descriptor gets a new identity. Invalid routes are markers. Channel reset or capture end produces truncation instead of a fabricated completion.
- Hold a VDP1 draw, a DSP run and an SCU DMA open across a frame close. Each interval keeps its exact length and reports one start and one end.
- Take an interrupt and return with `rte` in Hardware mode, with no instruction callback installed. The result is one entry marker and one RTE-observed marker, labeled as preceding the slot, and no span claiming an exact end. Nest a second interrupt and verify both pair in order by PC and SP evidence. Raise an exception from the slot and verify it does not pop the wrong handler. Reset the CPU and cancel the capture with a handler open.
- Trigger an SMPC reset during a capture. It ends with reason MachineReset at that frame start and keeps the earlier frames.
- Record DSP start, pause, resume and END/ENDI, including manual step exclusion/inclusion according to the frozen definition. Validate observed boundaries separately from instruction-work cycles.
- Begin while paused, stop at a breakpoint, cancel during a halt, restore a native slot, fail a load, disconnect the owner with a passive peer (ownership must free while the peer stays attached), have the peer issue Begin before the emulate thread has consumed the old cancellation (it gets Busy or a new generation, and neither the old writer nor the old cancellation touches the new storage), and compete for ownership. Check callback demand, result status and thread identity.
- Force buffer capacity early, parser length overflow, truncated chunk, unknown record extension, duplicated request/read, invalid checksum and reconnect during download. Keep received results internally consistent and visibly partial where applicable. Verify a chunk reply contains no snapshot bytes, and that a parent written after its children resolves on ingestion.
- Ensure enabling only the Log, only Timeline, or both yields the intended independent streams. Log suppression must never silently remove timeline events.
- Headless UI tests cover zoom anchoring, pan, selection, nested rows, row overlap, navigation and missing rewind data. Large capture tests measure visible query cost and total memory, including derived indices.

Use the existing patch migration/revert checks and `check_component.py`. Demonstrate that disabling each important source hook fails its corresponding behavioral test. Keep the real core transition under test and stub only surrounding services. Extend V1 expected values before running the guest. Then test Dragon Force transitions and Virtua Fighter attract scenes from fixed states. Game scenes verify integration and correlation. For absolute hook validation, use an independent source trace and account for the declared scheduler uncertainty.

Benchmark connected idle, hardware capture, detailed capture and post-capture inspection with identical rewind, audio, rendering, cache and throttle settings. Include allocation counts and callback state. Hardware capture must avoid activating instruction callbacks on its own. After detailed capture, callback mode must equal the remaining debugger demands. Capture-off overhead should stay within the predeclared measurement tolerance, recommended 2% median host time/frame across repeated controlled runs. If exceeded, profile the disabled guards and consider a specialized build only after locating the cost.

## 10. Scope choices and risks to carry into implementation review

The first deliverable is bounded hardware capture and a usable timeline. Detailed nested SH-2 calls follow as a separately measured mode. Retain elapsed precision labels for VDP1/DSP until event scheduling and budget arithmetic establish stronger bounds. DMA lifetime provides concurrency information but does not establish bus occupancy.

A 68000 execution timeline, per-scanline bus ownership, every bus access, per-instruction DSP traces, automatic wait-loop recognition, user named-region instrumentation, capture export formats and persistent rewind storage are follow-ups. The core capture schema should support them without requiring them in the initial feature. File export is useful once the schema is stable, especially for sharing a reproducible regression capture.

Main implementation risks are clock alignment across cooperative device updates, timestamp carry across frame rebases, resumable macro restrictions, lost ownership around interrupts/tail transfers, independently owned callback demands, and partial captures that could otherwise appear complete. Each has an explicit completion test above. No real-game performance or timing claim is established by this source investigation.

## 11. Candidate features

Proposals for review, none committed. They are grouped by when they would land. Only two affect the capture contract, and those must be decided before the schema is frozen in step 0.

### Decide before the schema freeze

- **Trigger-based capture start.** Begin on a breakpoint or tracepoint hit, a chosen VBlank, or a slow game frame, in addition to "the next N frames". Slow frames are usually intermittent, so this is what makes a bounded capture find them.
  - A slow game frame cannot be detected from display-frame length. A display frame is one `Emulate()` call ended by VDP2 scan timing, so a game that misses a 30 FPS deadline still produces display frames of ordinary length, and a threshold on `end_ts` would mostly observe clock or video-mode changes and CPU overshoot. The monitored quantity must be game or draw progress. Two candidates: a VDP1 draw still unfinished at a selected framebuffer swap or VBlank, or the guest-time interval between two chosen markers (draw start, draw end, swap, a tracepoint) exceeding an explicit budget. Budgets are stated in guest time using the frame's actual clock metadata, never raw cycle counts, so an NTSC/PAL or clock-mode change cannot satisfy one by itself. A host-time overrun is a different condition and, if offered, is labeled separately.
  - Every trigger kind needs the same three definitions before its request fields are frozen: the exact trigger timestamp, how much prehistory is retained, and whether recording starts immediately with a partial first frame or at the next frame boundary. Recommended default: start at the next boundary, since tracks are seeded there, and flag the trigger frame as not captured. A slow-frame trigger is only known after the fact, so it is useful only with a pre-trigger ring of completed frames.
  - This adds a trigger description to the Begin request and an Armed-waiting state. If the ring is too costly for the first version, reserve the request fields and ship the breakpoint, tracepoint and VBlank triggers only.
  - Tests: a steady 30 FPS sequence must not trigger. A missed draw deadline must trigger while every display frame has ordinary guest length. A clock or video-mode change alone must not trigger.
- **Memory access overlay.** Mark reads and writes to a watched address range on the timeline, to answer who touched an address and when. It needs a record kind with address, size, direction and PC, and a producer on the bus-access path, which is per access and must be benchmarked like function mode. Reserve the record kind and track id now. Implement later.

### First version, front-end only

These use the spans and selected-region totals the plan already stores.

- **Aggregated views.** A flame graph and a sortable self/inclusive-time table for the selected time range, per CPU.
- **Frame-time strip.** One bar per captured frame above the timeline, showing guest duration and whether a VDP1 draw crossed a swap. Clicking a bar fits that frame.
- **Search and highlight.** Find a function or event kind, highlight every occurrence, step to next and previous.
- **Measurement and bookmarks.** A ruler between two points, and named markers kept with the capture result.

### Second step

- **Save, load and compare captures.** Section 10 defers file export until the schema is stable. Comparing a capture from before a patch with one after it is the main ROM-hacking use, so it should follow the first version directly. An export to Chrome trace or Perfetto format also gives an existing mature viewer.
- **Causality links.** Connect a register write to the DMA or draw it started, an SCU interrupt delivery to its SH-2 acceptance, and a draw to the swap that displayed it. The draw, descriptor and span ids identify objects, not causes: no record carries a token for the register write or interrupt delivery that started something. Where a producer can establish the relationship at the hook, such as the PTMR write that calls `StartDrawing`, or the swap that displays a known draw id, it records an explicit source-event reference. Any association derived on ingestion from timing and ids is labeled inferred, and ambiguous cases are left unlinked.
- **Per-draw VDP1 command list.** Expand a draw span into its commands with the work cycles each was charged, and navigate to the existing VDP1 viewer. Needs one record per command fetch, so it counts against the event budget and is an opt-in track.
- **Counter tracks.** Line graphs beside the spans for bus accesses, VDP1 work cycles, DMA bytes and interrupt rate. The per-frame counters exist. This needs them sampled at a finer interval, such as per scanline, with the sampling cost measured.

### Later

- **User-defined regions.** Already a follow-up in section 7. Its value rises once aggregated views exist.
- **Statistical sampling mode.** A PC sample every N cycles as a third capture mode, for long captures where full function tracing is too slow. Results are statistical and must be labeled so.
- **68000, SCSP and CD block tracks.** For audio and loading stalls. Each needs its own timestamp validation, as section 3 requires for any new producer.

Per-scanline bus ownership and per-instruction DSP traces stay out of scope, as in section 10, unless a specific investigation needs them.

## Source references

- [Profiler model, lifecycle and validation documentation](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Docs/Codebase/Systems/Profiler.md)
- [Hardware event stream, limits and precision](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Docs/Codebase/Systems/HardwareEvents.md)
- [Emulator patch source](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Integration/Mednafen/apply.py)
- [Mednafen glue and flow tracking](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Integration/Mednafen/se_mednafen_glue.c)
- [Exporter and connection lifecycle](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Integration/Common/se_export.c)
- [Live driver](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/Drivers/Live/src/LiveDriver.cpp)
- [Profiler panel](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/FrontEnd/src/ProfilerPanel.cpp)
- [Application integration](https://github.com/NoahSteam/RomHackingTools/blob/d22f0f0/SaturnExplorer/FrontEnd/src/App.cpp)
- [Pinned Mednafen scheduler and cores](https://github.com/NoahSteam/mednafen-git/tree/783518d9f596fe2d363bd5c3904f9a02ec39c897/src/ss)
