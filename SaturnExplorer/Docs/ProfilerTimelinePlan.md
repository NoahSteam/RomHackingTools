# Saturn Explorer timeline profiler implementation plan

Prepared 2026-12-05. Implementation proposal following source inspection. Suggested defaults and APIs below are design decisions for review.

## 1. Baseline and intended result

Repository inspected at `d22f0f0a17607f706cc58fe68c145106302ce82b` on master. Pinned Mednafen source inspected at `783518d9f596fe2d363bd5c3904f9a02ec39c897`, version 1.32.1. Read the project instructions, profiler and hardware-event documentation, and the implementation paths listed below. This investigation used source inspection. Whole-machine timing and capture overhead still require measurement.

Add a Timeline tab to the existing Profiler. It records a bounded number of upcoming emulated display frames, then provides a zoomable view of concurrent CPU and device activity. The horizontal axis uses guest time. VBlank, framebuffer changes and display-frame boundaries remain visible while zooming into CPU work.

Two explicit capture modes use the same patched Mednafen executable.

| Mode | Recorded detail | Expected cost to measure |
|---|---|---|
| Hardware | SH-2 execution/sleep/stall/off intervals, interrupts, VDP1 draw lifecycle, SCU DMA, DSP state, display markers | Conditional hooks and interval coalescing, without requesting continuous CPU callbacks |
| Hardware + functions | Hardware tracks plus nested observed SH-2 calls and returns | Continuous instruction observation through the existing debug callback, with bounded event output |

Default to 60 upcoming display frames, with presets 1, 2, 10 and 60 and a maximum of 300. Limit the first version to one capture owner per emulator, a 64 MiB record budget and a separate small control/metadata reserve. Complete recording before downloading it. These choices make CPU slowdown, connection ownership and memory use easier to measure and verify.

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

Resolve this contract before implementing the UI. Incorrect timing would make aligned tracks misleading.

Each capture records the emulator run identity, capture id, source timeline id, requested mode, actual mode, cache mode, timestamp schema and clock metadata. Each display frame records its reserved `(timelineId, frameNo)`, cumulative start tick, pre-rebase `end_ts`, clock divisor and actual master-clock frequency. Obtain frame identity on the emulate thread with `SeExportFrameIdentity`. Frame-close data must be collected before `RebaseTS` and `AdjustTS`, at the existing `FRAME_CLOSE_HOOK` after `SMPC_EndFrame`.

Use cumulative SH-2 cycles as the canonical storage axis. Maintain a 64-bit frame base by adding the actual completed frame lengths. A source timestamp is its signed frame-relative SH-2 timestamp plus this base. Preserve the signed value while converting, since CPUs may retain a negative carry after rebase. Add checked arithmetic and explicit handling for pre-capture time. Clock changes are piecewise, so conversion into milliseconds uses each frame's real clock frequency and divisor. The Display Rate dropdown is insufficient for converting cycles to time.

Read timestamps from each producer's own context.

| Producer | Timestamp source and precision |
|---|---|
| Master/slave instruction and idle steps | That CPU's `timestamp`, including its own rebase carry |
| Slave power | Actual `SetActive` edge and the CPU timestamp already used by lifecycle accounting |
| CPU exceptions | Actual exception-entry hook with CPU timestamp and vector metadata |
| VDP1 | Explicit event timestamp for register/start/swap operations, and update/budget context for completion |
| SCU DMA | Relevant DMA/update scheduler clock at start/end, audited in the actual transfer path |
| SCU DSP | Register-write scheduler clock and scheduled DSP update/budget position |
| 68000, if added later | Sound-domain timestamp converted through the actual clock-ratio accumulator |

Different CPU clocks can lead or lag the current scheduler event. Preserve event order per source and allow cross-source timestamp ordering to differ from hook-call order. Give records a producer ordinal for equal timestamps. Avoid globally clamping timestamps to the most recent event from another track. A CPU step that crosses a frame boundary must carry its tail into the following frame. Draw spans may cross any number of display frames.

Classify timestamps as exact modeled transition, scheduler-observed, or inferred/clipped boundary. VDP1 command work is charged ahead in resumable budget chunks, and `StartDrawing` seeds a 263-cycle budget. An end noticed during `DoDrawing` does not automatically have an exact completion time equal to `lastts`, or equal to `lastts - CycleCounter`. Initially display a clearly identified observed draw interval, including the scheduler uncertainty. The spike must derive and test a more precise reconstruction before claiming one. Keep command-work counts as separate span details.

Spike deliverables are a short timing table from real patched component tests and a capture containing master/slave events, a delayed VDP1 completion, a multi-frame draw and a mode/clock boundary. Record any measured source resolution in the capture metadata. A track without a trustworthy timestamp remains explicitly unavailable until its source adapter is validated.

## 4. Capture state machine and ownership

Proposed states are Idle, Armed, Recording, Finalizing, Ready, Downloading, Complete, Cancelled and Failed. Finalizing seals metadata and any open intervals. Terminal results state the cause and the number of complete and partial frames recorded.

1. The UI requests a mode, frame limit and byte limit. The driver submits a bounded request with a monotonic request id.
2. The exporter reserves one owner in `SeServeClient`, under its state lock. Other clients receive Busy and can continue ordinary debugging. A retry with the same request id returns the existing result. A competing request cannot replace it.
3. The emulate thread arms at a safe boundary. Begin after pending loads and after Mednafen has established the actual frame clock, before `rltab[...][DBG_NeedCPUHooks()]` selects the run loop. If necessary add an anchored begin hook just before run-loop selection. Seed all tracks from real device state.
4. Record the next N completed display frames. Only their guest time contributes duration. A breakpoint or host pause adds zero emulated time. A request arriving at a mid-frame halt remains visibly pending until the next boundary.
5. At the final boundary, close spans with a capture-end flag, seal the result and remove timeline's callback demand. Retain callback demands from the existing Functions profiler, tracepoints, stepping and breakpoints.
6. Download immutable chunks and acknowledge release. Completed data stays available until explicit release, replacement by the owner, or disconnect. UI capture results already downloaded remain inspectable after disconnect.

Explicit lifecycle rules

- Stop records up to the next safe boundary. Cancel discards the active session. While halted, show the pending state and allow cancellation metadata to be processed by the emulate thread's halt gate. Hook teardown must follow the existing handler-exit protection. Do not make the host wait indefinitely for a frame to finish merely to acknowledge cancellation.
- A successful rewind/native slot/state load terminates the active capture as interrupted, closes observed spans with truncation flags, and starts no replacement recording automatically. Failed loads preserve the current timeline. Route SE and native loads through the existing single notification owner to prevent duplicate invalidation.
- CPU reset or power-off closes that CPU's open states and functions. It does not imply a whole-machine timeline change. A reset affecting the whole machine terminates the session or emits an explicit discontinuity according to the frozen capture contract.
- Disconnect cancels that connection's capture and removes its callback demand. Apply teardown safely from the emulate thread. Reconnect negotiates capabilities and starts Idle, with no automatic expensive capture restart.
- Native debugger callback takeover invalidates function coverage for the affected interval. Hardware recording may continue. Emit a visible function observation gap and reseed ownership when SE's callback returns.
- At capacity, stop early and keep a bounded partial result with reason BufferFull. Do not overwrite oldest records or silently continue pairing unmatched events. Reserve enough control space to report the final valid position and every open span's truncation.

## 5. Producer hooks and track semantics

All mutations to recording buffers occur on the emulate thread. Disabled hooks perform a local enabled test. Recording paths use preallocated storage and numeric ids, with no per-event strings, allocation, socket send or exporter-wide lock. Seal data at safe boundaries and expose it to readers under a short publication lock.

### SH-2 state tracks

Add instrumentation beside the existing SLEEP `timestamp += 3`, standby `+= 7`, and burst/external-halt `+= 7` sites in `sh7095_ops.inc`. Pass the actual pre/post timestamps and a reason. Coalesce adjacent intervals of the same state. Every supported copy of `sh7095_ops.inc`, including `sh7095s_rsu.inc`, must compile and behave consistently.

The complement of known sleep/stall/off intervals is labeled execution including waits. Keep polling loops in that category unless the user supplies a named wait scope. Avoid implying that every bus wait is separately modeled. Preserve exact pseudo-step intervals rather than stretching them across transition work between idle steps. At each frame close, clip the portion within that display frame and retain any advanced tail. Validate integrated durations against the corresponding raw counters with documented edge clipping.

Sleeping CPUs can execute the pseudo-step hundreds of thousands of times across a short recording. Use an inline coalescer with per-CPU pending state, and append only when the interval changes or closes. Its repeated local timestamp updates still have a cost, which the hardware-mode benchmark must measure. Do not claim negligible overhead merely because the final event count is small.

### Interrupts and exceptions

Reuse exception hook locations in `apply.py::HWEV_EXC`. Capture CPU, saved PC, vector, handler PC and source timestamp before loss of ownership can erase context. Mark entry immediately. Detailed capture can form a handler span only when a matching exception-return is observed. Nested interrupts require their own stack and saved return/SP evidence. An unmatched `rte` produces a marker and unknown coverage. SCU interrupt delivery and SH-2 acceptance are separate events and must remain separately labeled.

### VDP1 and display

Reuse the `HWEV_VDP1` sites for draw start, natural END, swap abort and framebuffer swap. Add termination coverage for invalid commands, software ENDR and reset. On restart, end the prior draw as restarted before starting the next. Track draw id and framebuffer bank. Seed an already-active draw as started before capture, with an open-left marker.

Use draw activity spans and explicit completion reasons. Include command fetch count and command-work cycle deltas as details. These counts do not define elapsed span width. The draw work counter excludes CPU-access slowdown penalties and can exceed a display frame in instant-draw mode. Preserve that meaning.

VBlank IN/OUT and framebuffer swaps are markers. A Display track records the bank selected for display until the next swap, with draw provenance when observed. A bank switch does not guarantee new pixels or a completed draw. Do not infer a universal game-frame rate or declare a missed frame from a fixed utilization threshold. Let users see whether the relevant draw finished before the observed swap. A 30 FPS game's draw can visibly span two refresh intervals.

### DMA

Record SCU descriptor start/end at the validated transfer sites in `scu.inc`, maintaining identity by level plus descriptor generation. Indirect chains create separate descriptors. Add restart, abort/reset and rejected-transfer outcomes. A descriptor interval means transfer lifetime and may include waiting. It cannot be labeled continuous bus ownership. Retain source, destination, bus route and requested byte count. Record actual transferred bytes only after independently validating a transfer-unit hook.

The current SH-2 DMAC log seeds a run shadow and may omit a start when capture begins mid-transfer. Timeline capture must emit initial state or an unknown-start interval. Its run-condition interval also needs an observed/approximate label. Add a read-only accessor for initial channel state if required.

### SCU DSP

Seed `DSP.IsRunning` and observe changes at the DSP control register path in `scu.inc`, `SCU_UpdateDSP`, the END/ENDI path in `scu_dsp_misc.cpp`, reset and load. Initially label spans scheduler-observed DSP running and show scheduled instruction-work cycles separately. PAUSE, manual step and DMA-related waits must have explicit definitions. Per-instruction DSP nesting and exact execution micro-timing are later extensions.

### Nested SH-2 functions

Use `SeMdfnTrackFlow`/`SeMdfnFlowAdvance` and emit completed calls and returns when transfer completion is observed after a delay slot. Call and slot time remain in the caller. A callee's return and slot remain inside its span. A call back to the same function still creates a new span id so recursion works.

Maintain a trace-owned stack of span ids per CPU using observed flow notifications. The exporter shadow stack currently performs locked mutations and holds debugger-specific ownership state. Avoid inserting a new exporter lock on every instruction. Share flow decoding and ownership evidence, with an optional trace consumer called only for relevant changes.

Unknown roots display address ranges. Tail transfers split a span only when evidence supports the new owner. Unproven transfers mark ownership unknown. After exception entry, observation loss, reset, stack overflow or missing records, close uncertain spans and display a gap. A freshly observed call from unknown code can establish a named child, whose return resumes the unknown parent. Repeated PCs during a stall must never push duplicate calls. Track function self time as execution intervals intersected with the span, while inclusive elapsed duration includes observed waits and descendants. Show both with their units.

Extend `SeSyncCpuHook` with an independent timeline-function demand. Combine it with existing callback demands. Review `SeSsHookNeedsSync`, foreign callback handling and handler-exit deferral together. Timeline capture must not silently change the current profiler's requested attribution mode or the native debugger's callback ownership.

## 6. Protocol and memory layout

Recommended first version uses the existing v27 capability-gated opt-in extension pattern. Add `SE_LIVE_CAP_TIMELINE` and separate function-timeline support. Advertise only supported tracks. A client must read capabilities before sending new verbs. A connection without timeline opt-in receives the existing reply layout. If implementation changes unconditional reply framing, increase the protocol version instead.

Freeze exact encoding before hooks land. Proposed names are provisional.

| Operation | Contract |
|---|---|
| Begin | Length/version checked request containing request id, mode, track mask, frame count and byte limit |
| Status/stop/cancel | Capture id and request id, applied only on the emulate thread, idempotent results |
| Read chunk | Capture id and explicit byte offset, available only for a sealed result, repeatable reads |
| Release | Owner releases result after validated download or discard |

Use a sticky optional reply section only after successful opt-in. Parse its presence from the sent request and capability state, as Hardware Events already does. State in the protocol exactly where it follows existing optional sections. Reject oversized payloads and unsupported versions before consuming an ambiguous body. Keep normal control replies responsive while downloading, with a maximum 64 KiB data chunk per request and bounded scheduling priority.

Capture header contains schema version, source build ids, mode/support flags, clock metadata, terminal reason, completed frame count, record count, byte count and integrity checksum. Frame descriptors carry full identities and timing. Proposed event records have a fixed 48-byte base encoding with explicit kind, track, precision/flags, frame descriptor index, producer ordinal, 64-bit start and end ticks, span id, parent id, address and numeric payload. Events needing more arguments use length-delimited typed extensions. Freeze field offsets and include C/C++ size and serialization tests. Never serialize native structs directly.

A 64 MiB record budget holds approximately 1.39 million 48-byte base events before extensions. Enforce the byte budget including extensions. Reserve frame/control metadata separately with its own maximum. Frame snapshots are not required to inspect a capture. Downloading and indexing must avoid keeping multiple full copies on the client. Set a client allocation ceiling and count both raw buffers and derived indices.

Single-owner capture avoids trying to merge incompatible frame counts and modes from two clients. Existing PRF/HWE per-connection OR rules continue to apply to their streams. Shared source hook locations fan out independently to each sink, so disabling the Log does not stop Timeline and stopping Timeline does not disarm Log or Functions.

## 7. Front-end model and interaction

Add `Debug/TimelineModel.h/.cpp` and `TimelineView.h/.cpp`. Keep parsing/capture control in the driver and recording logic in emulator glue. `ProfilerPanel` owns tab/view controls and delegates drawing. `App` owns capture results and lifecycle integration.

TimelineModel owns immutable frame descriptors, events, per-track interval indices, nested span relationships and gap markers. It supports time-window queries, hit testing, selected-region totals and exact identity lookup. Validate monotonicity per source, parent/child relations and clipping flags once on ingestion. Do not reconstruct continuity across loss or timeline replacement.

Timeline controls are mode, display-frame count, Capture, Stop, Cancel and recording status. After capture, show completed frames, duration and terminal reason. Provide Fit Capture, Fit Frame, zoom under cursor, horizontal pan, track expansion and a time-range selection. Use cycles by default and milliseconds when actual clock metadata exists. Frame boundaries and VBlank markers remain distinct.

Show Master SH-2, Master interrupts, Slave SH-2, Slave interrupts, VDP1, SCU DMA levels, SCU DSP, Display and display-frame boundaries. Add child function rows only in detailed captures. Color by source/state, show names only where known, and explain uncertain/clipped spans in tooltips. Selecting a span shows start/end, elapsed/self cycles, CPU, PC/function, frame identity, reason and related draw/DMA id. Double-click navigates to the existing Assembly view when the current source matches. A frame selection can seek available rewind history by FrameKey. If no matching frame remains, keep the timeline usable and show that navigation is unavailable.

Use one canvas interaction region for time gestures, clipped draw-list rendering for spans, visible-track clipping and binary searches for visible time ranges. Collapse dense subpixel detail into density indicators until zoomed. Reuse `RowSelectable`, `ComboWidth` and `HorizontalSplitter` for label rows, controls and details. Avoid submitting one ImGui widget for every recorded function.

Resolve names through existing `FunctionNames` at display time. Generic scope names such as render, batch or wait require annotation or symbols. Initial detailed capture shows observed function names/addresses. A later named-region feature can associate begin/end addresses with labels and use the same trace semantics. Captures contain the information that established each label so stale code mappings are detectable.

## 8. Work breakdown and completion gates

| Step | Changes | Completion evidence |
|---|---|---|
| 0. Clock and event semantics | Audit source timestamps, derive VDP1/DSP uncertainty, freeze lifecycle and schema | Real patched component tests prove timestamp ordering, boundary carry and declared precision |
| 1. Recorder core | New `Integration/Common/SeTimeline.h`, `Integration/Mednafen/se_timeline_capture.c/.h`, finite state machine and bounded builder | Exact N-frame capture, capacity stop, seeded states, reset/load/foreign-hook handling without sockets |
| 2. Hardware capture | Anchored hook additions in `apply.py` and glue, timing metadata | Exact event/spans in real SH-2, VDP1, SCU and DMA harnesses, no continuous CPU callback required |
| 3. Transport and driver | Timeline capability, owner slot, commands/chunks, parse bounds, reconnect behavior | Real exporter/driver tests on local socket plus TCP, Windows named-pipe CI coverage |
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
- Record DSP start, pause, resume and END/ENDI, including manual step exclusion/inclusion according to the frozen definition. Validate observed boundaries separately from instruction-work cycles.
- Begin while paused, stop at a breakpoint, cancel during a halt, restore a native slot, fail a load, disconnect the owner with a passive peer, and compete for ownership. Check callback demand, result status and thread identity.
- Force buffer capacity early, parser length overflow, truncated chunk, unknown record extension, duplicated request/read, invalid checksum and reconnect during download. Keep received results internally consistent and visibly partial where applicable.
- Ensure enabling only the Log, only Timeline, or both yields the intended independent streams. Log suppression must never silently remove timeline events.
- Headless UI tests cover zoom anchoring, pan, selection, nested rows, row overlap, navigation and missing rewind data. Large capture tests measure visible query cost and total memory, including derived indices.

Use the existing patch migration/revert checks and `check_component.py`. Demonstrate that disabling each important source hook fails its corresponding behavioral test. Keep the real core transition under test and stub only surrounding services. Extend V1 expected values before running the guest. Then test Dragon Force transitions and Virtua Fighter attract scenes from fixed states. Game scenes verify integration and correlation. For absolute hook validation, use an independent source trace and account for the declared scheduler uncertainty.

Benchmark connected idle, hardware capture, detailed capture and post-capture inspection with identical rewind, audio, rendering, cache and throttle settings. Include allocation counts and callback state. Hardware capture must avoid activating instruction callbacks on its own. After detailed capture, callback mode must equal the remaining debugger demands. Capture-off overhead should stay within the predeclared measurement tolerance, recommended 2% median host time/frame across repeated controlled runs. If exceeded, profile the disabled guards and consider a specialized build only after locating the cost.

## 10. Scope choices and risks to carry into implementation review

The first deliverable is bounded hardware capture and a usable timeline. Detailed nested SH-2 calls follow as a separately measured mode. Retain elapsed precision labels for VDP1/DSP until event scheduling and budget arithmetic establish stronger bounds. DMA lifetime provides concurrency information but does not establish bus occupancy.

A 68000 execution timeline, per-scanline bus ownership, every bus access, per-instruction DSP traces, automatic wait-loop recognition, user named-region instrumentation, capture export formats and persistent rewind storage are follow-ups. The core capture schema should support them without requiring them in the initial feature. File export is useful once the schema is stable, especially for sharing a reproducible regression capture.

Main implementation risks are clock alignment across cooperative device updates, timestamp carry across frame rebases, resumable macro restrictions, lost ownership around interrupts/tail transfers, independently owned callback demands, and partial captures that could otherwise appear complete. Each has an explicit completion test above. No real-game performance or timing claim is established by this source investigation.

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
