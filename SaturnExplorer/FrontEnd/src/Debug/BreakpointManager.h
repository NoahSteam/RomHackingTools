// BreakpointManager — the one place the app tracks breakpoints, shared by the
// Assembly gutter, the Watch "Break on..." menu, and (later) a Breakpoints panel.
// Emulator-agnostic: it just holds the set + a generation counter; a driver syncs
// the live emulator when the generation changes (Phase 4). No ImGui, no Yabause.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sfe
{

enum class BpKind
{
    Execution,       // SH-2 PC == address
    MemRead,         // read of [address, address+size)
    MemWrite,        // write of that range
    MemReadWrite     // either
};

struct Breakpoint
{
    uint64_t id = 0;
    BpKind   kind = BpKind::Execution;
    // 0 master, 1 slave. Meaningful for a future per-CPU memory watchpoint; unused for
    // Execution (always 0) — a PC breakpoint halts whichever SH-2 reaches it, so there is
    // nothing for this field to distinguish. See ToggleExecution/ExecutionAt below.
    int      cpu = 0;
    uint32_t address = 0;
    uint32_t size = 2;           // memory BPs: 1/2/4; execution: instruction (2)
    bool     enabled = true;
    // Optional guard (ConditionEval syntax, e.g. "r4 == 0x1234"). Evaluated client-side
    // when the emulator halts here: if it's false the client resumes without stopping, so
    // the break only "sticks" when the condition holds. Empty = unconditional. Execution
    // BPs only for now (a memory BP's halt PC is the accessor, not the watched address).
    std::string condition;
    // "Find what accesses this address": a memory watchpoint in log mode records the
    // accessing instruction + call stack and resumes instead of halting (client-side, like
    // 'condition'). Ignored for execution BPs.
    bool logAccess = false;
};

// Outcome of BreakpointManager::Edit. Anything but Ok leaves the manager untouched.
enum class EditResult
{
    Ok,
    NotFound,    // no breakpoint with that id
    Duplicate,   // another breakpoint already has this type/address/size
    Invalid      // odd execution address, zero size, or a range wrapping past 0xFFFFFFFF
};

class BreakpointManager
{
public:
    // Execution BPs are shared across both SH-2s: a PC breakpoint halts whichever CPU
    // reaches it (the emulator install hook and the wire protocol still carry a 'cpu' field,
    // but the Mednafen side ignores it for kind==Execution — see SsDbgAddExecBp). So there is
    // no "master's breakpoint" vs "slave's breakpoint" at the same address; keying these by
    // address alone is what makes that true instead of just documented. Do NOT add a cpu
    // parameter back here — that would let the Assembly panel's master and slave views each
    // toggle their own entry at the same PC, installing two wire descriptors for one address
    // (harmless to the emulator, which ignores the extra one, but a stale duplicate that
    // outlives a toggle) and would make the gutter dot only show up in the view that created it.
    //
    // Execution BP at 'addr': add if none present, remove if present. Returns true if a
    // breakpoint now exists there.
    bool ToggleExecution(uint32_t addr);
    // Execution BP at 'addr' that exists and is armed afterwards: added if none, enabled if it was
    // disabled, otherwise left exactly as it is (its condition included). For "Set ..." actions,
    // where choosing the item must never remove what the user already has.
    void EnableExecution(uint32_t addr);
    bool HasExecutionAt(uint32_t addr) const;
    const Breakpoint* ExecutionAt(uint32_t addr) const;
    // An execution breakpoint at 'addr' that is ARMED in the emulator (enabled), as opposed to one that
    // merely exists in the list. A halt at a PC is explained by the user's breakpoints only if one of
    // these is there; a disabled entry installs nothing.
    bool HasEnabledExecutionAt(uint32_t addr) const;

    // First enabled execution BP at 'addr' that carries a guard, ignoring cpu (a PC
    // breakpoint halts whichever SH-2 reaches the address). nullptr if none — the stop
    // handler uses this to decide whether a halt needs a client-side guard check.
    const Breakpoint* ConditionalExecutionAt(uint32_t addr) const;

    // Add a memory breakpoint (dedup by address+kind+size). Returns its id.
    uint64_t AddMemory(uint32_t addr, uint32_t size, BpKind rw);

    // The Access Log's logging watchpoint at addr/size/kind: a new memory breakpoint in log mode. Refused (0, with
    // 'why') when the user already has a breakpoint of that address, kind and size: AddMemory would hand back
    // THAT one, the watch would turn it from stopping the game into logging, and Stop would then delete it.
    uint64_t StartAccessWatch(uint32_t addr, uint32_t size, BpKind rw, std::string* why = nullptr);

    // Change an existing breakpoint's type, address and size in place (id, enabled state and list
    // position are kept). Execution: size is forced to 2, the address must be even, and no other
    // execution BP may sit there. Memory: size >= 1, the range must not wrap, and no other BP may
    // share address+kind+size. Moving to a memory kind clears 'condition'; moving to Execution
    // clears 'logAccess'; staying on the same kind keeps both. A no-op edit returns Ok without
    // touching the generation; a real change bumps it once.
    EditResult Edit(uint64_t id, BpKind kind, uint32_t address, uint32_t size);

    // A new, enabled breakpoint of any type (the Breakpoints panel's "Add Breakpoint..."), under
    // Edit's rules: Execution forces size 2 and an even address; memory needs size >= 1 and a range
    // that does not wrap; Duplicate when one with that type, address and size (for Execution, that
    // address) already exists, which is left as it is. On Ok, 'id' gets the new breakpoint's id.
    // NotFound is never returned.
    EditResult Add(BpKind kind, uint32_t address, uint32_t size, uint64_t* id = nullptr);

    void SetEnabled(uint64_t id, bool enabled);
    void SetCondition(uint64_t id, const std::string& cond);   // client-side guard; no re-sync
    void SetLogAccess(uint64_t id, bool on);                   // client-side log mode; no re-sync
    void Remove(uint64_t id);
    void Clear();

    // True when a halt at 'pc' should be treated as a logging-watchpoint access (recorded +
    // resumed) rather than a user break: no execution breakpoint owns this PC (shared across
    // both SH-2s) and every active memory watchpoint is a logging one. Mirrors
    // ConditionalExecutionAt — the stop handler asks one question, the manager owns the policy.
    bool IsAccessLogHalt(uint32_t pc) const;

    // Which kinds of enabled memory watchpoint could be behind a halt, given
    // 'mayHit(address, size, watchesRead, watchesWrite)' for whether the stopping instruction can
    // make an access of a kind the watchpoint cares about within its range. The stop event carries
    // one reason for an execution breakpoint and a watchpoint alike, so a halt at an address with
    // an execution breakpoint says nothing about whether a watchpoint was also hit; this is how the
    // handler asks, so that a false execution guard does not discard an independent watchpoint.
    struct WatchCauses
    {
        bool halting = false;   // a break-on-access watchpoint may have hit: the halt must stand
        bool logging = false;   // a "find what accesses" watchpoint may have hit: record it
    };
    template <class MayHit>
    WatchCauses WatchCausesFor(MayHit mayHit) const
    {
        WatchCauses c;
        for (const Breakpoint& b : mBps)
        {
            if (!b.enabled || b.kind == BpKind::Execution) continue;
            const bool read  = b.kind == BpKind::MemRead  || b.kind == BpKind::MemReadWrite;
            const bool write = b.kind == BpKind::MemWrite || b.kind == BpKind::MemReadWrite;
            if (!mayHit(b.address, b.size, read, write)) continue;
            (b.logAccess ? c.logging : c.halting) = true;
        }
        return c;
    }

    const std::vector<Breakpoint>& All() const { return mBps; }

    // Bumped on every mutation; a live driver re-sends the set when it changes.
    uint64_t Generation() const { return mGeneration; }

private:
    // True when >=1 enabled memory watchpoint is logging and none is halting (so a data-BP
    // halt can't be a real break-on-access — the stop event carries no data address to tell
    // mixed watchpoints apart). Used by IsAccessLogHalt.
    bool OnlyLoggingWatchpoints() const;

    // Keyed by address + kind + size, with no cpu arm. It had one that applied only to
    // Execution, which was the last place an execution breakpoint was matched per-CPU; with
    // that gone the parameter had no remaining reader, since the memory kinds never consulted
    // it. A per-CPU watchpoint would reintroduce it here, for those kinds only.
    Breakpoint* Find(uint32_t addr, BpKind kind, uint32_t size);
    // Edit's and Add's shared check of a type/address/size, ignoring the breakpoint 'self' (0 for
    // none: ids start at 1). Ok, Invalid or Duplicate.
    EditResult CheckPlacement(uint64_t self, BpKind kind, uint32_t address, uint32_t size) const;
    // The one place a breakpoint is appended (enabled, next id, generation bumped); callers check first.
    uint64_t Append(BpKind kind, uint32_t address, uint32_t size);
    std::vector<Breakpoint> mBps;
    uint64_t mNextId = 1;
    uint64_t mGeneration = 0;
};

}  // namespace sfe
