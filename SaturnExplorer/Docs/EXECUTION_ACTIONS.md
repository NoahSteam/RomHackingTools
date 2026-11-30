# Design: Execution Actions (Tracepoints, structured Log, and beyond)

**Status:** phases 1–4 are built: Log-type tracepoints with a format string, a condition and a
repeat policy, the Tracepoints panel and editor, and the structured Log panel. The other action
types (pause, screenshot, snapshot, sound, script) are not; see [Phasing](#phasing). One departure
from Phase 3: the emulator captures the registers on every hit, and the condition is evaluated in
Saturn Explorer (`App::DrainTraceEvents`) against those registers and its latest memory copy, so
memory in a condition or the output can be up to a frame later than the hit. How to use what
is built: the [debugging panels reference](../web/guides/debugging-reference.html).

## The idea

Traditional emulator debuggers only let you *stop* execution. Reverse engineers usually
want the opposite: to **observe** execution without constantly breaking in. So generalize
the debugger's model from "breakpoints" to **Execution Actions** — every instruction
address can have zero or more actions attached, and when execution reaches that address
the emulator runs them. A **Break** is just one action type; a **Tracepoint** (a
non-halting "log this") is another. The model is open-ended: screenshot, memory snapshot,
counter, start/stop recording, notification, run-script — all future action types on the
same address, with no UI redesign.

This is the feature that distinguishes Saturn Explorer from a traditional emulator
debugger: *tracepoints* (the Visual Studio term RE-minded programmers already know) let
you watch a running game narrate itself.

## Why this fits the existing architecture

- **`BreakpointManager` already models per-address, per-CPU, enable-able things** synced
  to the emulator (`FrontEnd/src/Debug/BreakpointManager.{h,cpp}`, wire form `BKP` in
  SeLiveProtocol.h). Execution Actions is its generalization: a Break action is today's
  execution breakpoint; other action types ride the same install/sync path.
- **The Watch panel already parses `{expr}` / `*addr` expressions** (the expression
  resolver behind WatchList / MemoryBackend). Tracepoint format strings reuse it —
  no second expression language.
- **The Assembly panel already has a breakpoint gutter + right-click menu**
  (`AssemblyPanel.cpp`); tracepoints add a second gutter glyph and menu items.
- **The live protocol is a poll/reply snapshot stream**; log events attach to the reply
  (below), so no new transport is needed.

## Architecture — three decisions

### 1. Split evaluation: client compiles, emulator captures, client formats
A tracepoint fires the instant an instruction executes, so its condition + values must be
read from the CPU's *live* register/memory state at that instant — the client's polled
snapshot is asynchronous and can be a frame stale. But putting a string/expression parser
in the emulator glue is heavy and emulator-specific. So split it:

- **Client (C++), at install time:** parse the format string + condition into a compact
  **capture spec** — an ordered list of captures (`REG(n)`, `MEM(addr-expr, type)`) plus
  an optional condition (`value-expr OP constant`). Ship it with the tracepoint.
- **Emulator (glue), on hit:** run the tiny fixed interpreter — evaluate the condition;
  if true, read the listed registers + memory; queue an event carrying just those
  captured values (+ pc, cpu, frame, cycle). No string handling emulator-side.
- **Client, on receive:** substitute the captured values into the original format
  template and push a structured Log entry.

The emulator interpreter is small and fixed (register file access + a byte/word/long/
string memory read + one comparison); all the parsing/formatting complexity stays in the
client where it's easy and testable.

### 2. Log events piggyback on the snapshot reply
Events are emulator-*push* (they happen when instructions execute) but the protocol is
client-*pull*. Rather than add a second channel, append an **events section** to each
snapshot reply: `count` + `count` serialized events (tracepoint id, cpu, pc, frame,
cycle, captured-value blob). The client drains it into the Log each poll. At the ~120 Hz
poll cap that's ≤~8 ms latency. The install command (like `BKP`) carries the compiled
capture spec. Protocol bump v7→v8.

### 3. Generalize BreakpointManager into an action list
Evolve `BreakpointManager` into an execution-action store: `address, cpu, enabled,
type, condition, repeat{EveryTime|Once|EveryN, n}, hitCount`, plus per-type payload
(Log: format string + compiled captures). A Break is `type=Break`. The Assembly gutter
and the wire sync iterate this one store. Existing execution breakpoints migrate to
`type=Break` with no behavior change.

## The pieces

### Structured Log panel
Not a scrolling text box — a filterable event table: columns **Time · Frame · Cat ·
Message**, filter chips (All, then INFO / WARN / ERROR / CPU / DMA / VDP / CD / SMPC / SCRIPT /
TRACE / INPUT, with INPUT hidden by default), an "Auto-Scroll" checkbox, "Clear", and a
case-sensitive search box. Categories are
an enum; sources today are system events (Connected, Loaded, protocol mismatch, frame
advance) and tracepoints; the DMA/VDP/CD/CPU/SMPC categories are fed by the hardware event log
(opt-in chips, see [Hardware events](Codebase/Systems/HardwareEvents.md)), and Scripts ties into the Python proposal (SCRIPTING.md).

Every entry is **expandable** to a detail view: Time, PC, CPU, Frame, the captured
register values, and **Jump to Assembly / Jump to Memory** actions. Double-clicking a
tracepoint entry jumps the Assembly panel to that instruction.

**Opening the detail view.** A single left click on a row (anywhere in it) selects it and opens the detail pane under the
table: the time, category and frame, the source CPU and PC with **Jump to Assembly / Jump to Memory** (tracepoints), the full
message with **Copy message**, and the captured values. It is not a separate gesture and there is no expander arrow. The pane takes
six lines, or half of the panel if the panel is shorter, and scrolls inside itself; in the default layout the Log tab is a short strip,
so drag its top edge up (or undock it) to see more. Hovering a row whose message is cut at the column edge shows the whole text;
right-click on a row gives **Copy message**. A12-26: before a fix in the pane's height the pane could be squeezed to a few pixels in a
short Log tab, which looked like no pane at all.

### Assembly gutter + right-click
Two gutter glyphs, distinguished by **shape** (not just color) so they read at a glance:
🔴 Break (circle) · 🔷 Tracepoint (diamond) · ▶ current PC. Right-click menu (from the
mockup): Toggle Breakpoint · Toggle Tracepoint · Run To Here · Follow
Branch · Go To Address · View In Hex Editor · Add Operand To Watch · Break On Read/Write
(Operand) · **Create Tracepoint…** · Create Counter… · Copy Address/Instruction. A
tracepoint glyph can **expand inline** to show its format + hit count without opening the
dialog.

### Tracepoint editor (property editor, not a cramped dialog)
Instruction (read-only) · Enabled · **Output** (the format string) · **Repeat** (Every
time / Once / Every N + N) · **Condition** (an expression) · **Actions** checklist
(Write to Log / Pause Emulator / Capture Screenshot / Save Memory Snapshot / Play Sound /
Run Script). "Actions" here is the per-tracepoint realization of the general
Execution-Actions model.

**Only Write to Log is implemented.** The other five are shown greyed out — nothing acts on them,
so a tracepoint cannot claim them (the store drops them), rather than ticking a box that does
nothing. Pausing the emulator at a tracepoint is a halt like a breakpoint's, and would need the
emulator to stop and say why.

**Repeat.** *Once* fires on the first execution **whose condition held**, then switches the
tracepoint off *and tells the emulator* (the set is re-sent with it disabled); events already in
flight for it are discarded. *Every N* fires on the Nth, 2Nth, … such execution. Exactly one side
counts: for an unconditional tracepoint on a v21+ emulator the **emulator** applies the policy where
the instruction runs (flags `SE_LIVE_TP_ONCE` / `SE_LIVE_TP_EVERY_SHIFT`), so a hot tracepoint with
"every 1000th" does not queue a thousand events to be thrown away; a tracepoint with a **condition**
(which only the client can evaluate) is sent `SE_LIVE_TP_GUARDED`, the emulator forwards every
execution, and the client counts the ones whose condition held. An older emulator ignores the flags,
and the client counts for it. Counts survive a re-sent set for every tracepoint that did not change,
and start over for a new emulator.

### Format mini-syntax (not a scripting language)
Literal text with `{…}` substitutions:

| Token | Prints |
|---|---|
| `Hello` | `Hello` |
| `Dialogue ID = {r4}` | `Dialogue ID = 182` |
| `Portrait = {r5:X8}` | `Portrait = 0603A420` |
| `PC={pc}` `Frame {frame}` | `PC=06018442` `Frame 1832` |
| `HP = {*0x6034F20:u16}` | `HP = 235` |
| `Name = {*r4:string}` | `Name = Sakura` |

Grammar: `{ value [:spec] }` where `value` is a register (`pc,frame,cycle,r0..r15,sr,
gbr,vbr,mach,macl,pr`) or a memory deref `*<addr-expr>` (addr-expr is a register or
constant, optionally `+off`); `spec` is a width/format (`X8`, `u16`, `s32`, `string`, …).
Each `{…}` compiles to one capture in the spec above.

**Autocomplete:** while the caret is inside `{…}`, chips under the box offer the value names
(`r0`–`r15`, `pc`, `pr`, `sr`, `gbr`, `vbr`, `mach`, `macl`, `frame`, `cycle`) and, after `:`, the
specs (`X8 X4 X2 x8 x4 x2 u8 u16 u32 s8 s16 s32 string`); at most 14 show, then `...`. There are
no suggestions for addresses after `*` (the region list this plan proposed was not built). A
reminder line under the box shows the forms: `{r0-r15,pc,frame,...}  {r5:X8}  {*0x6034F20:u16}
{*r4:string}`.

## Phasing

**Phase 1 — client model + Log panel + gutter/editor (mostly verifiable in-repo).**
Execution-action store (generalize BreakpointManager); structured Log panel; Assembly
TP diamond gutter + right-click Toggle/Create Tracepoint; the Tracepoint editor; the
format parser + a live **preview** of the formatted output; system log events. Verify the
panel + parser headlessly; feed synthetic tracepoint events from the mock server to
exercise the receive/format/display path (as the live features were mock-verified before).

**Phase 2 — protocol + driver.** v7→v8: install the compiled capture spec (extend the
`BKP`-style command); add the events section to the reply; LiveDriver drains events into
a queue the App polls. Mock-verified.

**Phase 3 — emulator glue (NOT verifiable in-repo).** The fixed capture interpreter +
condition eval in `se_mednafen_glue.c` / the Yabause glue: on a PC hit, eval condition,
read the listed registers/memory, queue the event. Fenced like the existing hooks;
confirmed on a real Windows build.

**Phase 4 — management + editor autocomplete (done).** The "Tracepoints" management
panel — a table of every execution action (enabled · cpu · address · type · output ·
hits) with per-row enable/edit/jump-to-assembly/delete and Clear All, driven by the same
`ExecutionActions` store the gutter + editor mutate. Plus format-field autocomplete in the
editor: `FormatCompletions` (pure, unit-tested) resolves the partial word under the caret
to register/value names (or `:spec` completions) and the editor surfaces them as
click-to-insert suggestion chips. The extra action *types* (screenshot, memory snapshot,
counter, start/stop recording, notification, run-script — ties to SCRIPTING.md) remain the
open extension: the model/effects struct already carries their flags, but their emulator
execution is future work, staged like the tracepoint glue was.

## Open questions
- **Condition richness:** v1 = one comparison (`expr OP const`); do we want full boolean
  expressions later (reuse the Watch resolver + a small RPN)?
- **Event volume / backpressure:** a hot tracepoint (fires every frame, or in a tight
  loop) could flood the events section. Cap per-poll event count emulator-side and report
  a "N events dropped" marker; the Repeat=EveryN policy is the user-facing throttle (applied
  emulator-side for unconditional tracepoints on a v21+ server, so it also keeps the queue clear).
- **`{*r4:string}` length + encoding:** cap length; Shift-JIS vs ASCII (the ShiftJis
  helper already exists for the Assembly/Watch views).
- **Persistence:** execution actions belong in the per-session settings (the Settings INI
  the panels already use), keyed by ROM.

## Not doing (for now)
- Input macros (the earlier controller-panel concept) — dropped.
- A full scripting language in tracepoints — the format mini-syntax + the (separate)
  Python scripting proposal cover the spectrum.
