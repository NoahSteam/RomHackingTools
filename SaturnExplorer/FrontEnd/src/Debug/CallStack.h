// CallStack — the debugger's per-CPU view of the call chain that led to the halted
// instruction (see CALL_STACK.md). Two sources feed it: a reliable shadow stack
// recorded by an instrumented emulator (Phase 2/3, every frame ● Confirmed), and a
// heuristic reconstruction from the raw stack image + registers (this phase), which
// works on a plain savestate with no emulator at all. Every frame carries the
// confidence of its source so the UI never presents a guess as ground truth.
//
// Emulator-agnostic and ImGui-free: the model + reconstructor depend only on the
// register struct and the IMemoryBackend, so they are unit-testable.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "saturnexplorer/SaturnExplorer.h"   // se_sh2_regs
#include "Debug/MemoryBackend.h"

namespace sfe
{

enum class FrameConfidence
{
    Confirmed,   // recorded call/return event (shadow stack)    ●
    Probable,    // saved return addr preceded by a bsr/jsr       ◐
    Heuristic    // a stack word that merely looks like a pointer ○
};

struct CallStackFrame
{
    int             cpu = 0;                 // 0 master, 1 slave
    uint32_t        callSite = 0;            // the bsr/jsr that made the call (0 if unknown)
    // Entry point of the frame's function, and whether it is one. A stack walk recovers return
    // addresses, which are inside the caller, not at its entry -- naming a frame after one
    // invents a function that starts mid-body. The entry is known only when something actually
    // decoded it: the shadow stack records it, and a `bsr disp` at the call site encodes it. A
    // `jsr @Rn` or `bsrf Rn` does not: the target was in a register at call time and the stack
    // image no longer holds it. Where it is unknown, show returnAddress for what it is -- an
    // address inside the function -- rather than a func_0x... that never existed.
    uint32_t        functionAddress = 0;
    bool            functionKnown = false;
    // An address that really is inside this frame's function: the halted PC for frame #0; for a
    // caller, the return address of the frame below it (its callee), which is where this frame
    // resumes. Not the frame's own returnAddress -- that is a spot in ITS caller. Always meaningful, which is what lets the UI navigate and
    // label a frame whose entry point is unknown without having to invent one.
    uint32_t        currentAddress = 0;
    uint32_t        returnAddress = 0;       // where this frame returns to
    // Where returnAddress came from. True only when the emulator RECORDED this frame's call, so
    // the address is the one that call pushed. False for everything derived from registers and the
    // stack image -- frame #0 of a heuristic reconstruction takes it from PR, which any call the
    // function makes overwrites. This is separate from 'confidence': frame #0 is Confirmed because
    // its PC is exactly known, which says nothing about where it returns to.
    bool            returnRecorded = false;
    uint32_t        stackPointer = 0;        // R15 at / for this frame
    uint64_t        cycle = 0;               // when the call happened (shadow stack only)
    uint32_t        frameNumber = 0;         // emulated frame of the call (shadow only)
    FrameConfidence confidence = FrameConfidence::Heuristic;
};

// Persisted address -> function-name store (the "Rename Function" action). A function with no
// name shows DefaultFunctionName ("func_0x0600e882", "bios_0x00000600"). A tiny "addr name" text
// file, like the assembly comment store.
//
// A name belongs to the function, not to one spelling of its address. Keys are kept exactly as the
// user or a file wrote them, but every key with the same CanonicalAddress (cached, cache-through,
// the high work RAM repeats) is one alias family, and lookup, rename and clear act on the family.
class FunctionNames
{
public:
    // The function's name: the family's user name if it has one, else the default spelling. A file
    // can give one family several names; the one under the highest key wins, which is the one the
    // decompiler registers, so the panels and decompiled C agree.
    std::string NameOf(uint32_t address) const;
    bool        HasName(uint32_t address) const;
    // The user's name, or "" when the function has none. What the Rename Function field starts with, so
    // confirming the dialog unchanged can never store a default spelling as a user name.
    std::string UserName(uint32_t address) const { return HasName(address) ? NameOf(address) : std::string(); }
    // Erases every key of the address's family, then stores the name at 'address'. Empty clears.
    void        Rename(uint32_t address, const std::string& name);

    // The named function an address is in: the nearest NAMED entry at or below it, within
    // decomp::kMaxFunctionSpan (the same "nearest known entry at or below" rule the decompiler's
    // function finder applies to symbols; names carry no sizes), compared by family, so a name stored
    // at any mirror counts. 'entry' is the function's canonical address (FunctionFamily); NameOf and
    // Rename take it like any spelling. False when no name is that close: an unnamed function is not
    // guessed at.
    bool        FunctionContaining(uint32_t address, uint32_t& entry) const;

    // Load replaces the names from saturn_functions.txt (a missing file leaves them as they are and is not an error).
    // False, with 'error', when the file is there and was not read: not a regular file, over 8 MiB, unreadable.
    // Lines that are not "<address> <name>" are skipped and counted (SkippedLines).
    bool Load(std::string* error = nullptr);
    // Applies this session's changes (renames, clears, imports since Load) to the file as it is NOW, under a lock, and writes
    // it atomically; every other line of the file (comments, lines Load skipped, another instance's renames) is kept, and an
    // instance that changed nothing writes nothing (A9-20, A9-21). Refused, with 'error' naming the file and why, when Load
    // refused the file (A9-19) or the result would be over the 8 MiB that Load reads. New lines carry eight digits.
    bool Save(std::string* error = nullptr) const;

    // Merge an external symbol map ("<hex-addr> <name>" per line) into the store without
    // clearing existing names. Returns the number imported (0 if the file is missing).
    // Lets a user bring in a disassembler / map-file symbol table to name functions.
    size_t Import(const char* path, std::string* error = nullptr);

    // What the last Load or Import left out: lines that were neither entries nor comments, and the number (from 1) of
    // the first. The caller says so, rather than the names quietly missing.
    size_t SkippedLines() const { return mSkipped; }
    size_t FirstSkippedLine() const { return mFirstSkipped; }

    // Every stored name (address -> name), aliases included. The decompiler hands them to the engine as input.
    const std::map<uint32_t, std::string>& All() const { return mNames; }
    // The names that show: one per family, under the key it is stored at. Readers that go from a name
    // to an address (the assembler's symbol lookup) use this, so a name another alias overrides does
    // not resolve.
    const std::map<uint32_t, std::string>& Visible() const { return mVisible; }
    // Moves whenever the stored names may have changed (rename, load, import). Names are engine
    // input, not a display overlay, so the decompiler panel re-runs its request when this moves
    // (PLAN.md A1) -- without diffing the map every frame.
    uint64_t Generation() const { return mGeneration; }

private:
    void Reindex();   // rebuilds the three indexes below from mNames (Load, Import); Rename keeps them up to date itself

    std::map<uint32_t, std::string> mNames;
    std::map<uint32_t, std::set<uint32_t>> mFamilyKeys;   // family -> every stored key of it
    std::map<uint32_t, uint32_t> mFamilyKey;          // family -> the key whose name shows
    std::map<uint32_t, std::string> mVisible;         // that key -> its name
    mutable std::map<uint32_t, std::string> mBase;   // what the file held at Load (or at the last Save): changes are measured from it
    std::string mRefusedWhy;                          // why Load refused the file; empty when it did not
    uint64_t mGeneration = 0;
    size_t mSkipped = 0, mFirstSkipped = 0;
};

class CallStack
{
public:
    // Heuristic reconstruction for 'cpu' from its registers + a memory image. Walks the
    // stack from R15 upward: frame #0 is the PC (returning to PR); each stack word that
    // lands in a code region becomes a caller frame, ◐ Probable when the two bytes
    // before its target decode as a call, else ○ Heuristic. Bounded in depth + span so a
    // wild SP can't run away. Replaces any existing frames for 'cpu'.
    void Reconstruct(int cpu, const se_sh2_regs& regs, IMemoryBackend& mem);

    // Install confirmed frames from a shadow stack (Phase 2). Replaces 'cpu' frames.
    void SetConfirmed(int cpu, std::vector<CallStackFrame> frames);

    // After SetConfirmed, fill the tail: shadow recording may have started mid-run, so
    // the callers already on the stack below the deepest recorded frame are missing.
    // Reconstruct heuristically and append the frames whose stack slot is older (higher
    // address) than the deepest confirmed frame's — composing the reliable head with a
    // best-effort tail. No-op if there are no confirmed frames (use Reconstruct instead).
    void ReconcileHeuristicTail(int cpu, const se_sh2_regs& regs, IMemoryBackend& mem);

    // Frame #0 is the PC alone: a stack walk has no call to say where its function starts. When the
    // name store knows the function the PC is in (a loaded symbol file, a user rename), give the
    // frame that entry so it is labelled, navigated and renamed like every other frame. Leaves a
    // frame that already has an entry (a recorded call) and an unnamed function as they are. A name
    // has no size, so it is taken only when the code at that entry (read through 'mem') can run into
    // the PC: past the function's last return or tail branch the PC is in a later, unnamed function.
    void ResolveCurrentFrame(int cpu, const FunctionNames& names, IMemoryBackend& mem);

    void Clear(int cpu);
    void ClearAll();

    const std::vector<CallStackFrame>& Frames(int cpu) const { return mFrames[Idx(cpu)]; }
    bool Empty(int cpu) const { return mFrames[Idx(cpu)].empty(); }

    int  Selected(int cpu) const { return mSelected[Idx(cpu)]; }
    void Select(int cpu, int frame);

private:
    static int Idx(int cpu) { return (cpu == 1) ? 1 : 0; }

    std::vector<CallStackFrame> mFrames[2];
    int                         mSelected[2] = {0, 0};
};

// Where Step Out should run to, from the halted CPU's call stack, or why it cannot say.
//
// PR is NOT the answer. It holds the return address only until the function makes a call of its
// own: the first bsr/jsr overwrites it, and the function's own return address then lives where its
// prologue saved it (on the stack) until the epilogue loads it back. A Step Out that runs to PR
// after a nested call returned targets an address inside the function it is in -- often the very
// instruction it is on, where it halts at once. What does know is a frame the emulator RECORDED
// when the call was made: its return address and the stack depth the call was made at. So this
// answers only from a confirmed innermost frame, and checks it against the registers: the return
// must be a plausible code address other than the PC, and the CPU's R15 must not be above the stack
// the call was made at (the callee runs below it -- give or take a delay slot's push or pop, which
// is why the comparison has slack). Anything else -- no shadow stack covering this frame, a stale
// one -- is "cannot recover", with the reason, rather than a guess that looks like an answer.
struct StepOutTarget
{
    bool        ok = false;
    uint32_t    returnAddress = 0;   // where the innermost frame returns to
    const char* why = "";            // when !ok: what is missing, for the user
};
StepOutTarget ChooseStepOutTarget(const std::vector<CallStackFrame>& frames, const se_sh2_regs& regs);

// The heading of the Call Stack panel's paused strip. Pausing is not a breakpoint hit: a frame-pause
// from the toolbar, a finished step and a watchpoint all leave the CPU paused too, and calling every
// one of them "BREAKPOINT HIT" sends the user looking for a breakpoint that does not exist.
// 'haltActive' is an instruction-level halt the emulator reported; without one the pause is the user's.
// 'watchpointArmed': an enabled memory watchpoint existed at the halt.
const char* StopBannerLabel(bool haltActive, bool fromStep, bool dmaWatch, bool userBreakpoint,
                            bool watchpointArmed);

// Whether the same halt is a breakpoint hit: an execution breakpoint, a memory watchpoint or a DMA
// watchpoint the user set stopped the CPU -- what StopBannerLabel names "... HIT". A finished step
// (Run to Here included), a frame pause and a halt nothing the app set explains are not. The SH-2
// Assembly panel tints the halted row red only for a hit, so red always means "your breakpoint".
bool StopIsBreakpointHit(bool haltActive, bool fromStep, bool dmaWatch, bool userBreakpoint,
                         bool watchpointArmed);

// True when 'addr' points into a region SH-2 code plausibly lives in (HWRAM / LWRAM /
// boot ROM), even-aligned. Exposed for the reconstructor + tests.
bool IsPlausibleCodeAddress(uint32_t addr);

// Decode whether the 16-bit big-endian opcode 'op' is an SH-2 call (bsr/bsrf/jsr).
bool IsSh2CallOpcode(uint16_t op);

}  // namespace sfe
