# Timeline profiler

Inspected revision: the change that introduced the recorder core (step 1 of
[ProfilerTimelinePlan.md](../../ProfilerTimelinePlan.md)), on top of `de39a061bc006868283b65cc3b5d21011cf30171`.
Everything below is verified from source and from the tests listed in "Testing". The wire contract is
[ProfilerTimelineSchema.md](../../ProfilerTimelineSchema.md) (frozen); the timing rules each producer must
follow are in [ProfilerTimelineStep0.md](../../ProfilerTimelineStep0.md).

## Status

Built: the wire layouts and the emulator-side recorder. Not built: the emulator hooks that feed it (step 2),
the `TLN` verb, capability bits and driver (step 3), the front-end model and view (step 4), function
capture from the flow callbacks (step 5). Nothing calls the recorder outside its test, `apply.py` does not
copy its files into the emulator, and no server advertises `SE_LIVE_CAP_TIMELINE`.

## Purpose and responsibilities

A timeline capture records a fixed number of display frames as spans and markers on per-device tracks
(CPU state, interrupts, functions, VDP1, SCU DMA, SCU DSP, on-chip DMAC, display), then seals them into one
immutable blob that a client downloads in chunks. It is single-owner and bounded: it stops at the frame
count, at a byte budget, on a state load or whole-machine reset, or when asked.

The recorder owns the capture state machine, the record byte budget and control reserve, frame descriptors
and frame assignment, per-producer ordinals, the open-span slots and function stacks, and the sealed blob
with its checksum. It does not decide what a device event means or which clock it is on: producers pass a
frame-relative timestamp and a precision.

## Source locations, types and entry points

| Responsibility | Source and important symbols |
|---|---|
| Layouts, constants and explicit little-endian serialization (one definition for emulator, server, driver and front end) | [SeTimeline.h](../../../Integration/Common/SeTimeline.h): `SeTlHeader`, `SeTlFrameDesc`, `SeTlRecord`, `SeTlStatus`, `SeTlChunkHeader`, `SeTlRequest` and their `SeTlWrite*`/`SeTlRead*`; `SeTlExt*`, `SeTlExtFind`; `SeTlDmacBytes`; `SeTlCrc32`; `SE_TL_*` |
| Reserved capability bits | [SeLiveProtocol.h](../../../Integration/Common/SeLiveProtocol.h): `SE_LIVE_CAP_TIMELINE`, `SE_LIVE_CAP_TIMELINE_FUNCTIONS` (defined, not advertised) |
| Control half (any thread) | [se_timeline_capture.c](../../../Integration/Mednafen/se_timeline_capture.c): `SeTlBegin`, `SeTlStop`, `SeTlCancel`, `SeTlRelease`, `SeTlGetStatus`, `SeTlRead`, `SeTlDisconnect` |
| Frame lifecycle (emulate thread) | `SeTlEmuFrameBegin`, `SeTlEmuFrameClose`, `SeTlEmuMachineReset`, `SeTlEmuStateLoaded`, `SeTlEmuHaltGate` |
| Recording (emulate thread) | `SeTlActive`, `SeTlTrackMask`; `SeTlMarker`; `SeTlSlotOpen`, `SeTlSlotOpenAtStart`, `SeTlSlotSetExt`, `SeTlSlotSetArg`, `SeTlSlotClose`; `SeTlFuncCall`, `SeTlFuncReturn`, `SeTlFuncLost` |
| Set-up | `SeTlSetLock`, `SeTlSetSupport`, `SeTlSetIdentity`, `SeTlSetCallbacks` |

## Control and data flow

1. A connection calls `SeTlBegin`. The request is validated, a capture id is taken and the state becomes
   Armed. Any other Begin is Busy until the capture is gone.
2. At the next `SeTlEmuFrameBegin` the emulate thread allocates storage (header, one descriptor slot per
   requested frame plus one for a partial frame, the record budget, the control reserve), sets `SeTlActive`,
   moves to Recording and calls the seed callback so producers can open the spans already in progress.
3. Producers append. A marker is written at once. A span is opened in a slot or pushed on a function stack
   and written once, when it closes, so buffer order is append order and a parent may follow its children.
4. `SeTlEmuFrameClose` writes the frame's descriptor, reassigns records whose end reached the frame end to
   the next frame, and publishes the frame and byte counts. At the requested count, or after Stop, it seals.
5. Sealing closes every open function span and slot at the capture end from the control reserve, moves the
   records down to sit after the descriptors actually used, writes the header and checksum, and publishes
   the blob. The state is Ready and `SeTlRead` serves it until Release, Cancel or the owner's disconnect.
6. Release, Cancel and disconnect only move the state to Cancelling. The emulate thread frees the storage
   and returns to Idle at its next frame boundary or halt gate; until then a Begin is Busy with the retry flag.

## State ownership and threading

Only the emulate thread writes recorder storage, and only it moves the state out of Armed, Recording and
Finalizing or frees the buffer. The control half posts requests and reads published values under the lock
given to `SeTlSetLock` (none in the tests; the export server will pass its own). No recording path takes the
lock. A cancellation that arrives while the emulate thread is sealing wins: the result is never published.

A capture id names a generation. Every op but Begin and Status carries one and is answered WrongCapture for
any other, so a late request from a previous owner cannot touch the next capture. Each connection's last
request id and result are remembered, and a repeated request id returns the first result with no effect.

## Invariants and constraints

- The record budget counts extensions. A normal append that does not fit seals the capture with BufferFull
  from inside the call; the frame in progress becomes a partial descriptor as long as what was recorded.
- The control reserve (`SE_TL_CONTROL_RESERVE`, 25,728 bytes) is outside the budget and is used only by the
  closes made at seal: 256 function spans per CPU and 16 slots.
- Ticks are the frame's start tick plus the producer's frame-relative time. A tick before 0 is held at 0.
  A span's end is never before its start.
- A record's frame is the one owning its end tick; a tick on an interior boundary belongs to the later
  frame and the capture end to the last. A record reaching past the capture end is clipped and flagged.
- A slot opened while still open writes the earlier span as closed by loss of observation.
- Function depth is 256 per CPU. The 257th call closes the stack as lost and opens a FunctionGap, which the
  next call ends.
- End ticks are not ordered within the DMA producers. The recorder never reorders or alters a tick to hide it.

## Testing

`SaturnExplorerTimelineRecorderTests` ([TimelineRecorderTests.c](../../../Integration/tests/TimelineRecorderTests.c),
[TimelineHeaderCxx.cpp](../../../Integration/tests/TimelineHeaderCxx.cpp)): every layout pinned byte by byte in C
and compared with a record written by a C++14 unit; the schema's worked extension example; exact N-frame
capture and the descriptor chain; frame assignment at an interior boundary, at the capture end and for a
lagging clock; a span open before and after the capture; an overshooting CPU step; the byte budget; function
nesting, depth overflow and loss; state load, machine reset and Stop in each state; every row of the
lifecycle table; Read at each boundary. A small reader in the test checks every sealed blob against the
schema's rules, including that a DMA producer may end out of order and no other may.

`component/timeline_spike_harness.cpp` (through `check_component.py`, needs a Mednafen checkout) pins the
clocks the step 2 hooks must use.

## Coverage limits

- No real producer exists, so nothing here measures encoded bytes per frame for a real scene; the 60-frame
  and 64 MiB defaults stay provisional until step 2.
- The two-thread behaviour is covered only as interleavings a single thread can produce, including a
  cancellation injected while the recorder is sealing. No test runs the two halves on real threads.
- The checksum is computed over the whole blob on the emulate thread at seal; its cost on a full 64 MiB
  capture has not been measured.
- The front end's reader does not exist yet; the test's reader is the only one.
