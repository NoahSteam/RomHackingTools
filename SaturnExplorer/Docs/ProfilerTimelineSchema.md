# Timeline profiler: capture lifecycle, record schema and wire encoding

Frozen: the "freeze" item of step 0 in [ProfilerTimelinePlan.md](ProfilerTimelinePlan.md). The layouts and constants are in `Integration/Common/SeTimeline.h`, and the capture state machine and blob builder in `Integration/Mednafen/se_timeline_capture.c` (step 1). No emulator hook feeds the recorder and no server answers `TLN` yet. A change to any layout or value on this page is a schema version change. Timing rules come from [ProfilerTimelineStep0.md](ProfilerTimelineStep0.md).

Two things are deliberately not final. The limits marked provisional are chosen defaults. Measured event rates for the streams countable today are consistent with them (the step 0 page, "Event rates"), and they are confirmed or changed when the recorder can sum encoded bytes. The reserved trigger and memory-overlay fields have their layout fixed here and their behaviour defined when they are built.

All multi-byte fields are little-endian. Nothing is serialized from a native struct. A reader takes each length from the stream, reads the fields it knows and skips the rest.

## 1. Capability and compatibility

| Bit | Value | Meaning |
|---|---|---|
| `SE_LIVE_CAP_TIMELINE` | 2048 | The `TLN` verb works and Hardware mode captures are produced |
| `SE_LIVE_CAP_TIMELINE_FUNCTIONS` | 4096 | Hardware + functions mode works (a debugger build) |

The protocol version stays 27. The reasoning is the one used for hardware events: a connection that never sends `TLN` gets byte-identical v27 replies, and a client must not send `TLN` to a server whose capability bit is clear, because an old server would answer it as `GET` and misread the payload as further requests. The gate sits at the driver's single send point.

The chunk reply in section 4 is a new reply shape. It does not need a version increase either, because the shape of every reply is determined by the request that caused it: only a `TLN` Read is answered with a chunk reply, and it is always answered with one, including on failure.

## 2. Request

Verb `TLN\n`. The 4-byte argument is the payload length in bytes. The server rejects a length below 12 or above 256 before consuming an ambiguous body, the way the existing payload verbs bound theirs.

Common payload header, 12 bytes:

| Offset | Type | Field |
|---|---|---|
| 0 | u16 | `op` |
| 2 | u16 | `payloadVersion`, 1 |
| 4 | u32 | `requestId`, chosen by the client, monotonic per connection |
| 8 | u32 | `captureId`. 0 for Begin and Status. Every other op names the capture it applies to and is ignored with result WrongCapture for any other |

| `op` | Name | Body after the header |
|---|---|---|
| 1 | Begin | 36 bytes, below |
| 2 | Stop | none. Records up to the next frame boundary, then seals |
| 3 | Cancel | none. Discards the capture |
| 4 | Status | none. Changes nothing. Used to opt in and to poll |
| 5 | Read | u64 `offset`, u32 `maxLen` (at most 1 MiB) |
| 6 | Release | none. Frees a sealed result |

Begin body:

| Offset | Type | Field |
|---|---|---|
| 12 | u8 | `mode`: 1 Hardware, 2 Hardware + functions |
| 13 | u8 | `triggerKind`: 0 next frame boundary. Reserved: 1 breakpoint, 2 tracepoint, 3 VBlank, 4 draw unfinished at swap, 5 marker interval over budget |
| 14 | u16 | `flags`, 0 |
| 16 | u32 | `trackMask`, bit n = track id n from section 6. 0 means every supported track |
| 20 | u32 | `frameCount`, 1 to 3600 (provisional ceiling) |
| 24 | u32 | `byteLimit` for records. 0 means the server default. Provisional default and ceiling 64 MiB |
| 28 | u32 | `preTriggerFrames`, 0. Reserved for the pre-trigger ring |
| 32 | u32[4] | `triggerArg`, 0. Reserved: address or tracepoint id, marker pair, guest-time budget in microseconds |

A server that does not implement a trigger kind answers Unsupported and starts nothing. It reports the kinds it implements in the status section, so a client never has to probe. A non-zero reserved field under `triggerKind` 0 is BadRequest.

A repeated request with the same `requestId` on the same connection returns the first result and has no second effect.

A `byteLimit` above the ceiling, a `frameCount` outside its range and an unknown `mode` are BadRequest. A `trackMask` naming no supported track is Unsupported; unsupported bits beside supported ones are dropped, and the header's `trackMask` says what was recorded.

## 3. Status section

The first `TLN` on a connection opts it into a trailing status section on every ordinary reply from then on, placed after the perf section and after the hardware event section if that is also present. Every op except Read is answered with an ordinary reply.

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | `sectionLen`, 72 today, counted from offset 0 |
| 4 | u32 | `state`, below |
| 8 | u32 | `captureId` of the current capture, 0 when Idle |
| 12 | u32 | `lastRequestId` this connection sent that the server has processed |
| 16 | u32 | `lastResult`, below |
| 20 | u32 | `flags`: 1 this connection owns the capture, 2 retry later (previous generation not yet acknowledged) |
| 24 | u32 | `terminalReason`, 0 until sealed |
| 28 | u32 | `modeActual` |
| 32 | u32 | `supportedTracks` |
| 36 | u32 | `supportedTriggers`, bit n = `triggerKind` n |
| 40 | u32 | `framesRequested` |
| 44 | u32 | `framesCompleted` |
| 48 | u64 | `recordBytes` used so far |
| 56 | u64 | `totalLen` of the sealed capture, 0 until Ready |
| 64 | u32 | `recordLimit`, the byte limit in force |
| 68 | u32 | `maxChunk`, the largest `maxLen` the server accepts |

`state`: 0 Idle, 1 Armed (accepted, waiting for the begin hook; also the state while halted), 2 Recording, 3 Finalizing, 4 Ready, 5 Cancelling (released by its owner, waiting for the emulate thread to acknowledge).

`lastResult`: 0 Ok, 1 Busy, 2 Unsupported, 3 BadRequest, 4 WrongCapture, 5 NotOwner, 6 NotReady, 7 NoSlot.

The plan's Downloading, Complete, Cancelled and Failed are client states. The server has no memory of a capture after Release, Cancel or its owner's disconnect.

## 4. Chunk reply

The reply to Read, and only to Read. It carries no snapshot and no optional section.

| Offset | Type | Field |
|---|---|---|
| 0 | u8[4] | `'S' 'E' 'T' 'C'` |
| 4 | u32 | `headerLen`, 36 |
| 8 | u32 | `captureId` |
| 12 | u32 | `result`, as `lastResult` |
| 16 | u64 | `offset`, echoed |
| 24 | u64 | `totalLen` |
| 32 | u32 | `length` of the bytes that follow, at most `maxLen` |

then `length` bytes of the capture blob. A failed Read has `length` 0. An `offset` equal to `totalLen` succeeds with `length` 0, and a larger one is BadRequest. A `maxLen` above the chunk limit is treated as the limit. Reads are repeatable and may be issued in any order. Integrity is checked once, by the blob's own checksum, after the last chunk. The client interleaves Reads with ordinary polls.

## 5. Lifecycle

| From | Event | To | Notes |
|---|---|---|---|
| Idle | Begin accepted | Armed | Owner slot taken under `SE_LOCK`. New `captureId` |
| Idle, Cancelling | Begin while a generation is unacknowledged | unchanged | Busy with the retry flag |
| any but Idle | Begin from anyone | unchanged | Busy |
| Armed | Begin hook at a frame start | Recording | Tracks seeded from device state. Frame 0 starts here |
| Recording | Frame close, count reached | Finalizing | Reason FrameLimit |
| Recording | Stop, then the next frame close | Finalizing | Reason Stopped |
| Recording | Record budget exhausted | Finalizing | Reason BufferFull. The frame in progress is recorded as partial |
| Armed, Recording | State load or rewind succeeds | Finalizing | Reason StateLoad |
| Armed, Recording | Whole-machine reset at a frame start | Finalizing | Reason MachineReset |
| Finalizing | Open spans closed from the control reserve, header sealed | Ready | Emulate thread |
| Armed, Recording, Finalizing, Ready | Cancel, Release (Ready only) or owner disconnect | Cancelling | Slot freed. Storage is not reusable yet |
| Cancelling | Emulate thread acknowledges that generation | Idle | Storage reusable. At a frame boundary or the halt gate |

A capture that ends before completing one frame is still sealed, with zero complete frames, so the client can show why. Stop while Armed seals an empty capture with reason Stopped.

`terminalReason`: 1 FrameLimit, 2 Stopped, 3 BufferFull, 4 StateLoad, 5 MachineReset, 6 InternalError.

Only the emulate thread writes recorder storage and changes `state` out of Armed, Recording and Finalizing. The serving thread only posts requests and reads published values under the lock.

## 6. Tracks and producers

A track is where a record is drawn. A producer is the state machine that emitted it and owns its ordinal counter.

| Track id | Track | Producer id | Producer |
|---|---|---|---|
| 1 | Master SH-2 state | 1 | Master state coalescer |
| 2 | Master interrupts | 2 | Master exception hooks |
| 3 | Master functions | 3 | Master function stack |
| 4 | Slave SH-2 state | 4 | Slave state coalescer |
| 5 | Slave interrupts | 5 | Slave exception hooks |
| 6 | Slave functions | 6 | Slave function stack |
| 7 | VDP1 | 7 | VDP1 |
| 8 | Display | 8 | Display markers (swap, VBlank) |
| 9, 10, 11 | SCU DMA level 0, 1, 2 | 9, 10, 11 | One per level |
| 12 | SCU DSP | 12 | DSP |
| 13, 14 | Master, slave on-chip DMAC | 13, 14 | One per CPU |
| 15 | SCU interrupt delivery to the master | 15 | SCU master delivery (`CheckDoMasterInt`) |
| 16, 17 | Reserved: memory access, master and slave | 16, 17 | |
| 18 | Reserved: counter samples | 18 | |
| 19 to 21 | Reserved: 68000, SCSP, CD block | 19 to 21 | |
| 22 | Reserved: trigger | 22 | |
| 23 | Slave interrupt line | 23 | Slave IRL, driven directly by `SCU_SetHBVB` |

Within one producer, ordinals increase by one per record in append order. End ticks do not decrease in append order, except in the DMA producers (9, 10, 11, 13 and 14). Nothing is promised across producers.

The DMA producers close records on two clocks, the device's own and the bus, and the rules in section 8 pick one per end reason. Two valid ends can therefore be appended in the order they happened with the later one carrying the earlier tick: one DMAOR write completed channel 0 at DMAC tick 70119 and then disabled channel 1 at bus tick 70101. Neither tick is altered to hide this. For these producers a reader requires consecutive ordinals and start not after end in every record, and must not require ordered end ticks; it orders records for display by start tick, then ordinal. Append order remains the order in which the emulator made the changes.

## 7. Capture blob

```
header (128 bytes)
frame descriptors (frameDescCount x frameDescLen)
records (recordBytes)
```

### Header

| Offset | Type | Field |
|---|---|---|
| 0 | u8[4] | `'S' 'E' 'T' 'L'` |
| 4 | u16 | `schemaVersion`, 1 |
| 6 | u16 | `headerLen`, 128 |
| 8 | u32 | `captureId` |
| 12 | u32 | `requestId` of the Begin |
| 16 | u8 | `modeRequested` |
| 17 | u8 | `modeActual` |
| 18 | u8 | `cacheMode` (`SeSsCacheMode` at arming) |
| 19 | u8 | `terminalReason` |
| 20 | u32 | `flags`: 1 last frame is partial, 2 function coverage has gaps, 4 records were truncated at seal |
| 24 | u32 | `trackMask` actually recorded |
| 28 | u32 | `frameDescLen`, 64 |
| 32 | u32 | `frameDescCount`, complete frames plus a partial one if flagged |
| 36 | u32 | `recordBaseLen`, 48 |
| 40 | u64 | `recordCount` |
| 48 | u64 | `recordBytes`, including extensions |
| 56 | u64 | `totalLen` of the blob |
| 64 | u64 | `runId`: chosen once per emulator process, kept across reconnects and state loads. 0 means unknown and never matches another capture |
| 72 | u32 | `timelineId` at arming |
| 76 | u32 | `patchId`: a reproducible hash of the `apply.py` hook set the emulator was patched with. 0 means unknown and never matches |
| 80 | u8 | `triggerKind` |
| 81 | u8[3] | 0 |
| 84 | u32 | `triggerFrameIndex`, `0xFFFFFFFF` when there is none |
| 88 | i64 | `triggerTick` |
| 96 | u32 | `crc32` (IEEE) of the whole blob with this field as 0 |
| 100 | i32[2] | `cpuCarryIn`, master then slave: the CPU's frame-relative timestamp at arming. 0 for a powered-off slave |
| 108 | i32[2] | `cpuCarryOut`, master then slave: the CPU's timestamp minus `end_ts` at the final frame close. 0 for a powered-off slave or a capture sealed on a partial frame |
| 116 | u8[12] | 0 |

### Frame descriptor, 64 bytes

| Offset | Type | Field |
|---|---|---|
| 0 | u64 | `frameNo` from `SeExportFrameIdentity` |
| 8 | u32 | `timelineId` |
| 12 | u32 | `flags`: 1 partial, 2 clock divisor differs from the previous frame, 4 PAL, 8 interlaced |
| 16 | i64 | `startTick`, cumulative SH-2 cycles. Frame 0 starts at 0 |
| 24 | u32 | `lengthCycles`, the pre-rebase `end_ts`. For a partial frame, the cycles recorded |
| 28 | u32 | `clockDivisor` (`cur_clock_div`, 61 or 65) |
| 32 | u32 | `masterClockHz` as Mednafen holds it (1746818182 NTSC, 1734687500 PAL) |
| 36 | u8[28] | 0 |

Seconds for a frame are `lengthCycles * clockDivisor / masterClockHz`. `startTick` of frame n+1 equals `startTick + lengthCycles` of frame n.

### Record, 48-byte base

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `kind`, section 8 |
| 1 | u8 | `track` |
| 2 | u8 | `precision`: low nibble for the start, high nibble for the end |
| 3 | u8 | `extUnits`, extension length in 8-byte units, 0 to 255 |
| 4 | u16 | `flags`, below |
| 6 | u16 | `producer` |
| 8 | u32 | `ordinal` |
| 12 | u32 | `frameIndex` of the frame containing the end tick |
| 16 | i64 | `startTick` |
| 24 | i64 | `endTick`. Equal to `startTick` for a marker |
| 32 | u32 | `spanId`, unique within the capture, 0 for none |
| 36 | u32 | `parentId`, 0 for none. May name a record written later |
| 40 | u32 | `addr` |
| 44 | u32 | `arg` |

Ticks are a producer's frame-relative timestamp plus the frame's `startTick`. The type is signed so that the conversion can be checked, but every stored tick lies in the capture range, defined next.

### Capture range and frame assignment

- The capture range is `[0, captureEnd]`, where `captureEnd` is `startTick + lengthCycles` of the last descriptor. With no descriptor it is 0.
- Frame n owns the half-open range `[startTick_n, startTick_n + lengthCycles_n)`. A tick exactly on a boundary between two frames belongs to the later one. The single exception is `captureEnd`, which belongs to the last descriptor, so no record refers to a descriptor that does not exist.
- `frameIndex` is the frame that owns `endTick` under that rule. A marker uses the same rule. With no descriptor `frameIndex` is `0xFFFFFFFF`.
- A span is never split at an interior frame boundary. One record covers it, whatever number of frames it crosses.
- A span already open when recording starts is written with `startTick` 0 and flag 1. A span still open at seal is written with `endTick` equal to `captureEnd`, flag 2 and its end reason 0.
- A CPU's clock can be past a frame boundary when the frame closes, because its last step overshot. At an interior boundary nothing is done: the step's time is in the next frame. At `captureEnd` the interval in progress is clipped to `captureEnd` with flag 2, and the overshoot is reported in the header as `cpuCarryOut`. At the start, a CPU whose clock is already past 0 at arming spent that time on a step begun before the capture. It is reported as `cpuCarryIn`, and that CPU's first observed transition cannot be earlier than it.
- A transition reported with a timestamp past `captureEnd` is clipped to `captureEnd` with flag 2. Device events cannot be, since the final `ForceEventUpdates` runs them at the boundary, but a CPU hook inside an overshooting step can.

`precision` values: 0 exact, 1 exact as emulated (VDP1 and DSP completion), 2 scheduler-observed, 3 inferred, 4 unknown.

`flags`: 1 open at capture start (start is the capture start, precision unknown), 2 closed by capture end, 4 closed by reset or load, 8 closed for lack of space, 16 marker, 32 exception handler (function spans), 64 closed by loss of observation.

Extensions follow the base record directly and fill `extUnits * 8` bytes. Each is `u16 type, u16 length`, then `length` payload bytes, then zero bytes up to the next multiple of 8 counted from the extension's first byte. `length` excludes the 4-byte envelope and the padding. A record carries at most one extension of each type, in ascending type order. A reader skips types it does not know, and reads only the payload fields it knows when `length` is larger than expected. The record byte budget counts extensions. Payload layouts are in section 8.

## 8. Record kinds

| Kind | Name | Span or marker | `addr` | `arg` | Extension |
|---|---|---|---|---|---|
| 1 | CpuState | span | fetch pointer (`GSREG_RPC`) when the state was entered. The decode-stage PC is not maintained in the fast loop | state, below | none |
| 2 | ExceptionEntry | marker | handler PC | vector number | 1, required |
| 3 | ExceptionReturn | marker, precision inferred | popped PC | SP before the pop | none |
| 4 | Function | span | entry address | call-site PC, 0 for an unknown root | none |
| 5 | FunctionGap | span | 0 | reason, below | none |
| 6 | Vdp1Draw | span, `spanId` is the draw id | 0 | packed, below | 2, required |
| 7 | FramebufferSwap | marker | 0 | bank now displayed, 0 or 1. `parentId` is the draw shown, 0 when unknown | none |
| 8 | VBlank | marker | 0 | 1 in, 0 out | none |
| 9 | ScuDma | span, or a marker when rejected | source address | bytes requested | 3, required |
| 10 | ScuDsp | span, or a marker for a single step | DSP PC at start | packed, below | 4, required |
| 11 | Sh2Dmac | span, end precision by end reason, below | source address | bytes to move at the start, below | 3, required |
| 12 | InterruptLine | marker | 0 | packed, below | none |
| 13 to 16 | Reserved: MemoryAccess, Trigger, CounterSample, Vdp1Command | | | | opaque until built |

Unused bits of a packed `arg` are 0. A writer must set them to 0 and a reader must ignore them.

### `arg` encodings

| Kind | Bits | Field |
|---|---|---|
| CpuState | 0 to 7 | 1 sleep, 2 standby, 3 bus stall or external halt, 4 powered off |
| FunctionGap | 0 to 7 | 1 foreign callback owner, 2 stack depth exceeded, 3 ownership lost (exception, reset, missing records) |
| Vdp1Draw | 0 to 7 | end reason: 1 END command, 2 ENDR write, 3 invalid command, 4 restarted, 5 swap abort, 6 reset or load, 0 still open at seal |
| | 8 to 15 | start cause: 1 PTMR write, 2 frame-buffer swap, 0 unknown (open at capture start) |
| | 16 to 23 | frame buffer bank drawn to, 0 or 1 |
| ScuDsp | 0 to 7 | start cause: 1 control register, 2 resume from pause, 3 single step, 0 unknown |
| | 8 to 15 | stop reason: 1 END or ENDI, 2 control register, 3 pause, 4 reset or load, 0 still open at seal |
| InterruptLine | 0 to 7 | source: on track 15 the bit position `CheckDoMasterInt` selected in the SCU pending word, 0 to 31 (16 and up are external). On track 23 always `0xFF`, no source |
| | 8 to 11 | new level on the CPU's IRL input, 0 to 15 |
| | 12 | 1 when the new level is non-zero |
| | 16 to 19 | previous level |
| | 20 | track 23 only: HBlank input |
| | 21 | track 23 only: VBlank input |

The two interrupt-line tracks come from different code and mean different things.

- Track 15, master delivery. One marker each time `CheckDoMasterInt` selects a pending source and raises the master's level. It only runs with the level at 0, so the previous level is always 0 and bit 12 is always 1. The level dropping back when the CPU acknowledges is not a record; acceptance is the ExceptionEntry on the master's interrupt track.
- Track 23, slave line. `SCU_SetHBVB` sets the slave's level directly from blanking state, `((VB | HB) << 1) | (VB << 2)`, with no SCU source bit involved: 2 for HBlank alone, 6 in VBlank, 0 for neither. One marker is written only when the level changes, including a change between two non-zero levels (2 to 6 entering VBlank during HBlank, 6 to 2 leaving it), which is a single marker carrying both levels. A call that leaves the level unchanged writes nothing.

A DSP single step (control bit 17) is a ScuDsp record with the marker flag: start and end are the bus time of the write, start cause 3, stop reason 0, and the type 4 extension carries 0. The DSP is not running during a step, so it is never a span.

An Sh2Dmac span starts at the bus time of the write that made the channel runnable (start cause 3, exact). It ends when the run condition falls, for any reason. End reason 6 (a control write cleared DE or DME) ends at the bus time of that write, exact. End reason 4 on a capture that goes on is a reset or power-off of that CPU alone: both of its channels end at the CPU clock of the reset, exact, each closed once, and the other CPU's records are unaffected. End reasons 1, 7 and 8 (count reached zero, NMI, address error) end at the DMAC's own clock at the recalc, with end precision scheduler-observed; no bound on that clock against bus time is stated. Every end is written as the later of its clock and the start. NMI and address error end both channels' spans. A later rising edge is a new record with the next generation.

An Sh2Dmac record's `arg` is in bytes: the TCR value at the rising edge, with 0 read as 0x1000000, times the unit size CHCR selects (TS 0 one byte, 1 two, 2 four, and 3 also four, since the 16-byte mode counts longwords). For a record that follows a control-write end it is therefore the amount still to move, not the amount first programmed, which is the `arg` of the channel's earlier record. No field is read from SAR, DAR or TCR at an end, because the emulator caches them inside a transfer.

A ScuDma record is one descriptor. Each indirect descriptor is closed at its own boundary, before the next one starts, so within a level the order is always end, then start. A record with end reason 3 ends at the bus time of the CPU access that forced it, exact, and the level's `FinishTime` is not used for it; when that descriptor was not the chain's last, the next record starts at the same time. A descriptor is closed exactly once.

### Extension payloads

All fields are required. `length` is the payload size shown.

Type 1, exception context, `length` 12, 2 units:

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | saved PC pushed on the stack |
| 4 | u32 | SP after the push |
| 8 | u32 | SR pushed on the stack |

Type 2, VDP1 work, `length` 12, 2 units:

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | commands fetched during the draw |
| 4 | u64 | command-work cycles debited during the draw |

Type 3, DMA detail, `length` 16, 3 units:

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | destination address |
| 4 | u8 | route: high nibble source bus, low nibble destination bus. 0 unknown, 1 A-bus, 2 B-bus, 3 CPU bus. 0 for Sh2Dmac |
| 5 | u8 | start cause: 1 enable write, 2 interrupt factor (start precision scheduler-observed), 3 run condition met (Sh2Dmac), 0 unknown |
| 6 | u8 | end reason: 1 complete, 2 forced stop (SCU register 0x60), 3 forced early completion, 4 reset or load, 5 rejected, 6 disabled by a control write (Sh2Dmac), 7 NMI (Sh2Dmac), 8 address error (Sh2Dmac), 0 still open at seal |
| 7 | u8 | channel: SCU level 0 to 2, or on-chip channel 0 or 1 |
| 8 | u32 | descriptor generation, increasing per channel within the capture |
| 12 | u32 | flags: 1 indirect descriptor |

Type 4, DSP work, `length` 8, 2 units:

| Offset | Type | Field |
|---|---|---|
| 0 | u64 | instruction-work cycles debited during the run |

Worked example, a type 2 extension for 2 commands and 772 work cycles, 16 bytes:

```
02 00  0C 00  02 00 00 00  04 03 00 00 00 00 00 00
```

Hardware mode never writes a handler span. The client draws one from an ExceptionEntry and the ExceptionReturn it pairs with by PC and SP, and labels its end as before the delay slot. In Hardware + functions mode the handler is a Function span with the exception-handler flag and an exact end, and the ExceptionReturn marker is not written for a return the function stack matched to that span. An unmatched `rte` still writes the marker in both modes.

### Function depth overflow

The function stack holds 256 open spans per CPU, the same ceiling as the exporter's `SE_CALLSTACK_CAP`. A call that would exceed it does not push. Every open Function span on that CPU is closed at that tick with flag 64, and a FunctionGap with reason 2 opens. The gap ends at the next observed call, which starts a new stack from an unknown root.

## 9. Limits

| Limit | Value | Status |
|---|---|---|
| Record bytes | 64 MiB default and ceiling | Provisional. Consistent with the measured subset; final sizing open |
| Frames | 60 default in both modes, 3600 ceiling | Provisional, as above |
| Frame descriptors | 64 bytes each, outside the record budget | Fixed |
| Control reserve | Sized from the largest encoded record of each kind: 512 Function spans (256 x 2 CPUs) x 48 bytes, plus 16 other open spans x 72 bytes (48 base and a 3-unit extension) = 25,728 bytes, outside the record budget | Fixed with the kinds above |
| Chunk | 1 MiB | Fixed |
| Client allocation | Blob plus indices at most 4x the blob | Provisional |

## 10. Tests owed with the implementation

- Size and offset checks for every table here, in C and in C++, plus a round trip through explicit serialization.
- Pinned wire bytes for one record of every implemented kind with its extension, including the worked example in section 8.
- Frame assignment: a one-frame capture that ends with a CPU asleep (one CpuState record, `endTick` equal to `captureEnd`, `frameIndex` 0, flag 2); a marker exactly on an interior boundary (owned by the later frame); a marker exactly at `captureEnd` (owned by the last frame); a slave step overshooting the final boundary (clipped, `cpuCarryOut` set); a capture with zero frames.
- Slave interrupt line: HBlank alone (0 to 2), VBlank (to 6), a non-zero to non-zero change (one marker, both levels), clear (to 0), and an unchanged level (no marker). Every slave marker has source `0xFF`.
- Function depth 257 closes the stack with flag 64 and opens a gap; the next call reseeds.
- A blob with an unknown kind, an unknown extension and a larger `frameDescLen` parses, and the unknown parts are skipped.
- Sh2Dmac `arg` for each transfer size, for TCR 0, and for a re-enabled channel; end precision exact for reasons 4 and 6 and scheduler-observed for 1, 7 and 8.
- A DMA producer whose second record ends before its first (the two-channel DMAOR case above, and a CPU reset close after a DMAC-clock completion) passes the reader; the same pair in any other producer is rejected.
- Each row of the lifecycle table, including Begin against an unacknowledged generation.
- A Read at every boundary: offset 0, last byte, past the end, before Ready, wrong capture.
- A v27 client that never sends `TLN` receives byte-identical replies.

## Decided in review

1. Function depth is 256 per CPU, matching `SE_CALLSTACK_CAP`. Overflow behaviour is in section 8.
2. Interrupt-line markers are in the first version on their own tracks (15 and 23), selectable through `trackMask`. Whether they are in the default mask is decided by the event-rate measurement. The master delivery stream and the slave IRL stream are different paths and are measured separately; the V1 guest's 13,500 per frame is a slave exception count, not a master delivery rate.
3. `runId` and `patchId` are added in step 1, with 0 reserved for unknown.
