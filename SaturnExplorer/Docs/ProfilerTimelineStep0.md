# Timeline profiler step 0: clock and event semantics

Results of step 0 of [ProfilerTimelinePlan.md](ProfilerTimelinePlan.md). Step 0 is complete. Two checks that need the recorder itself moved to later steps and are listed under "Carried forward".

Baseline: repository `e7e5d24`, pinned Mednafen `783518d9f596fe2d363bd5c3904f9a02ec39c897` (1.32.1).

## Status

| Step 0 item | State |
|---|---|
| Producer clock audit: SH-2, VDP1, SCU DMA, SCU DSP, frame rebase | Done for the cases below, by component tests on the real patched source |
| VDP1 completion precision | Done. The uncertainty band in the plan is replaced by an exact rule |
| Rebase clamp rules | Done. The plan's concern is narrower than stated, see "Frame rebase" |
| RTE and its delay slot | Done. Decided: no completion hook |
| Terminations with no hook today | Listed. Each needs a new timeline fence |
| SH-2 on-chip DMAC interval timing | Done, see "Remaining device cases" |
| DSP single step, END with a pending program-RAM DMA, SCU forced early DMA completion | Done, see "Remaining device cases" |
| Capture containing a clock or video-mode boundary | Observed on a whole machine, see "Event rates". Not yet a timeline capture, since there is no recorder |
| Per-frame event rates, and the defaults that depend on them | Measured for the streams that can be counted today, see "Event rates". 60 frames and 64 MiB stay provisional until the recorder can sum encoded bytes |
| Record schema, field offsets and protocol encoding frozen | Frozen in [ProfilerTimelineSchema.md](ProfilerTimelineSchema.md). Limits stay provisional |
| Trigger and memory-overlay reservations (plan section 11) | Reserved in the schema draft |

## Method

`Integration/Mednafen/component/timeline_spike_harness.cpp` includes the patched `vdp1.cpp` and `ss.cpp` themselves, as the existing component harnesses do. A third program links the emulator's own `scu_dsp_*.cpp` so that real DSP programs run. It adds no hook. The hardware-event hooks `apply.py` already injects are used as observation points: when one fires, the harness reads the producer's own clock from the emulator's state (`VDP1::lastts`, `VDP1::CycleCounter`, `CPU[n].timestamp`, `SH7095_mem_timestamp`, `SCU_DMA_TimeCounter`, each level's `FinishTime`, `DSP.LastTS`, `DSP.CycleCounter`). Every figure in the tables below is an assertion in that file.

Run it with a pinned checkout that has been through `./configure` (the harnesses need `include/config.h`):

```
python3 Integration/Mednafen/check_component.py <mednafen root> <scratch dir> --only tl_vdp1 --only tl_sh2 --only tl_dsp
```

It is also the CTest `SaturnExplorerMednafenTimelineSpike`, skipped when there is no checkout. All three programs pass at the baseline above (Linux, g++ 13).

Limits of the method. The devices around each unit are stubbed, so these are statements about one unit's arithmetic, driven the way the scheduler drives it. Nothing here ran a whole machine, a BIOS or a game. Where a statement comes from reading the source and is not asserted by the harness, it is marked "read, not tested".

## Timing table

"Hook" means the existing hardware-event site. "Exact" means equal to the emulator's own modelled time for that transition, not to real hardware.

| Transition | Clock to record | Relation to the hook call | Precision |
|---|---|---|---|
| SH-2 exception entry, master | `CPU[0].timestamp` at the hook | Inside the step. In the test the step ran 5000 to 5020 and the hook saw 5006 | Exact |
| SH-2 exception entry, slave | `CPU[1].timestamp` at the hook | Inside the slave's own step (9000 to 9025, hook at 9006) | Exact |
| SH-2 sleep step | `timestamp` before and after the 3-cycle add | 100 consecutive idle steps advanced the clock by exactly 300, each by 3, with no gap | Exact, and adjacent steps coalesce |
| RTE | `timestamp` at an RTE-op site | The slot instruction runs in the next dispatch. RTE cost 17 cycles, a register-only slot 1 | Exact for the marker. Precedes the handler's true end by the slot |
| VDP1 draw start, PTMR write | `VDP1::lastts` at the hook | Equal to `SH7095_mem_timestamp`, the bus time of the write | Exact |
| VDP1 draw start, frame-buffer swap | The `event_timestamp` argument of `SetHBVB` | `lastts` at the hook is the previous `Update`, 69,900 cycles early in the test | Exact, but only from the event argument |
| VDP1 frame-buffer swap | The same `event_timestamp` | As above | Exact, from the event argument |
| VDP1 draw end, END command | `VDP1::lastts` at the hook | Equal to the timestamp of the `Update` in which it ended | Exact as emulated completion, see below |
| SCU DMA start, enable write | `SCU_DMA_TimeCounter` at the hook | Equal to `SH7095_mem_timestamp` | Exact |
| SCU DMA start, interrupt factor | `SH7095_mem_timestamp` at the hook | `SCU_DMA_TimeCounter` is the last update, 50 cycles behind in the test and at most one DMA granule (127) behind | Scheduler-observed, within 127 cycles plus one instruction |
| SCU DMA end | The level's `FinishTime` at the hook | The hook fires in the update called at exactly `FinishTime` | Exact |
| SCU DSP start, stop, pause, resume by the control register | `DSP.LastTS` after the write's own update | Equal to the bus time of the write | Exact |
| SCU DSP END instruction | `DSP.LastTS` when `SCU_UpdateDSP` finds it stopped | Equal to the timestamp of that update | Exact as emulated stop, see below |

### The log stamps the wrong clock for slave events

The existing Hardware Events log stamps every record with the master's timestamp. With the master at 5000 and the slave at 9006, a slave exception was logged at 5000. The size of that gap in the test is an artefact of how the test set the two clocks. The point is the direction: inside a run slice the slave's clock differs from the master's, and the timeline must read the clock of the CPU that took the exception. This confirms the plan's reason for not reusing the log's records.

## VDP1 completion

The plan called for a draw interval drawn with scheduler uncertainty until a better reconstruction was derived and tested. This is that reconstruction.

`StartDrawing` seeds a 263-cycle budget. `Update(ts)` adds the elapsed cycles, caps the budget at 263, and runs commands until the budget is spent. Work is therefore done in bursts ahead of the clock. Two different times can be called "the end":

- **Emulated completion**, `T_end`: `lastts` when the END hook fires. This is when the emulated machine sets the end bit and raises the draw-end interrupt, so it is what the guest program observes and what decides whether a draw finished before a swap.
- **Work-model end**, `t0 + W`: the start time plus every cycle debited for the draw.

They are related exactly, by conservation of the budget. With `c_end` the budget left when END is processed:

```
t0 + W  =  T_end + (263 - c_end) - L - H - S
```

| Term | Meaning | Reported today |
|---|---|---|
| `W` | Command-work cycles debited | Yes, the work counter |
| `L` | Budget discarded at the 263 cap for time elapsed after `t0` | No |
| `H` | Positive budget discarded by an update while a C-bus to VDP1 DMA holds VDP1 (`SCU_CheckVDP1HaltKludge`) | Yes, the DMA-discarded counter |
| `S` | Budget debited by `Write_CheckDrawSlowdown` and `Read_CheckDrawSlowdown` when the CPU touches VDP1 during a draw. Only with the per-game slowdown hack flag | No |

The relation does not apply in instant-draw mode (`HORRIBLEHACK_VDP1INSTANT`), which replaces the budget outright instead of keeping a balance. That mode is not covered by the spike beyond the existing counter test.

`L` excludes credit for time before the start. This matters for a swap-driven start: `SetHBVB` calls `StartDrawing` and then `Update(event)` while `lastts` is still stale, so that first update adds the pre-start interval (69,900 cycles in the test) to the fresh seed and discards all of it. Counting that discard would put the right-hand side 69,900 short. With `t0` the event timestamp and the pre-start discard excluded, the relation holds for a swap start too (70,432 on both sides in the test).

A held update shows why the terms matter. Two sprites started at 5000 with one update held by a DMA finished 263 cycles later than without the hold, and the sum without `H` overshot `t0 + W` (5848) by exactly 263. Two CPU accesses with the slowdown flag set debited 25 and 20 cycles that the work counter never saw, and the sum without `S` overshot by exactly 45. So an elapsed draw includes DMA waiting and access slowdown, while command work excludes both.

The harness asserts this for an END-only table, for a swap-driven start, for a held update, for CPU-access slowdown, for two sprites with every update on time, for the same table with every update 50 cycles late, and for a draw that crosses a frame rebase. `c_end` was always in 1..247, as the code requires (the 16-cycle fetch debit yields first when the budget runs out).

Consequences:

- With no hold and no slowdown, emulated completion leads the work-model end by `263 - c_end - L`, between 16 and 262 cycles when no budget is lost. Cap loss, a hold or slowdown moves emulated completion later by `L + H + S`, without limit: an END-only list started at 5000 whose first update comes at 10000 completes at 10000 while `t0 + W` is 5016. In the two-sprite test the lead was 15 on-time (one cycle lost at the first update) and 221 with late updates.
- The lead depends on scheduling, not on the draw. The late-update run finished 206 cycles sooner than the on-time one, because the on-time run reached a budget of exactly 0 and waited a whole quantum.

**Decision.** The timeline draws a VDP1 span from the start clock to emulated completion and labels it exact (emulated). That is the time the guest can observe, and it is the quantity the question "did the draw finish before the swap" is about. Command-work cycles stay a span detail, as the plan already says. The work-model end is not drawn. If it is ever wanted, the producer needs `c_end` (available at the END site), `H` (counted today), and `L` and `S`, which no hook reports today.

## SCU DSP

The DSP has no hook today, so these were read from its state after each call.

- A start by the control register runs the DSP's update at the bus time first, so `DSP.LastTS` is the bus time. Pause, resume and execute-stop behave the same way.
- An idle DSP keeps accruing budget up to the 64-cycle cap, so a start after any idle stretch begins with a full quantum. The event is scheduled half a quantum (32 cycles) after the write.
- END is noticed inside `SCU_UpdateDSP`, in the update that dispatched it. Ten NOPs and END, started at 40000, stopped in the update at 40032.
- The same relation as VDP1 holds with a 64-cycle quantum: `t0 + W = T_end + (seed - c_end) - L`. Here the work-model end was 40024, earlier than the emulated stop, because budget was lost at the cap.
- `W` was 24 cycles for the 11 instructions loaded: the loop counts dispatches, and the instruction after END is still dispatched.

**Decision.** As for VDP1: a DSP span runs from the start clock to the emulated stop and is labelled exact (emulated). Instruction-work cycles stay a span detail. The stop edge is observable in `SCU_UpdateDSP` after its loop, as the plan already proposes, with no fence in `scu_dsp_misc.cpp`.

The manual single-step bit and END with a pending program-RAM DMA are under "Remaining device cases".

## Frame rebase

The frame-close sequence is `ForceEventUpdates(end_ts)`, `SMPC_EndFrame`, `RebaseTS(end_ts)`, then each device's adjust.

| Clock | What the rebase does | Tested |
|---|---|---|
| `CPU[n].timestamp` | Shifts by `-end_ts`. Signed carry kept: master `end_ts - 2` became -2, slave `end_ts + 5` became 5. A powered-off slave keeps the disabled marker | Yes |
| `VDP1::lastts` | Shifts linearly. The budget is untouched. A draw open across the boundary reported one start and one end, and the completion relation held with the start expressed as a negative frame-relative time | Yes |
| `SCU_DMA_TimeCounter`, `SCU_DMA_RunUntil` | Shift linearly, never clamped | Yes |
| A level's `FinishTime` | Shifts only while the level is waiting to end (`Active < 0`). Otherwise it is left alone and is not meaningful | Yes |
| `DSP.LastTS` | Shifts, then clamped at 0 | Yes |
| SH-2 `DMA_Timestamp` and related | Shift, clamped at -1,000,000 | Yes |
| CD block and SMPC `lastts` | Set to 0 (`CDB_ResetTS`, `SMPC_ResetTS`) | Read, not tested |

**Correction to the plan.** Section 3 says a producer whose clock was clamped must not be converted by base addition, and asks for pre-rebase capture and clamp detection for every producer with an open interval. The clamps are narrower than that:

- `ForceEventUpdates(end_ts)` runs every scheduled event handler before the rebase (read, not tested: the harness calls the handler itself). The DSP event is scheduled whenever the DSP is running, including after a resume, and was still scheduled at the end of a frame of continuous running. A running DSP therefore reaches the rebase with `LastTS == end_ts`, which becomes exactly 0 with the budget untouched and the DSP still running. The clamp only moves a stale `LastTS` of an idle DSP, which has no open interval.
- The SH-2 clamp only acts on a value more than 1,000,000 cycles in the past, which is more than two frames stale. A value 300 cycles old shifted linearly.

So base addition is valid for every clock the timeline records at a transition. The rule that remains is simpler: a producer records its clock at the transition, and never recomputes an old transition's time from a clock read later. The plan's pre-rebase capture and clamp-detection requirement, and its verification case for it, can be dropped.

## RTE

Confirmed by execution: after the RTE dispatch the status register and stack pointer are restored and the slot instruction has not run. It runs in the next dispatch, and the first instruction at the return address in the one after.

In the test RTE cost 17 cycles and a register-only slot cost 1. A marker taken in the RTE op therefore precedes the true handler end by the slot's cost, which is one cycle for a register operation and more for a slot that touches memory.

**Decision.** Hardware mode keeps the RTE-observed marker, labelled as preceding the slot, and no completion hook is built. It would put a test on the instruction path to recover a difference that is normally a few cycles. Exact handler ends remain a Hardware + functions result, where the flow tracker already waits for the slot.

## Terminations with no hook

The existing sites do not report these. A timeline that pairs starts with ends needs a fence at each.

| Case | Observed |
|---|---|
| VDP1 draw ended by an ENDR write | Drawing stops, no draw-end event. A negative budget is clamped to 0. `lastts` is the bus time of the write |
| VDP1 draw ended by an invalid command (low nibble 0xC or above) | Drawing stops, no draw-end event |
| VDP1 draw restarted while active | No end event. The second start carries "previous draw still active" in its second argument, so the end can be derived from it |
| SCU DMA forced stop, register 0x60 | The level goes inactive, a start was reported, no end event |

The SCU's forced early completion is under "Remaining device cases". A whole-machine reset and a state load need no timing rule: both end the capture (MachineReset, StateLoad), and open spans are closed at the capture end with the reset-or-load flag. A reset or power-off of one CPU does not end the capture; its effect on that CPU's DMAC spans is under "Remaining device cases".

## Remaining device cases

Asserted by the same harness (`tl_sh2`, `tl_dsp`).

**SCU forced early DMA completion.** When the CPU accesses the A-bus or B-bus while an SCU DMA is active, `SCU_FromSH2_BusRW_DB` calls `ForceDMAFinish`, which runs the highest active level's current descriptor to its end with no time limit, inside the bus access.

- Direct transfer, or the final descriptor of an indirect chain: the existing end hook fires, but the level's `FinishTime` then holds where the transfer would have ended, not when it did. A 0xFFF-byte transfer started at 100000 and forced at 100010 had `FinishTime` 126624.
- Non-final indirect descriptor: no end event at all. `UpdateDMAInner` calls `NextIndirect`, which starts the next descriptor inside the same access, and the level stays active. A two-entry chain forced at 200010 produced a second start event at bus time 200010 and no end; a second access at 200020 then forced the final descriptor and produced the chain's one end event.

The same missing boundary exists without forcing: a non-final descriptor that completes naturally also goes straight to `NextIndirect`. So the timeline closes descriptors at the per-descriptor boundary, not at the level's end:

- A required site in `UpdateDMAInner`, before `NextIndirect`, closes the finished descriptor. The next descriptor's start comes after it, from the existing start site, so the order is always old end, then new start.
- The final descriptor is closed once, at the existing site in `SCU_DoDMAEnd`.
- `ForceDMAFinish` closes nothing itself. A required site there sets a forced context holding the bus time for the duration of the call. A close made while it is set uses that bus time, exact, with end reason forced early completion, and a start made while it is set uses the same time. Without it a non-final close uses `SCU_DMA_TimeCounter` and the final close uses the existing rule. One close per descriptor follows from this: there is no second close to suppress.

**SH-2 on-chip DMAC.** The interval is on the DMAC's own clock, `DMA_Timestamp`, and that clock is not bus time.

- The enabling write runs `DMA_Update(bus time)` first, which pulls an idle DMA clock up only to bus time minus 128. With the clock stale, a channel enabled at 30000 was seen at the recalc hook with `DMA_Timestamp` 29872. With the clock 10 cycles old it stayed at its own value.
- Transfers then run from that clock, so the first are stamped before the write that enabled them. Four longword transfers cost 20 cycles each and the finishing recalc saw `DMA_Timestamp` 29952, earlier than the enabling write and earlier than the 30032 the update was called for.
- No numeric bound is claimed for the end. The 128 above is an idle catch-up rule applied after the transfer loop; the spike did not establish a bound between the DMAC clock at an end and any reference clock.

The run condition is DMAOR `DME` set with `NMIF` and `AE` clear, and CHCR `DE` set with `TE` clear. It falls for five reasons, and only the first is a completion:

| Cause | Seen in the spike | End clock | End reason |
|---|---|---|---|
| Count reached zero (`TE` set) | 4 longwords, above | DMAC clock at the recalc, scheduler-observed | complete |
| Control write clears `DE` or `DME` | `DME` cleared at 50100 with 4090 of 4096 longwords left; `TE` clear; nothing moved while disabled | bus time of the write (the hook saw 50105: the write is charged a few cycles while a DMA is in progress), exact | disabled by a control write |
| NMI sets `NMIF` | `TE` clear, count untouched; `SetNMI` runs no `DMA_Update`, so `DMA_Timestamp` at the hook is the last update's value | DMAC clock at the recalc, scheduler-observed | NMI |
| Address error sets `AE` | Not run; read from `DMA_DoTransfer`, which recalcs inside the transfer | DMAC clock at the recalc, scheduler-observed | address error |
| Reset or power-off of this CPU alone | Reset at CPU time 60050 mid-transfer: one recalc, no channel runnable, `TE` clear, DMAOR cleared, count left where it stopped | the CPU's clock passed to the reset fence, exact | reset or load |

A local reset covers `Reset` however it is reached: a power-on or manual reset, the watchdog, and the slave being switched on or off through `SetActive`. The recalc it causes cannot be classified from DMAC state, since `TE` is clear and no guest write happened. `SeMednafenCpuReset` is called at the top of `Reset`, before the DMAC is cleared, so the timeline closes both channels of that CPU there and marks them not running. The recalc that follows then finds nothing open, which gives exactly one close per channel. The other CPU's spans and the capture are untouched. Step 2 owes a recorder test for this: reset and slave power-off mid-transfer, then a re-enable, with one close per channel and a new span after.

Every end is written as the later of its clock and the span's start. NMIF and AE are not per channel, so one edge ends both channels' spans.

Ends on two clocks are not ordered. A DMAOR write runs `DMA_Update(bus time)` before it changes `DME`, and that update can finish a transfer past the bus time. With channel 0 one longword from done, channel 1 still busy and the DMAC clock at 70099, clearing `DME` at 70100 first completed channel 0 at DMAC clock 70119 and then disabled channel 1 at bus time 70101: the later close has the earlier time. The same can happen between a completion and a reset close, and by the same reasoning between a natural and a forced SCU descriptor close (not run). Both times are kept as selected, so the DMA producers are exempt from the rule that end ticks do not decrease within a producer.

A later rising edge is a new span with the next generation, not a continuation: after `DME` was set again at 50200 the channel resumed from the remaining count, 4090. Its requested size is the count at that edge. `DMA_DoTransfer` caches SAR, DAR and TCR in locals, so at a falling edge inside a transfer the registers are stale: nothing in the record is read from them at an end.

**SCU DSP single step.** A control write with bit 17 runs one instruction, only when the DSP is neither executing nor paused. The DSP is never running: `IsRunning()` is false before and after, no event is scheduled, and `DSP.LastTS` is the bus time. The instruction is not counted in the scheduled instruction-work counter. Stepping through END changes nothing (the budget END subtracts to leave the loop is put back). With the execute bit in the same write the DSP starts and the step does nothing. So a step is a marker at the bus time, never a span.

**SCU DSP END with a program-RAM DMA pending.** END does not stop the DSP in this case: `DSP_FinishPRAMDMA` loads the buffered words, moves the PC to TOP and execution continues. `IsRunning()` stays true across it. Observing the running-to-stopped edge in `SCU_UpdateDSP`, as the plan has it, handles this correctly; an observer that keyed on the END instruction would not.

## Event rates

Measured on a whole machine: Windows 11, Mednafen patched from `64c2257` (debugger build), a headless recorder on the live driver API draining the hardware event log and the perf records every frame. All log sources armed, no records lost. Counts include the log's SUPPRESSED remainders, so they are not limited by its 64-per-source cap. Games ran from power-on with no input. Dragon Force was not available; Virtua Fighter 2 and Christmas NiGHTS were used.

Per frame, median / 95th percentile / maximum:

| Scene | Master exceptions | Slave exceptions | VDP1 events | SCU DMA starts | SCU deliveries to master | All log records |
|---|---|---|---|---|---|---|
| V1 guest, phases 0 to 3 and 10 to 13 | 1 | 0 | 1 | 0 | 1 | 6 |
| V1 guest, phases 4 to 8 (VDP1, DMA) | 1 | 0 | 1 to 3 | 0 to 1 | 1 | 8 to 10 |
| V1 guest, phase 9 (slave on) | 1 | 13,508 | 1 | 0 | 1 | 13,514 |
| Virtua Fighter 2, about 8,300 frames | 6 / 19 / 22 | 0 | 3 / 3 / 4 | 0 / 453 / 554 | 6 / 19 / 22 | 93 / 571 / 607 |
| Virtua Fighter 2, 3D stretch (frames 6014 to 8307) | 7 / - / 22 | 0 | 3 | about 300 / 540 / 554 | 7 / - / 22 | about 350 / - / 600 |
| Christmas NiGHTS, quiet screen (frames 1812 to 7179) | 4 | 0 | 3 | 3 / - / 4 | 4 | 30 / - / 32 |

The V1 guest is identical every frame within a phase. Its phase 9 slave exceptions were all vector 0x43 at level 6 in the sampled records. The Virtua Fighter 2 DMA starts are indirect chains, one start per table entry. NiGHTS reached 659 records in one frame during boot.

What this says about Hardware mode, and what it does not:

- These are estimates for the measured subset, not a bound on timeline output. A log record count is an upper bound on timeline records for the same events, since a DMA or draw is one span where the log has a start and an end. Not counted at all: CPU state intervals, which are not bounded by the exception count (DMA and external-halt stalls can alternate with execution without any exception), and the timeline-only producers the log has no source for, the DSP run state and the slave interrupt line.
- For the measured streams, the busiest game frame is about 600 records. At 72 bytes each (a base record and the largest extension) that is 43 KiB per frame, 2.6 MiB for 60 frames.
- The V1 guest's phase 9 is the worst case found: 13,508 slave interrupts per frame. Each is an entry marker with its required context extension, 64 bytes, and a 48-byte return marker: 1,512,896 bytes per frame, 86.6 MiB for 60 frames. 44 complete frames fit in 64 MiB before any other track. Entries alone would be 49.5 MiB for 60 frames.
- So for the measured streams, games sit far below the budget and an interrupt storm like phase 9 ends in BufferFull after about 44 frames. That is the intended behaviour for a pathological case. 60 frames and 64 MiB remain the chosen provisional defaults.

Clock changes observed (SMPC CKCHG352), frame length in cycles from the perf record:

| Game | Frame | Lengths |
|---|---|---|
| Virtua Fighter 2 | 680 | 449,204, then 527,748 for one frame, 449,204 for two, then 477,876 |
| Christmas NiGHTS | 688 | 449,198, then 722,489 for one frame, 449,204 for two, then 477,871 |

The change takes several frames and includes one frame far longer than its neighbours. A capture across it therefore needs the per-frame divisor and length the schema's frame descriptor already carries, and the plan's rule that frame length never serves as a slow-frame signal is confirmed.

### Hardware + functions

Function-call rates needed a counter. `se_mednafen_glue.c` counts completed calls, returns, traps, exception returns and jumps per CPU where the shadow stack applies them, and writes one CSV line per frame when the emulator is started with `SE_TIMELINE_RATE_CSV` naming a file. The counts are only non-zero while the per-instruction hook runs. It is a measurement aid and goes when the recorder lands.

Same machine and scenes, emulator rebuilt from `d8c264c`, Functions profiler on for the whole run. Per frame, median / 95th percentile / maximum. No frame went unobserved once the profiler had applied, and TRAP was 0 everywhere.

| Scene | CPU | Calls | Returns | Exception returns | Jumps | Instructions presented |
|---|---|---|---|---|---|---|
| V1 guest, most phases | master | 1 | 1 | 1 | 1 | about 150,000 |
| V1 guest, phase 2 (FUNC) | master | 4 | 4 | 1 | 1 | 152,400 |
| V1 guest, phase 3 (BUS) | master | 2 | 2 | 1 | 21 | 143,900 |
| V1 guest, phase 9 (slave on) | slave | 0 | 0 | 13,508 | 109,209 | 231,926 |
| Virtua Fighter 2, 3D stretch | master | 794 / 1,247 / 5,968 | 793 / 1,246 / 5,967 | 7 / 19 / 22 | 1,585 / 2,581 / 14,662 | 259,062 / 267,102 / 366,050 |
| Virtua Fighter 2, 3D stretch | slave | 274 / 523 / 660 | 274 / 523 / 660 | 0 | 1,924 / 2,364 / 2,500 | 243,198 / 261,900 / 264,302 |
| Christmas NiGHTS, quiet screen | master | 59 / 101 / 101 | 59 / 101 / 101 | 4 | 27 / 33 / 33 | about 241,000 |
| Christmas NiGHTS, quiet screen | slave | 1 / 2 / 2 | 1 / 2 / 2 | 0 | 2 / 4 / 4 | about 121,000 |

Checks on the numbers:

- Calls and returns balance: exactly in the V1 guest, NiGHTS (316,594 each) and the Virtua Fighter 2 slave, and within 0.14% on the Virtua Fighter 2 master (1,827,678 against 1,825,209).
- The slave's 13,508 exception returns in phase 9 equal the exception count the hardware log gave for the same frames.
- Turning the Functions profiler on changed no hardware-event count: frame-by-frame comparison with the earlier runs matched on every frame but the edge of each capture.

What this says about Hardware + functions mode, with the same caveat:

- One call is one 48-byte Function span. The jump column counts every completed jump before ownership analysis. It is neither the number of spans split by a proven tail call nor the number of ownership gaps, both of which add records and neither of which is counted yet.
- Virtua Fighter 2, both CPUs together: 1,068 calls in a median frame, 1,770 at the 95th percentile, 6,628 in the worst frame. That is 51, 85 and 318 KiB of call spans, on top of about 43 KiB of measured hardware records.
- For these streams, 60 frames at the 95th percentile need 7.5 MiB, and 60 frames all as heavy as the single worst frame would need 21 MiB. This suggests the 60-frame default fits function mode, and gives no reason yet to adopt the plan's smaller fallback, but it is not a margin on total output until the uncounted producers are included.
- In this mode a matched exception return is not written as a marker: the handler's Function span carries the exact end. An interrupt is then an entry marker (64 bytes) and a handler span (48 bytes), 112 bytes, the same as Hardware mode, so phase 9 also reaches BufferFull after about 44 frames. Writing the marker as well would make it 160 bytes and about 31 frames.

Cost of the mode itself, Virtua Fighter 2 unthrottled on the same machine: 98 frames per second with the Functions profiler off, 33 with it on, and 73 against 29 in the 3D stretch. So the per-instruction hook costs a factor of 2.5 to 3 before the timeline recorder adds anything, and that scene cannot hold real time in function mode on that machine. This is the existing profiler's cost, not a timeline measurement, but it is the floor for the Hardware + functions benchmark in section 9 of the plan.

### Scene repeatability

Both games read the emulator's backup-RAM file, which Mednafen writes on exit. A second NiGHTS run with a save file present took a different path entirely (65 times the CD-block events, about 6,000 master calls per frame), and Virtua Fighter 2 differed on most frames. A repeatable scene must start from the same backup-RAM state or from a save state. The figures above are like for like: the NiGHTS runs from a clean start, the Virtua Fighter 2 runs from the same backup state.

### Sizing still to verify

The final check needs encoded bytes, not event counts: sum the bytes each producer would write per frame and per 60-frame window, including coalesced CPU-state closures, tail-call splits, ownership gaps, DSP state and slave-line markers. That is only possible once the producers exist, so it is a completion gate of the recorder steps (1, 2 and 5), run on the same three scenes. If it shows a game scene near the budget, the defaults change then.

## What this changes in the plan

Applied to the plan, with the two decisions that changed earlier choices agreed on 2026-12-07:

1. Section 3, timing table: the clocks from the table above, including the event timestamp for the swap-driven start and the scheduler-observed label for an interrupt-factor DMA start.
2. Section 3, VDP1 and DSP: spans run to emulated completion and are labelled exact (emulated). The uncertainty band is gone. (Agreed.)
3. Section 3, rebase: the clamp paragraph is replaced by the record-at-the-transition rule, and section 9's clamp case by an exact-length case.
4. Section 5, interrupts: the completion hook is not built. Hardware mode has the RTE-observed marker only, and exact handler ends are a Hardware + functions result. (Agreed.)
5. Section 5, VDP1 and DMA: the four terminations above are required new sites.
6. Section 5, DSP: start and stop are new sites, since no existing hook reports either.

## Carried forward

Step 0 has nothing left open. Two checks need the recorder and are gates of later steps:

- **Sizing verification.** Encoded bytes per frame and per 60-frame window from the real producers, see "Sizing still to verify". Steps 1, 2 and 5.
- **Whole-machine capture.** Master and slave events, a delayed VDP1 completion, a multi-frame draw and the clock change above in one timeline capture. Step 6.
