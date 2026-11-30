#include "Decompiler/Sh2FunctionFinder.h"

#include "Debug/Sh2Disasm.h"
#include "Disc/PathUtil.h"   // ReadWholeFile
#include "FileRead.h"
#include "FileWrite.h"
#include "AddressNameLine.h"
#include "StoreMerge.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace sfe
{
namespace decomp
{
namespace
{

const uint16_t kRts = 0x000B;
const uint16_t kRte = 0x002B;
const uint16_t kNop = 0x0009;

// How far a mov.w/mov.l @(disp,PC) can reach (disp8 x 4, plus the PC offset): the previous
// function's literals can only be this far past its last load.
const uint32_t kPcRelReach = 0x400;

// How many instructions after the scan's entry must decode before it is believed.
const int kValidateInstructions = 3;

std::string Hex8(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

// The literal address a PC-relative load at 'site' reads, as the instruction stream shows it
// (its own PC: not in a delay slot).
bool PcRelLiteral(uint32_t site, uint16_t op, uint32_t& address, uint32_t& size)
{
    const DisassembledInstruction ins = Sh2Decode(site, op);
    if (ins.PcRel == Sh2PcRel::Word)
    {
        address = site + 4 + ins.PcRelDisp;
        size = 2;
        return true;
    }
    if (ins.PcRel == Sh2PcRel::Long)
    {
        address = ((site + 4) & ~3u) + ins.PcRelDisp;
        size = 4;
        return true;
    }
    return false;
}

// The value a mov.l @(disp,PC),rN loaded into rN in the instructions just before 'site', believed
// only when every instruction in between provably leaves rN alone. SH-2 encodes its register
// operands in bits 8-11 and 4-7, so one naming rN in either may change it (a destination, or @rN+ /
// @-rN); r0 is also written implicitly by mova, the GBR-relative and #imm-to-r0 forms (0xCxxx) and
// mov.b/mov.w @(disp,rM),r0 (0x8xxx); and a branch or call in between means the load may not even
// have run. Anything of that kind ends the search with no answer.
bool LiteralInRegister(const MemorySnapshot& snap, uint32_t site, unsigned n, uint32_t& value)
{
    for (int back = 1; back <= 8; ++back)
    {
        const uint32_t q = site - 2 * back;
        uint16_t prev = 0;
        if (!snap.ReadU16(q, prev)) return false;
        uint32_t lit = 0, size = 0;
        if ((prev & 0xF000u) == 0xD000u && ((prev >> 8) & 0xF) == n && PcRelLiteral(q, prev, lit, size))
            return snap.ReadU32(lit, value);
        const DisassembledInstruction ins = Sh2Decode(q, prev);
        if (!ins.IsValid || ins.IsBranch || ins.HasDelaySlot) return false;
        if (((prev >> 8) & 0xF) == n || ((prev >> 4) & 0xF) == n) return false;
        const unsigned hi = prev >> 12;
        if (n == 0 && (hi == 0x8 || hi == 0xC)) return false;
    }
    return false;
}

// How many instructions a reachability walk visits before giving up with no answer.
const size_t kMaxReachInstructions = 4096;

enum class Reach { Yes, No, Unknown };

// Whether flow from 'from' gets to the instruction at 'to', followed the way the decompiler's flow
// is: both ways of a conditional branch, over calls (taken to return), never past rts/rte. A jump
// the code does not resolve (braf, or jmp @rN not loaded from a literal: a switch, perhaps) or
// bytes that do not decode leave it Unknown unless 'to' is reached some other way. A jmp @rN to a
// literal address between 'from' and 'to' is a far branch within the function (past bra's reach);
// anywhere else it is a tail call, which ends the path. Flow is not followed through 'avoid'.
Reach Reaches(const MemorySnapshot& snap, uint32_t from, uint32_t to, uint32_t avoid = 1)
{
    std::set<uint32_t> seen;
    std::vector<uint32_t> work{ from };
    bool unknown = false;
    while (!work.empty())
    {
        const uint32_t p = work.back();
        work.pop_back();
        if (!seen.insert(p).second) continue;
        if (seen.size() > kMaxReachInstructions) return Reach::Unknown;
        if (p == avoid && p != from) continue;
        if (p == to) return Reach::Yes;
        uint16_t op = 0;
        if (!snap.ReadU16(p, op))
        {
            unknown = true;
            continue;
        }
        const DisassembledInstruction ins = Sh2Decode(p, op);
        if (!ins.IsValid)
        {
            unknown = true;
            continue;
        }
        uint32_t next = p + 2;
        if (ins.HasDelaySlot)
        {
            if (p + 2 == to) return Reach::Yes;
            next = p + 4;
        }
        if (ins.IsReturn) continue;
        if (ins.IsCall)
        {
            work.push_back(next);
            continue;
        }
        if (ins.IsBranch)
        {
            uint32_t t = 0, c = 0;
            if (ins.HasBranchTarget) work.push_back(ins.BranchTarget);
            else if ((op & 0xF0FFu) == 0x402Bu && LiteralInRegister(snap, p, (op >> 8) & 0xF, t))
            {
                if (CanonicalAddress(t, c) && c >= std::min(from, to) && c <= std::max(from, to)) work.push_back(c);
            }
            else
                unknown = true;
            if (ins.IsConditional) work.push_back(next);
            continue;
        }
        work.push_back(next);
    }
    return unknown ? Reach::Unknown : Reach::No;
}

// Whether the halfword at q is a word some PC-relative load before it reads.
bool LiteralWord(const MemorySnapshot& snap, uint32_t q, uint32_t floor)
{
    const uint32_t from = q - floor > kPcRelReach ? q - kPcRelReach : floor;
    for (uint32_t x = from; x < q; x += 2)
    {
        uint16_t op = 0;
        uint32_t lit = 0, size = 0;
        if (snap.ReadU16(x, op) && PcRelLiteral(x, op, lit, size) && q >= lit && q < lit + size) return true;
    }
    return false;
}

// Whether the halfword at q is data: a literal (the constant 11 in a literal pool reads as rts),
// or an rts whose delay slot could not be one.
bool DataNotReturn(const MemorySnapshot& snap, uint32_t q, uint32_t floor)
{
    if (LiteralWord(snap, q, floor)) return true;
    uint16_t slot = 0;
    if (!snap.ReadU16(q + 2, slot)) return false;   // the region's last word: nothing says otherwise
    const DisassembledInstruction s = Sh2Decode(q + 2, slot);
    return !s.IsValid || s.IsBranch || s.HasDelaySlot;
}

// How many returns (rts/rte that are not data) lie in [lo, hi).
int ReturnsBetween(const MemorySnapshot& snap, uint32_t lo, uint32_t hi)
{
    int n = 0;
    for (uint32_t q = lo; q + 2 <= hi; q += 2)
    {
        uint16_t w = 0;
        if (snap.ReadU16(q, w) && (w == kRts || w == kRte) && !DataNotReturn(snap, q, lo)) ++n;
    }
    return n;
}

// A word a jump table may hold: a 16-bit offset to a case (braf, or added to the table's base), so
// small either way. Function prologues (mov.l rN,@-r15, sts.l pr,@-r15, add #-n,r15) are not.
bool TableOffset(uint16_t w)
{
    return w < 0x1000u || w >= 0xF000u;
}

int Confidence(EntrySource s)
{
    switch (s)
    {
    case EntrySource::User: return 100;
    case EntrySource::Symbol: return 90;
    case EntrySource::CallSite: return 80;
    case EntrySource::RtsScan: return 60;
    case EntrySource::Callee: return 70;
    default: return 0;
    }
}

}  // namespace

const char* EntrySourceName(EntrySource source)
{
    switch (source)
    {
    case EntrySource::User: return "user-set entry";
    case EntrySource::Symbol: return "symbol";
    case EntrySource::CallSite: return "call-site target";
    case EntrySource::RtsScan: return "rts scan";
    case EntrySource::Callee: return "callee";
    default: return "none";
    }
}

namespace
{

// The first instruction after the unconditional transfer at p (rts, or a jump) and its delay slot:
// past the previous function's literal pool, a jump table it addresses with mova, and nop/zero
// padding. False when that runs past 'a'. A mova table has no stated length, so its end is a guess
// ('guessed'): words read as table entries for as long as they look like them.
bool SkipToCode(const MemorySnapshot& snap, uint32_t p, uint32_t floor, uint32_t a, uint32_t& c, bool& guessed)
{
    std::vector<std::pair<uint32_t, uint32_t>> literals;   // [lo, hi)
    std::set<uint32_t> tables;
    const uint32_t from = p - floor > kPcRelReach ? p - kPcRelReach : floor;
    for (uint32_t q = from; q <= p + 2; q += 2)
    {
        uint16_t op = 0;
        if (!snap.ReadU16(q, op)) continue;
        uint32_t lit = 0, size = 0;
        if (PcRelLiteral(q, op, lit, size) && lit >= p + 4) literals.emplace_back(lit, lit + size);
        const DisassembledInstruction ins = Sh2Decode(q, op);
        if (ins.PcRel == Sh2PcRel::Mova)
        {
            const uint32_t t = ((q + 4) & ~3u) + ins.PcRelDisp;
            if (t >= p + 4) tables.insert(t);
        }
    }
    c = p + 4;
    bool inTable = false;
    for (;;)
    {
        uint16_t w = 0;
        if (c > a || !snap.ReadU16(c, w)) break;
        bool literal = false;
        for (const auto& l : literals)
            if (c >= l.first && c < l.second) literal = true;
        if (literal || w == kNop || w == 0x0000)
        {
            c += 2;
            continue;
        }
        inTable = inTable || tables.count(c) != 0;
        if (inTable)
        {
            // Entries are case addresses (32-bit, into captured memory) or offsets (16-bit, small).
            uint32_t v = 0, canonical = 0;
            if ((c & 3) == 0 && snap.ReadU32(c, v) && (v & 1) == 0 && CanonicalAddress(v, canonical) &&
                snap.RegionAt(canonical))
            {
                c += 4;
                guessed = true;
                continue;
            }
            if (TableOffset(w))
            {
                c += 2;
                guessed = true;
                continue;
            }
        }
        break;
    }
    return c <= a;
}

bool DecodesAsCode(const MemorySnapshot& snap, uint32_t c)
{
    for (int i = 0; i < kValidateInstructions; ++i)
    {
        uint16_t op = 0;
        if (!snap.ReadU16(c + 2 * i, op) || !Sh2Decode(c + 2 * i, op).IsValid) return false;
    }
    return true;
}

// The first function prologue in [from, a] whose code provably reaches 'a': mov.l rN,@-r15 or sts.l pr,@-r15
// (what a compiler opens a function with), three instructions that decode, and flow to the address. Used when what
// follows the scan's rts is not code (strings, a table) or never reaches 'a': the function before the address may then
// end in a loop or a call that does not return, so no rts or tail jump marks where it stops, and the prologue is the
// entry. A prologue in the middle of a function does not reach 'a' unless the function does. A word some PC-relative load
// reads is a literal, not a prologue, however it decodes: a constant such as 0x2F866EF3 reads as a push and can flow on
// into the real function after the pool, which would put the entry inside the pool.
bool PrologueReaching(const MemorySnapshot& snap, uint32_t from, uint32_t a, uint32_t floor, uint32_t& found)
{
    for (uint32_t q = from; q <= a; q += 2)
    {
        uint16_t w = 0;
        if (!snap.ReadU16(q, w)) break;
        const bool prologue = (w & 0xFF0Fu) == 0x2F06u || w == 0x4F22u;
        if (prologue && !LiteralWord(snap, q, floor) && DecodesAsCode(snap, q) && Reaches(snap, q, a) == Reach::Yes)
        {
            found = q;
            return true;
        }
    }
    return false;
}

// The first address in [from, a] where code starts right after data and provably runs to 'a': the
// start of a function that follows a literal pool or table the scan could not skip, and that has no
// prologue (a leaf, or one entered only through a pointer). 'from' is the first word the scan could
// not read as code. A candidate is 'from' itself or a word right after data -- one that does not
// decode, or one a PC-relative load reads -- since code that something before it falls into is not a
// start (otherwise the address itself, which always "reaches" itself, would be its own entry). It
// must decode for kValidateInstructions, not be a literal itself, and its flow must reach 'a'
// (Reach::Yes: Unknown is not enough). A data word that decodes usually runs into one that does not,
// which leaves its flow Unknown; data that decodes all the way into the function would be taken for
// its first instructions, so the caller reports the answer with a doubt. At most
// kMaxDataCandidates walks are tried.
const int kMaxDataCandidates = 64;
bool CodeAfterDataReaching(const MemorySnapshot& snap, uint32_t from, uint32_t a, uint32_t floor, uint32_t& found)
{
    if (from > a) return false;
    // Which words of [lo, a] a PC-relative load reads: what LiteralWord answers, but worked out in one
    // pass. Asking LiteralWord per word decodes the kPcRelReach bytes before each one, and a long run
    // of data after an rts (a table, cleared memory) made that a second-long stall on the UI thread.
    const uint32_t lo = from - floor >= 2 ? from - 2 : from;
    std::vector<uint8_t> literal((a - lo) / 2 + 1, 0);
    for (uint32_t x = lo - floor > kPcRelReach ? lo - kPcRelReach : floor; x < a; x += 2)
    {
        uint16_t op = 0;
        uint32_t lit = 0, size = 0;
        if (!snap.ReadU16(x, op) || !PcRelLiteral(x, op, lit, size)) continue;
        for (uint32_t w = lit & ~1u; w < lit + size; w += 2)
            if (w > x && w - x <= kPcRelReach && w >= lo && w <= a) literal[(w - lo) / 2] = 1;
    }
    auto isLiteral = [&](uint32_t q) { return literal[(q - lo) / 2] != 0; };

    int tried = 0;
    for (uint32_t q = from; q <= a && tried < kMaxDataCandidates; q += 2)
    {
        uint16_t w = 0;
        if (!snap.ReadU16(q, w)) break;
        if (isLiteral(q) || !DecodesAsCode(snap, q)) continue;
        if (q != from)
        {
            uint16_t prev = 0;
            if (!snap.ReadU16(q - 2, prev)) continue;
            const bool afterData = !Sh2Decode(q - 2, prev).IsValid || isLiteral(q - 2);
            if (!afterData) continue;
        }
        ++tried;
        if (Reaches(snap, q, a) == Reach::Yes)
        {
            found = q;
            return true;
        }
    }
    return false;
}

}  // namespace

bool RtsScanEntry(const MemorySnapshot& snap, uint32_t address, uint32_t& entry, std::string* why, std::string* doubt)
{
    uint32_t a = 0;
    if (!CanonicalAddress(address, a, why)) return false;
    a &= ~1u;
    const MemoryRegion* region = snap.RegionAt(a);
    if (!region)
    {
        if (why) *why = Hex8(a) + " is not in captured memory";
        return false;
    }
    const uint32_t floor = a - region->base > kMaxFunctionSpan ? a - kMaxFunctionSpan : region->base;

    // The previous return: rts/rte at p, its delay slot at p+2, so the next function can start
    // at p+4. An rts whose slot is the address itself still belongs to the address's function.
    // Candidates p run from a - 4 (so the slot at p + 2 is still before the address) down to the
    // floor itself, inclusive. A word that only reads as rts -- a literal, or one with no possible
    // delay slot after it -- is passed over.
    uint32_t p = 0;
    bool found = false;
    if (a - floor >= 4)
    {
        for (uint32_t q = a - 4;; q -= 2)
        {
            uint16_t w = 0;
            if (!snap.ReadU16(q, w)) break;
            if ((w == kRts || w == kRte) && !DataNotReturn(snap, q, floor))
            {
                p = q;
                found = true;
                break;
            }
            if (q < floor + 2) break;
        }
    }
    if (!found)
    {
        if (why) *why = "no rts within " + Hex8(kMaxFunctionSpan) + " bytes before " + Hex8(a);
        return false;
    }

    uint32_t c = 0;
    bool guessed = false;
    if (!SkipToCode(snap, p, floor, a, c, guessed))
    {
        if (why) *why = Hex8(a) + " is padding or a literal pool after the function ending at " + Hex8(p + 2);
        return false;
    }
    if (!DecodesAsCode(snap, c))
    {
        uint32_t pe = 0;
        if (PrologueReaching(snap, p + 4, a, floor, pe))
        {
            entry = pe;
            if (doubt)
                *doubt = "what follows the rts at " + Hex8(p) + " is data; the entry is the first function prologue from there whose code reaches " +
                         Hex8(a);
            return true;
        }
        // No prologue: a leaf, or a function entered only through a pointer. The start is then the
        // first address past the data whose code provably runs to the address.
        if (CodeAfterDataReaching(snap, c, a, floor, pe))
        {
            entry = pe;
            if (doubt)
                *doubt = "what follows the rts at " + Hex8(p) + " is data; the entry is the first address after it whose code reaches " +
                         Hex8(a);
            return true;
        }
        if (why) *why = "what follows the rts at " + Hex8(p) + " does not decode as code";
        return false;
    }
    std::string d;
    if (guessed) d = "the jump table after the rts at " + Hex8(p) + " has no stated end; the entry is a guess";

    // The previous function need not end in rts: it can end in a tail jump (jmp @rN, bra, braf), so
    // the code after the rts can be a whole function before the address's own. If it provably never
    // gets to the address, the entry is after the first such jump whose code does.
    if (Reaches(snap, c, a) == Reach::No)
    {
        bool moved = false;
        for (uint32_t q = c; q + 4 <= a && !moved; q += 2)
        {
            uint16_t op = 0;
            if (!snap.ReadU16(q, op)) break;
            const DisassembledInstruction ins = Sh2Decode(q, op);
            if (!ins.IsValid || !ins.IsBranch || ins.IsCall || ins.IsConditional || !ins.HasDelaySlot) continue;
            uint32_t c2 = 0;
            bool guessed2 = false;
            if (!SkipToCode(snap, q, floor, a, c2, guessed2) || !DecodesAsCode(snap, c2)) continue;
            if (Reaches(snap, c2, a) != Reach::Yes) continue;
            d = "the code after the rts at " + Hex8(p) + " never reaches " + Hex8(a) + "; the entry is after the jump at " + Hex8(q);
            c = c2;
            moved = true;
        }
        uint32_t pe = 0;
        if (!moved && PrologueReaching(snap, c, a, floor, pe))
        {
            d = "the code after the rts at " + Hex8(p) + " never reaches " + Hex8(a) +
                "; the entry is the first function prologue after it whose code does";
            c = pe;
            moved = true;
        }
        if (!moved) d = "the code from " + Hex8(c) + " (after the rts at " + Hex8(p) + ") never reaches " + Hex8(a);
    }
    // Code before the rts that branches past it, into what the scan takes for the next function:
    // the rts is then as likely an early return inside one function. (A bra reaches 4 KiB back.)
    if (d.empty())
    {
        const uint32_t lo = p - floor > 0x1000u ? p - 0x1000u : floor;
        for (uint32_t q = lo; q < p && d.empty(); q += 2)
        {
            uint16_t op = 0;
            if (!snap.ReadU16(q, op)) continue;
            const DisassembledInstruction ins = Sh2Decode(q, op);
            if (!ins.IsValid || !ins.HasBranchTarget || ins.IsCall) continue;
            // A literal-pool word that only reads as a branch is not one.
            if (ins.BranchTarget > p + 2 && ins.BranchTarget <= a && !LiteralWord(snap, q, lo))
                d = "the branch at " + Hex8(q) + " jumps past the rts at " + Hex8(p) + " to " + Hex8(ins.BranchTarget) +
                    ": the rts may be an early return in a function that starts before it";
        }
    }
    entry = c;
    if (doubt) *doubt = d;
    return true;
}

bool CallTargetAt(const MemorySnapshot& snap, uint32_t site, uint32_t& target)
{
    uint16_t op = 0;
    if (!snap.ReadU16(site, op)) return false;
    const DisassembledInstruction call = Sh2Decode(site, op);
    if (!call.IsCall) return false;
    uint32_t t = 0;
    if (call.HasBranchTarget)   // bsr
        t = call.BranchTarget;
    else if ((op & 0xF0FFu) == 0x400Bu)   // jsr @rN
    {
        // A missed name costs nothing, a wrong one sends the user to the wrong function.
        if (!LiteralInRegister(snap, site, (op >> 8) & 0xF, t)) return false;
    }
    else
        return false;
    return CanonicalAddress(t, target);
}

std::vector<uint32_t> CallTargetsFromListing(const MemorySnapshot& snap, uint32_t entry, uint32_t end)
{
    std::set<uint32_t> targets;
    for (uint32_t a = entry & ~1u; a < end; a += 2)
    {
        uint32_t t = 0;
        if (CallTargetAt(snap, a, t)) targets.insert(t);
    }
    return std::vector<uint32_t>(targets.begin(), targets.end());
}

EntryGuess FindFunctionContaining(const MemorySnapshot& snap, uint32_t address, const FinderHints& hints)
{
    EntryGuess g;
    uint32_t a = 0;
    if (!CanonicalAddress(address, a, &g.why)) return g;
    a &= ~1u;

    // The nearest known entry at or below the address, within the span. On a tie the more
    // trusted source names it.
    bool haveKnown = false;
    uint32_t known = 0;
    EntrySource knownSource = EntrySource::None;
    auto consider = [&](const std::set<uint32_t>& set, EntrySource source) {
        for (uint32_t e : set)
        {
            uint32_t c = 0;
            if (!CanonicalAddress(e, c) || c > a || a - c > kMaxFunctionSpan) continue;
            if (!haveKnown || c > known)
            {
                haveKnown = true;
                known = c;
                knownSource = source;
            }
        }
    };
    // Least trusted first, so that a more trusted source with the same entry replaces it below.
    consider(hints.callees, EntrySource::Callee);
    consider(hints.callSiteTargets, EntrySource::CallSite);
    consider(hints.symbols, EntrySource::Symbol);
    consider(hints.userEntries, EntrySource::User);
    auto rename = [&](const std::set<uint32_t>& set, EntrySource source) {
        for (uint32_t e : set)
        {
            uint32_t c = 0;
            if (haveKnown && CanonicalAddress(e, c) && c == known) knownSource = source;
        }
    };
    rename(hints.callSiteTargets, EntrySource::CallSite);
    rename(hints.symbols, EntrySource::Symbol);
    rename(hints.userEntries, EntrySource::User);

    uint32_t scanned = 0;
    std::string scanWhy, scanDoubt;
    const bool haveScan = RtsScanEntry(snap, a, scanned, &scanWhy, &scanDoubt);

    // An rts between a known entry and the address is either that function's end (the address is
    // in a later one) or an early return inside it. Flow from the entry says which: if it provably
    // never gets to the address, a later function. If it does, the known entry is kept -- but a
    // path that only gets there through the scan's entry, just after the rts, is a conditional
    // tail call into a later function as much as an early return, and that is said. When flow
    // cannot tell (a switch it cannot follow), the known entry -- a real function start -- is kept
    // only if that rts is the one return in between; past several, the scan answers.
    //
    // Only a user-set start is taken on trust. Any other known entry is kept only when its flow
    // does not provably stop short of the address, also when the scan has no answer. (Shining
    // Force III: a function 0x99C bytes back, which returns after 12 instructions, was taken for the
    // one holding the address because the data after the nearest rts did not decode.)
    bool useKnown = false;
    std::string knownRefused;
    if (haveKnown && knownSource == EntrySource::User)
        useKnown = true;
    else if (haveKnown && (!haveScan || known >= scanned))
    {
        useKnown = Reaches(snap, known, a) != Reach::No;
        if (!useKnown) knownRefused = "the nearest known entry, " + Hex8(known) + ", never reaches " + Hex8(a);
    }
    else if (haveKnown)
    {
        const Reach r = Reaches(snap, known, a);
        if (r == Reach::Yes)
        {
            useKnown = true;
            if (Reaches(snap, known, a, scanned) != Reach::Yes)
                g.doubt = "flow from " + Hex8(known) + " gets to " + Hex8(a) + " only through " + Hex8(scanned) +
                          ", just after an rts: an early return, or a branch into a function starting there";
        }
        else if (r == Reach::Unknown && ReturnsBetween(snap, known, scanned) <= 1)
        {
            useKnown = true;
            g.doubt = "an rts before " + Hex8(a) + " may end this function; if so, " + Hex8(a) +
                      " is in one starting at " + Hex8(scanned);
        }
    }
    if (useKnown)
    {
        g.ok = true;
        g.entry = known;
        g.source = knownSource;
    }
    else if (haveScan)
    {
        g.ok = true;
        g.entry = scanned;
        g.source = EntrySource::RtsScan;
        g.doubt = scanDoubt;
    }
    else
    {
        g.why = knownRefused.empty() ? scanWhy : scanWhy + "; " + knownRefused;
        return g;
    }
    g.confidence = Confidence(g.source);
    if (!g.doubt.empty()) g.confidence -= 20;
    // A boundary found only by scanning is a guess however well it decodes: nothing proves the rts
    // ends a function rather than returning early from one. Said, so it is never shown as settled.
    if (g.source == EntrySource::RtsScan && g.doubt.empty())
        g.doubt = "guessed from the previous rts; no symbol, call or user entry confirms it";
    return g;
}

const char* const FunctionBounds::kDefaultFile = "saturn_function_bounds.txt";

void FunctionBounds::SetEntry(uint32_t address)
{
    uint32_t c = 0;
    if (CanonicalAddress(address, c) && mEntries.insert(c).second) ++mGeneration;
}

void FunctionBounds::ClearEntry(uint32_t address)
{
    uint32_t c = 0;
    if (CanonicalAddress(address, c) && mEntries.erase(c)) ++mGeneration;
}

// The largest bounds file read. An entry is nine bytes: 4 MiB is some 460,000 of them.
static const size_t kMaxBoundsFileBytes = 4u * 1024u * 1024u;

namespace
{
// A bounds line: an address (AddressNameLine.h's rule) with anything after white space as a remark, in memory (CanonicalAddress).
// 'kind': 0 = comment or blank, 1 = entry, 2 = a line that is not an entry (skipped and counted).
int ClassifyBoundsLine(const std::string& line, uint32_t& canonical)
{
    size_t b = 0;
    while (b < line.size() && std::isspace(static_cast<unsigned char>(line[b]))) ++b;
    if (b >= line.size() || line[b] == ';' || line[b] == '#' || (line[b] == '/' && b + 1 < line.size() && line[b + 1] == '/')) return 0;
    size_t e = b;
    while (e < line.size() && !std::isspace(static_cast<unsigned char>(line[e]))) ++e;
    uint32_t v = 0;
    if (!ParseAddressWord(line, b, e, v, true)) return 2;   // strict: eight digits or 0x (A9-45)
    // An address the CPU does not see as memory (the on-chip registers, FFFFFE10) is not a function start: counted, not dropped quietly (A9-21).
    return CanonicalAddress(v, canonical) ? 1 : 2;
}
}  // namespace

bool FunctionBounds::Load(const std::string& path, std::string* error)
{
    mSkipped = mFirstSkipped = 0;
    std::string text;
    std::string why;
    switch (ReadFileCapped(path, kMaxBoundsFileBytes, text))
    {
    case CappedRead::Ok: break;
    case CappedRead::Missing: mEntries.clear(); ++mGeneration; mBase.clear(); mBasePath = path; mRefusedWhy.clear(); return true;   // no file is no corrections
    case CappedRead::TooLarge: why = path + " is larger than " + std::to_string(kMaxBoundsFileBytes >> 20) + " MiB; not read"; break;
    case CappedRead::NotRegular: why = path + " is not a regular file; not read"; break;
    case CappedRead::Unreadable: why = "could not read " + path; break;
    }
    if (!why.empty())
    {
        mBasePath = path;
        mRefusedWhy = path + " was refused (" + why + ")";   // no save may replace it (A9-19)
        if (error) *error = why;
        return false;
    }
    mRefusedWhy.clear();
    // A line is "<address>" with anything after white space (a remark), or a comment (; # // or blank); see ClassifyBoundsLine.
    std::set<uint32_t> entries;
    size_t lineNo = 0;
    for (const std::string& line : SplitLines(text))
    {
        ++lineNo;
        uint32_t c = 0;
        const int k = ClassifyBoundsLine(line, c);
        if (k == 1) entries.insert(c);
        else if (k == 2 && !mSkipped++) mFirstSkipped = lineNo;
    }
    mEntries = std::move(entries);
    ++mGeneration;
    mBase = mEntries;
    mBasePath = path;
    return true;
}

bool FunctionBounds::Save(const std::string& path, std::string* error) const
{
    // Only this session's changes, on the file as it is now (StoreMerge.h). The base is the file this object loaded.
    const bool same = path == mBasePath;
    AddressMap base, cur;
    if (same) for (uint32_t a : mBase) base[a] = std::string();
    for (uint32_t a : mEntries) cur[a] = std::string();
    auto classify = [](const std::string& line, uint32_t& a) { return ClassifyBoundsLine(line, a) == 1; };
    auto format = [](uint32_t a, const std::string&) {
        char b[16];
        std::snprintf(b, sizeof b, "%08X\n", a);
        return std::string(b);
    };
    const bool ok = SaveStore(path, "The function starts", same ? mRefusedWhy : std::string(), kMaxBoundsFileBytes, base, cur, classify, format,
                              "; Function entries set by hand (Saturn Explorer, SH-2 Pseudocode)\n", error);
    if (ok && same)
    {
        mBase.clear();
        for (const auto& kv : base) mBase.insert(kv.first);
    }
    return ok;
}

}  // namespace decomp
}  // namespace sfe
