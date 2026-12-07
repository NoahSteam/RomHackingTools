# Timeline profiler: capture lifecycle, record schema and wire encoding

Draft for review, the "freeze" item of step 0 in [ProfilerTimelinePlan.md](ProfilerTimelinePlan.md). Nothing here is implemented. It becomes the frozen contract once reviewed, and the constants move into `Integration/Common/SeTimeline.h` and `SeLiveProtocol.h` in step 1. Timing rules come from [ProfilerTimelineStep0.md](ProfilerTimelineStep0.md).

Two things are deliberately not final. The limits marked provisional wait on the event-rate measurement. The reserved trigger and memory-overlay fields have their layout fixed here and their behaviour defined when they are built.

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

then `length` bytes of the capture blob. A failed Read has `length` 0. Reads are repeatable and may be issued in any order. Integrity is checked once, by the blob's own checksum, after the last chunk. The client interleaves Reads with ordinary polls.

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
| 15 | SCU interrupt delivery | 15 | SCU interrupt line |
| 16, 17 | Reserved: memory access, master and slave | 16, 17 | |
| 18 | Reserved: counter samples | 18 | |
| 19 to 21 | Reserved: 68000, SCSP, CD block | 19 to 21 | |
| 22 | Reserved: trigger | 22 | |

Within one producer, ordinals increase by one per record in append order and end ticks do not decrease. Nothing is promised across producers.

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
| 64 | u64 | `runId`, the emulator run identity |
| 72 | u32 | `timelineId` at arming |
| 76 | u32 | `patchId`, identifies the `apply.py` hook set |
| 80 | u8 | `triggerKind` |
| 81 | u8[3] | 0 |
| 84 | u32 | `triggerFrameIndex`, `0xFFFFFFFF` when there is none |
| 88 | i64 | `triggerTick` |
| 96 | u32 | `crc32` (IEEE) of the whole blob with this field as 0 |
| 100 | u8[28] | 0 |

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

Ticks are signed: a producer's frame-relative timestamp plus the frame's `startTick`. A CPU may carry a negative remainder into frame 0, and a seeded span has no known start.

`precision` values: 0 exact, 1 exact as emulated (VDP1 and DSP completion), 2 scheduler-observed, 3 inferred, 4 unknown.

`flags`: 1 open at capture start (start is the capture start, precision unknown), 2 closed by capture end, 4 closed by reset or load, 8 closed for lack of space, 16 marker, 32 exception handler (function spans).

Extensions follow the base record directly and fill `extUnits * 8` bytes. Each is `u16 type, u16 length` and then `length` bytes, padded to 8. A reader skips types it does not know. The record byte budget counts them.

## 8. Record kinds

| Kind | Name | Span or marker | `addr` | `arg` | Extensions |
|---|---|---|---|---|---|
| 1 | CpuState | span | PC at entry | 1 sleep, 2 standby, 3 bus stall, 4 powered off | |
| 2 | ExceptionEntry | marker | handler PC | vector | 1: saved PC, SP, SR |
| 3 | ExceptionReturn | marker, end precision inferred | popped PC | SP before the pop | |
| 4 | Function | span | entry address | call-site PC | |
| 5 | FunctionGap | span | 0 | 1 foreign callback, 2 stack overflow, 3 lost ownership | |
| 6 | Vdp1Draw | span, `spanId` is the draw id | 0 | low byte end reason, next byte start cause, next byte bank | 2: command count, work cycles |
| 7 | FramebufferSwap | marker | 0 | bank now displayed. `parentId` is the draw shown, when known | |
| 8 | VBlank | marker | 0 | 1 in, 0 out | |
| 9 | ScuDma | span | source | bytes requested | 3: destination, route, start cause, end reason, descriptor generation |
| 10 | ScuDsp | span | start PC | low byte start cause, next byte stop reason | 4: instruction-work cycles |
| 11 | Sh2Dmac | span | source | bytes requested | 3, with the channel |
| 12 | ScuInterrupt | marker | 0 | source number and level | |
| 13 | Reserved: MemoryAccess | marker | address | size and direction | 5: PC |
| 14 | Reserved: Trigger | marker | | kind | |
| 15 | Reserved: CounterSample | marker | | counter id | 6: value |
| 16 | Reserved: Vdp1Command | span | command address | work cycles | |

End reasons. Vdp1Draw: 1 END command, 2 ENDR write, 3 invalid command, 4 restarted, 5 swap abort, 6 reset or load. ScuDma: 1 complete, 2 forced stop (register 0x60), 3 forced early completion, 4 reset or load, 5 rejected (a marker). ScuDsp stop: 1 END or ENDI, 2 control register, 3 pause, 4 reset or load.

Start causes. Vdp1Draw: 1 PTMR write, 2 frame-buffer swap. ScuDma: 1 enable write, 2 interrupt factor (start precision scheduler-observed). ScuDsp: 1 control register, 2 resume, 3 single step.

Hardware mode never writes a handler span. The client draws one from an ExceptionEntry and the ExceptionReturn it pairs with by PC and SP, and labels its end as before the delay slot. In Hardware + functions mode the handler is a Function span with the exception-handler flag and an exact end.

## 9. Limits

| Limit | Value | Status |
|---|---|---|
| Record bytes | 64 MiB default and ceiling | Provisional, waits on event rates |
| Frames | 60 default, 3600 ceiling | Provisional |
| Frame descriptors | 64 bytes each, outside the record budget | Fixed |
| Control reserve | 48 bytes x (256 function depth x 2 CPUs + 16 device spans) = 25,344 bytes, outside the record budget | Depth provisional |
| Chunk | 1 MiB | Fixed |
| Client allocation | Blob plus indices at most 4x the blob | Provisional |

## 10. Tests owed with the implementation

- Size and offset checks for every table here, in C and in C++, plus a round trip through explicit serialization.
- A blob with an unknown kind, an unknown extension and a larger `frameDescLen` parses, and the unknown parts are skipped.
- Each row of the lifecycle table, including Begin against an unacknowledged generation.
- A Read at every boundary: offset 0, last byte, past the end, before Ready, wrong capture.
- A v27 client that never sends `TLN` receives byte-identical replies.

## Open questions for review

1. Is 256 the right function-depth ceiling for the control reserve? The existing call-stack block carries 64 frames.
2. Should `ScuInterrupt` be in the first version? It is one marker per delivery and the V1 guest reaches about 13,500 slave interrupts in a frame.
3. `runId` and `patchId` do not exist yet. Either they are added in step 1 or the fields stay 0.
