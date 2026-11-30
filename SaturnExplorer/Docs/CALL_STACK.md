# Call Stack + Paused-State Workspace — design

How to use the panel as built: the [debugging panels reference](../web/guides/debugging-reference.html#callstack).

When execution stops (a breakpoint / watch hit, or a loaded savestate), the debugger
should show **where the CPU is in the program** — the chain of function calls that led
to the halted instruction — and turn the Assembly area into a coordinated *paused-state
workspace* where every panel reflects the selected frame.

This is a distinguishing feature: a Saturn game has no debug symbols and no unwind
metadata, so a dependable call stack is not free. We get one two ways, and label every
frame with how much we trust it.

---

## The frame model

```c
enum SaturnCpu      { Master = 0, Slave = 1 };
enum FrameConfidence{ Confirmed, Probable, Heuristic };   // ● ◐ ○

struct CallStackFrame
{
    SaturnCpu Cpu;
    uint32_t  CallSite;            // the bsr/jsr instruction that made the call
    uint32_t  FunctionAddress;     // entry point of the frame's function, when it is known
    bool      FunctionKnown;       // false unless something actually decoded that entry
    uint32_t  CurrentAddress;      // an address inside this frame: PC, or (caller) the callee's return
    uint32_t  ReturnAddress;       // where this frame returns to (PR / saved-PR)
    uint32_t  StackPointerAtCall;  // R15 at the call
    uint64_t  Cycle;               // when the call happened (shadow stack only)
    uint32_t  FrameNumber;         // emulated frame of the call (shadow stack only)
    FrameConfidence Confidence;
    // display: resolved function name (user rename / symbol / func_0x0600xxxx)
};
```

Frame #0 is the halted instruction itself (`CurrentAddress` = PC, `ReturnAddress` = PR).
Frames above it are its callers, innermost first. A caller's `CurrentAddress` is where it
resumes: the `ReturnAddress` of the frame below it (frame #0's PR for the first caller; dropped
non-call candidates are skipped). It is a return address, not the call site, matching
`ReturnAddress`. It is *not* the frame's own `ReturnAddress`, which lies in that frame's caller.
Where the callee's return is not a code address the walk falls back to the frame's own return
address so the frame stays navigable. If the first stack word equals PR (the halted function
already pushed PR, no inner call yet), that row is frame #0's own function and is "at" the PC;
it stays a separate row. Known limit: if PR was pushed and an inner call has since returned, PR
is stale and row #1's At is in the right function at a stale position; telling that apart from
a leaf needs the prologue, so it is not guessed. Shadow-stack frames use the recorded entry (or return
address when none) and are unchanged.

`FunctionAddress` is an entry point, and it is only filled in when something recovered one.
The shadow stack records it. A `bsr disp` at the call site encodes it (site + 4 + disp*2). A
`jsr @Rn` or `bsrf Rn` does not -- the target was in a register, and a stack image taken later
has no record of it -- and a bare stack walk does not either. Where it is unknown, the UI shows
`CurrentAddress` for what it is ("at 06001000") instead of naming the frame `func_0x06001000`
after an address four bytes past a call instruction in the *caller's* body. "Go to Function"
and "Rename Function" are disabled for such a frame, because a rename is stored against an
address and would otherwise file the user's label under a mid-function one.

Frame #0 is the exception to "a bare stack walk recovers no entry": `CallStack::ResolveCurrentFrame`
(called by `App::BuildCallStack` after both the shadow and heuristic paths) looks the PC up in
`FunctionNames::FunctionContaining` -- the nearest *named* entry at or below the PC, within 64 KiB,
compared by canonical address, so a name stored at any mirror counts -- and, when one exists, sets `FunctionAddress` to it so frame #0 is
named, navigated and renamed like any other frame (`At` remains the PC). A PC with no named function
nearby is unchanged ("at 06002000"); no `func_0x` entry is invented. Names have no sizes, so the name
is taken only when the code at that entry can run into the PC: a bounded walk follows fall-through
and the branches whose target is in the opcode, and stops a path at a return or at a jump through a
register. Past a function's last return or tail branch the PC is in a later, unnamed function and the
frame stays "at <PC>" (with a partial symbol map that neighbour's name would send Decompile, Rename
and breakpoints to the wrong function). Code reached only through a jump table is left unnamed too,
the safe side. Loading symbols or renaming rebuilds
the stack so frame #0 picks the name up. Recorded frames and caller rows are not touched.

A frame's confidence reflects its source:

| Source | Confidence |
|---|---|
| Recorded call/return event from the instrumented emulator (shadow stack) | ● Confirmed |
| Saved-PR on the stack whose target is preceded by a `bsr`/`jsr` | ◐ Probable |
| A stack word that merely *looks* like a code pointer | ○ Heuristic |

---

## Two ways to get a stack

### 1. Shadow call stack (reliable — live, instrumented emulator)

The best stack is one we *record as it happens* instead of reconstructing after the
fact. The emulator tap watches the SH-2 control flow and maintains a logical stack per
CPU:

```
bsr / jsr / bsrf / jmp-as-call  → push a frame {callSite, target, retAddr, R15, cycle, frame}
rts                             → pop a frame
trap / interrupt / exception    → push an exception frame
rte                             → pop the exception frame
```

A shadow stack per **Master** and **Slave** SH-2. Every frame is ● Confirmed. This
requires the per-instruction hook the tracepoint feature already established
(`SeMednafenTraceHook` on Mednafen; the Yabause SH2 hooks), so it is fenced the same way
and only active on a `--enable-debugger` build.

### 2. Heuristic reconstruction (fallback — savestates, dumps, un-instrumented live)

With only a memory image + registers (a `.yss`/dump, or a live emulator without the
call/return hook), we reconstruct:

- Frame #0 from PC (+ PR for its return). No function entry: where the PC is says nothing
  about where its function began.
- Walk the stack from R15 upward, read each 32-bit big-endian word, and for any word
  that lands in a plausible code region treat it as a saved return address → a caller
  frame. If the two bytes *before* that target decode as a `bsr`/`jsr` (i.e. the return
  address really is the instruction after a call), mark the frame ◐ Probable; otherwise
  ○ Heuristic. Cap depth and stack span so a garbage SP can't run away.
- For a `bsr` call site, decode its displacement into the callee's entry point. For a
  `jsr`/`bsrf`, leave the entry unknown rather than substituting the return address.

Heuristic entries are always labelled as such in the UI — never presented as ground
truth. This is the **Reconstruct Stack** mode, and it is what makes the panel useful on
static savestates with no emulator at all.

The two sources compose: when the shadow stack is present it wins; the heuristic fills
in below the deepest confirmed frame (e.g. frames already on the stack before recording
started).

---

## The panel

```
Call Stack — Master SH-2                                   [Reconstruct]
  #  Function / Label        Return Address   SP           Source
● 0  ProcessDialogueByte     0x06018442       0x060FFB80   Current
◐ 1  DecodeDialogueCommand   0x06017F2A       0x060FFB98
○ 2  UpdateDialogueWindow    0x06015310       0x060FFBC0
```

- Docks **beside/below the Assembly** window; part of the paused-state workspace.
- While *running* it can stay collapsed ("Available when execution is paused"); on a
  stop it auto-expands and selects frame #0.
- **Double-click a frame** → navigate Assembly to the frame address, show that frame's
  registers where recoverable, highlight its stack range in the Hex Editor, and (later)
  update a Locals/Arguments inspector.
- **Confidence glyph** ● ◐ ○ per row, with a tooltip explaining the source.
- **Right-click** a frame: Go to Call Site · Go to Function · Go to Return Address ·
  View Stack Memory · Add Address to Watch · Set Execution Breakpoint · Rename Function ·
  Copy Stack.
- Function names come from a persisted address→name store (Rename Function), falling
  back to `DefaultFunctionName` (`func_0x0600xxxx`, `bios_0x000xxxxx` in the BIOS ROM), the
  decompiler's spelling. A name belongs to the function's alias family (every key with the same
  `CanonicalAddress`): lookup takes the name under the family's highest key, and a rename or clear
  erases every key of the family first.

### Breakpoint-hit strip

On a stop, a prominent strip announces it and offers run control:

```
BREAKPOINT HIT   Master SH-2 · PC 0x06018442 · Memory write to 0x25A000
[Continue] [Step Into] [Step Over] [Step Out]
```

and everything synchronizes: Assembly → current instruction; Call Stack → frame #0;
Registers → stopped CPU; Log → the breakpoint event; Hex Editor → the accessed memory;
Selected Object → the corresponding VDP object when applicable.

Stepping applies to the CPU that **halted**. Step Into is the emulator's instruction step on
that CPU; Step Over and Step Out run to a transient breakpoint, which the emulator holds on
*both* SH-2s (PC breakpoints are shared) but which only completes the step when the stepping CPU
reaches it — the other core walking over it is resumed from silently. The step buttons are
disabled while the panel shows the other CPU. (A recursive function's inner returns reach the same
address first; the transient cannot tell them from the one being stepped — a stack-depth test was
tried and dropped, because a call's delay slot may push or pop and the real return would be rejected.)

**Step Out does not run to PR.** PR holds the function's return address only until the function
makes a call of its own — the first `bsr`/`jsr` overwrites it, and the real return address is
then wherever the prologue saved it, until the epilogue loads it back. After a nested call has
returned, PR points *inside the current function* (often at the current instruction), so running
to it halts at once. The target is the **recorded call frame's** return address (● Confirmed —
the shadow stack saw the call), checked against the registers: a plausible code address other than
the PC, with R15 not far above the stack the call was made at. Where no recorded frame covers the
current function (the call predates the recording, or the stack is a heuristic one) Step Out is
disabled and says why, rather than guessing from PR.

A halt carries a **sequence number** (control block `stop_seq`, protocol v21): the UI tells a new
halt from a re-report of the one it already shows by number, not by PC — a step that lands on the
address it started from (a taken branch to itself) is a different halt at the same PC.

---

## Phases

**Phase 1 — client model + panel + heuristic reconstructor + paused workspace
(verifiable in-repo).** The `CallStackFrame`/`CallStack` model; the heuristic
reconstructor (works on a loaded savestate, so it renders real frames with no emulator);
the Call Stack panel with confidence glyphs, double-click navigation (Assembly + Hex
highlight), the context menu, function rename (persisted); the breakpoint-hit strip;
dock beside Assembly; auto-populate on pause / savestate load. Verified headless against
the Sakura Wars savestate.

**Phase 2 — protocol + driver (done).** v8→v9: a per-CPU call-stack block trails the
reply (`SeExportPushFrame`/`PopFrame`/`ResetCallStack` in se_export own the shadow
stacks; the server serializes them innermost-first). LiveDriver reads the block and
exposes `se_live_poll_callstack`; the App prefers these ● Confirmed frames over the
heuristic when a live source supplies them. Verified end-to-end with the real
se_export.c sender + real LiveDriver reader (v9 negotiated, frames + fields correct,
push/pop reflected across snapshots). (The instruction-step verb for Step Into/Over is
tracked separately — it's a stepping feature, not part of the stack itself.)

**Phase 3 — emulator glue (built; confirmed on a real build).** `SeMdfnTrackFlow` in the
Mednafen glue reads the opcode at PC each instruction (`SsDbgReadOpcode`, injected by
apply.py) and mirrors the SH-2's own control flow into se_export's shadow stack —
push on bsr/bsrf/jsr and on trapa, pop on rts and on rte — folded into the existing
per-instruction hook and fenced under `SE_MEDNAFEN_WIRED`. Each return unwinds only the
kind of entry that created the frame, so an interrupt handler's `rte` cannot delete an
application frame (it used to, and a Saturn's VBlank/HBlank/timer/SCSP interrupts drained
the stack to empty within a frame or two); `se_export.h` has the SH-2 semantics behind
that rule and `Integration/tests/ShadowCallStackTests.c` covers it. Asynchronous exception
*entry* stays invisible to a per-instruction hook, so an interrupt handler has no frame of
its own unless it was entered by trapa. The remaining emulator-specific piece is the
`CheatMemRead` opcode accessor. See Integration/Mednafen/README.md §Call stack.

**Phase 4 — depth (done).** Confidence reconciliation (`ReconcileHeuristicTail` grafts a
best-effort heuristic tail below the deepest recorded frame when shadow recording started
mid-run); a selected-frame detail section showing PC/return/SP and — for frame #0, whose
registers ARE the live file — a Locals/Arguments inspector (r4-r7 by the SH-2 ABI) plus
the full register readout; and symbol/map-file import (`FunctionNames::Import`, merged
from `saturn_symbols.txt` at startup or via "Load Symbols") to name functions. Verified on
the Sakura savestate (imported name + arguments render) and by unit test (reconciliation).
Full per-frame register capture for caller frames stays out — it would need per-frame
register snapshots on the wire; the detail panel is honest about what's recoverable.

The frame list and that detail section are split by a separator the user drags
(`HorizontalSplitter`, `FrontEnd/src/PanelWidgets.h`); each side scrolls its own contents,
neither can be dragged below a few lines, and the boundary is persisted as
`[callstack] split` in settings.ini. A dock too short to honour both minimums is drawn at
the clamp without overwriting the height the user chose.

## Not doing (yet)
- Full DWARF-style unwinding — there is no unwind metadata on Saturn.
- Cross-CPU merged stacks — Master and Slave keep separate stacks.
