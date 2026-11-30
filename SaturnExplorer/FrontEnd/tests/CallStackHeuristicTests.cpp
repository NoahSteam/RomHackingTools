// What the heuristic reconstructor claims to know, and what it does not.
//
// The stack walk recovers return addresses. A return address is inside the *caller*, four bytes
// past the call -- not at the callee's entry point -- so the reconstructor used to fill
// functionAddress with it and the UI named the frame "sub_06XXXXXX" after an address that is not
// a function start (CPU-03). The entry point is recoverable from a `bsr disp`, which encodes its
// target, and is not recoverable from a `jsr @Rn` or `bsrf Rn`, where it was in a register the
// stack image no longer holds.
#include <string>
#include "Debug/CallStack.h"
#include "WorkFiles.h"

#include <cstdio>
#include <map>
#include <vector>

namespace {

int gFailures = 0;

void Check(bool ok, const char* what, int line)
{
    if (ok) return;
    std::printf("CHECK failed at line %d: %s\n", line, what);
    ++gFailures;
}

#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

// A sparse big-endian memory: only what a test writes is readable, so an unwritten address
// fails the read exactly as an unmapped one does on the real backend.
class FakeMemory : public sfe::IMemoryBackend
{
public:
    bool Connected() const override { return true; }

    void PutU32(uint32_t address, uint32_t value)
    {
        for (int i = 0; i < 4; ++i)
            mBytes[address + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
    }
    void PutU16(uint32_t address, uint16_t value)
    {
        mBytes[address]     = static_cast<uint8_t>(value >> 8);
        mBytes[address + 1] = static_cast<uint8_t>(value);
    }

    std::vector<sfe::MemoryReadResult> ReadMemoryBatch(
        const std::vector<sfe::MemoryReadRequest>& requests) override
    {
        std::vector<sfe::MemoryReadResult> out;
        out.reserve(requests.size());
        for (const sfe::MemoryReadRequest& r : requests)
        {
            sfe::MemoryReadResult res;
            // A batch read of a span is served with zeroes where nothing was written -- the real
            // backend returns the whole region too. A read whose *first* byte is unwritten is
            // the "unmapped" case and fails, which is how the opcode probes are made to fail.
            if (mBytes.count(r.address) == 0 && r.size <= 4)
            {
                res.success = false;
                res.error = "unmapped";
            }
            else
            {
                res.success = true;
                res.bytes.resize(r.size);
                for (uint32_t i = 0; i < r.size; ++i)
                {
                    auto it = mBytes.find(r.address + i);
                    res.bytes[i] = (it == mBytes.end()) ? 0 : it->second;
                }
            }
            out.push_back(res);
        }
        return out;
    }

private:
    std::map<uint32_t, uint8_t> mBytes;
};

const uint32_t kSp  = 0x06040000;   // HWRAM, so the walked words are plausible code addresses
const uint32_t kRet = 0x06001000;

se_sh2_regs Regs()
{
    se_sh2_regs regs{};
    regs.pc = 0x06002000;
    regs.pr = 0x06003000;
    regs.r[15] = kSp;
    return regs;
}

// `bsr disp` encodes its target: site + 4 + (sign-extended disp * 2).
void TestBsrCallSiteYieldsRealEntryPoint()
{
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    // disp = +0x10 -> target = (kRet - 4) + 4 + 0x20
    mem.PutU16(kRet - 4, static_cast<uint16_t>(0xB000u | 0x0010u));

    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& frames = cs.Frames(0);
    CHECK(frames.size() == 2);
    if (frames.size() < 2) return;

    const sfe::CallStackFrame& fr = frames[1];
    CHECK(fr.confidence == sfe::FrameConfidence::Probable);
    CHECK(fr.functionKnown);
    CHECK(fr.functionAddress == kRet + 0x20);
    CHECK(fr.returnAddress == kRet);
    CHECK(fr.currentAddress == Regs().pr);   // resumes where frame #0 returns, not at its own return
}

// A negative displacement -- the common shape, a call backwards to a helper.
void TestBsrBackwardsDisplacement()
{
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, static_cast<uint16_t>(0xB000u | 0x0FF0u));   // disp = -16

    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& frames = cs.Frames(0);
    CHECK(frames.size() == 2);
    if (frames.size() < 2) return;
    CHECK(frames[1].functionKnown);
    CHECK(frames[1].functionAddress == kRet - 32);
}

// `jsr @Rn` called through a register. The frame is still a real frame -- the opcode confirms
// the return address -- but nothing here knows where it went, and saying kRet would be naming a
// function after an address four bytes past a call instruction in someone else's body.
void TestJsrLeavesEntryPointUnknown()
{
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0x430Bu);   // jsr @R3

    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& frames = cs.Frames(0);
    CHECK(frames.size() == 2);
    if (frames.size() < 2) return;

    const sfe::CallStackFrame& fr = frames[1];
    CHECK(fr.confidence == sfe::FrameConfidence::Probable);
    CHECK(!fr.functionKnown);
    CHECK(fr.functionAddress == 0);
    CHECK(fr.currentAddress == Regs().pr);   // still navigable, just not as an entry point
}

// `bsrf Rn` adds a register to PC, so it is in the same position as jsr.
void TestBsrfLeavesEntryPointUnknown()
{
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0x0203u);   // bsrf R2

    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& frames = cs.Frames(0);
    CHECK(frames.size() == 2);
    if (frames.size() < 2) return;
    CHECK(!frames[1].functionKnown);
}

// Frame #0 is where execution stopped, which is not where its function began either. PC is
// reported as the address the frame is at; the entry point is left unclaimed.
void TestFrameZeroDoesNotClaimAnEntryPoint()
{
    FakeMemory mem;
    sfe::CallStack cs;
    const se_sh2_regs regs = Regs();
    cs.Reconstruct(0, regs, mem);
    const std::vector<sfe::CallStackFrame>& frames = cs.Frames(0);
    CHECK(!frames.empty());
    if (frames.empty()) return;
    CHECK(frames[0].confidence == sfe::FrameConfidence::Confirmed);
    CHECK(!frames[0].functionKnown);
    CHECK(frames[0].currentAddress == regs.pc);
    CHECK(frames[0].returnAddress == regs.pr);
}

// Frame #0 takes the function the name store says the PC is in -- a loaded symbol file or a user
// rename -- so it is labelled, navigated and renamed like the caller frames (App::FrameLabel names a
// frame NameOf(functionAddress) once functionKnown). Reported from the app: PC at a symbol's exact
// address, frame #0 still read "at 06002000".
std::string LabelOf(const sfe::CallStackFrame& f, const sfe::FunctionNames& names)
{
    return f.functionKnown ? names.NameOf(f.functionAddress) : std::string("unnamed");
}

void TestFrameZeroNamedWhenPcIsAtASymbol()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc, "Main_Loop");
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    cs.ResolveCurrentFrame(0, names, mem);
    const sfe::CallStackFrame& f0 = cs.Frames(0).front();
    CHECK(f0.functionKnown);
    CHECK(f0.functionAddress == Regs().pc);
    CHECK(LabelOf(f0, names) == "Main_Loop");
    CHECK(f0.currentAddress == Regs().pc);        // still the PC the stack was built from
    CHECK(f0.returnAddress == Regs().pr);
    CHECK(!f0.returnRecorded);                    // naming it does not make PR a recorded return
    CHECK(f0.confidence == sfe::FrameConfidence::Confirmed);
}

void TestFrameZeroNamedWhenPcIsInsideANamedFunction()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc - 0x120, "Update");    // entry below the PC
    names.Rename(Regs().pc - 0x4000, "Far");      // an older symbol must not win
    names.Rename(Regs().pc + 0x10, "Later");      // one above the PC is a different function
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    cs.ResolveCurrentFrame(0, names, mem);
    const sfe::CallStackFrame& f0 = cs.Frames(0).front();
    CHECK(f0.functionKnown);
    CHECK(f0.functionAddress == Regs().pc - 0x120);
    CHECK(LabelOf(f0, names) == "Update");
    CHECK(f0.currentAddress == Regs().pc);        // "At" stays the PC, "Func" is the entry
}

// A name has no size. With a partial map, the nearest name below the PC may be an earlier
// function's: its return lies between that entry and the PC. Frame #0 must then stay unnamed, so
// its Decompile / Go to Function / Rename / breakpoint keep acting on the PC, not the neighbour.
void TestFrameZeroDoesNotInheritAnEarlierFunctionsName()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc - 0x10, "count_loop");
    {
        FakeMemory mem;
        mem.PutU16(Regs().pc - 0x08, 0x000B);   // rts
        mem.PutU16(Regs().pc - 0x06, 0x0009);   // its delay slot; the PC is past both
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        CHECK(!cs.Frames(0).front().functionKnown);
    }
    {
        FakeMemory mem;
        mem.PutU16(Regs().pc - 0x06, 0x002B);   // rte ends it too
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        CHECK(!cs.Frames(0).front().functionKnown);
    }
    {
        FakeMemory mem;
        mem.PutU16(Regs().pc - 0x02, 0x000B);   // the PC is in the rts's delay slot: still this function
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        CHECK(cs.Frames(0).front().functionKnown);
        CHECK(cs.Frames(0).front().functionAddress == Regs().pc - 0x10);
    }
    {
        FakeMemory mem;
        mem.PutU16(Regs().pc, 0x000B);          // the PC is ON the return
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        CHECK(cs.Frames(0).front().functionKnown);
    }
}

// The same question for the ways a function ends without a return, and for the early return that
// does NOT end it.
void TestFrameZeroNamingFollowsControlFlow()
{
    const uint32_t pc = Regs().pc;
    const uint32_t entry = pc - 0x10;
    sfe::FunctionNames names;
    names.Rename(entry, "wrapper");
    auto known = [&](FakeMemory& mem) {
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        return cs.Frames(0).front().functionKnown;
    };
    {
        FakeMemory mem;                      // a tail branch over the PC: bra pc+0x20
        mem.PutU16(entry, 0xA016);           // entry + 4 + 0x16*2 = entry + 0x30
        mem.PutU16(entry + 2, 0x0009);
        CHECK(!known(mem));
    }
    {
        FakeMemory mem;                      // a tail call through a register
        mem.PutU16(entry + 4, 0x402B);       // jmp @r0
        mem.PutU16(entry + 6, 0x0009);
        CHECK(!known(mem));
    }
    {
        FakeMemory mem;                      // a switch: braf r0
        mem.PutU16(entry + 4, 0x0023);
        CHECK(!known(mem));
    }
    {
        FakeMemory mem;                      // bra straight to the PC: still this function
        mem.PutU16(entry, 0xA006);           // entry + 4 + 6*2 = entry + 0x10 = pc
        mem.PutU16(entry + 2, 0x0009);
        mem.PutU16(entry + 4, 0x000B);       // skipped: a return the flow never runs
        CHECK(known(mem));
    }
    {
        FakeMemory mem;                      // an early return that a conditional branch skips
        mem.PutU16(entry, 0x8901);           // bt entry + 4 + 2 = entry + 6
        mem.PutU16(entry + 2, 0x000B);       // rts
        mem.PutU16(entry + 4, 0x0009);
        CHECK(known(mem));
    }
    for (unsigned branch : {0x8B01u, 0x8D02u, 0x8F02u})   // bf, bt/s, bf/s skip it the same way
    {
        FakeMemory mem;
        mem.PutU16(entry, static_cast<uint16_t>(branch));   // to entry + 6 (bf) or entry + 8 (the /s forms)
        mem.PutU16(entry + 2, branch == 0x8B01u ? 0x000B : 0x0009);
        mem.PutU16(entry + 4, branch == 0x8B01u ? 0x0009 : 0x000B);
        mem.PutU16(entry + 6, 0x0009);
        CHECK(known(mem));
    }
    {
        FakeMemory mem;                      // bf/s: its delay slot runs on, the return after it ends the rest
        mem.PutU16(entry, 0x8F7E);           // bf/s far outside the span
        mem.PutU16(entry + 2, 0x0009);
        mem.PutU16(entry + 4, 0x000B);
        mem.PutU16(entry + 6, 0x0009);
        CHECK(!known(mem));
    }
    {
        FakeMemory mem;                      // a backward loop does not hang, and falls through to the PC
        mem.PutU16(entry + 4, 0x8BFC);       // bf entry + 4 + 4 - 8 = entry
        CHECK(known(mem));
    }
    {
        FakeMemory mem;                      // a call comes back
        mem.PutU16(entry + 2, 0xB100);       // bsr
        mem.PutU16(entry + 6, 0x400B);       // jsr @r0
        CHECK(known(mem));
    }
}

void TestFrameZeroAcceptsTheCacheThroughSpelling()
{
    sfe::FunctionNames names;
    names.Rename(0x26002000u, "Mirror");          // a map written with the uncached address
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    cs.ResolveCurrentFrame(0, names, mem);
    CHECK(cs.Frames(0).front().functionKnown);
    CHECK(LabelOf(cs.Frames(0).front(), names) == "Mirror");
}

// A name stored at any spelling of the function (the cache-through mirror, a high work RAM repeat)
// labels frame #0 at the cached PC, through a save and reload of saturn_functions.txt, and the frame's
// entry is the canonical address. Inside the function too, not only at its entry.
void TestFrameZeroNamedThroughAliasesAfterReload()
{
    sfe::SetWorkFolder(".");
    const std::string file = sfe::WorkFilePath("saturn_functions.txt");
    for (uint32_t key : { 0x26002000u, 0x07F02000u, 0x27F01F00u })
    {
        std::remove(file.c_str());
        {
            sfe::FunctionNames fn;
            fn.Load();
            fn.Rename(key, "Aliased");
            CHECK(fn.Save());
        }
        sfe::FunctionNames names;
        CHECK(names.Load());
        FakeMemory mem;   // no return between the entry and the PC
        sfe::CallStack cs;
        cs.Reconstruct(0, Regs(), mem);
        cs.ResolveCurrentFrame(0, names, mem);
        const sfe::CallStackFrame& f0 = cs.Frames(0).front();
        CHECK(f0.functionKnown);
        CHECK(f0.functionAddress == (key == 0x27F01F00u ? 0x06001F00u : Regs().pc));
        CHECK(LabelOf(f0, names) == "Aliased");
    }
    // Unnamed, the label is the shared default spelling.
    std::remove(file.c_str());
    std::remove((file + ".lock").c_str());   // Save locks beside the file
    sfe::FunctionNames none;
    CHECK(none.NameOf(Regs().pc) == "func_0x06002000");
    sfe::SetWorkFolder("");
}

void TestFrameZeroUnchangedWithNoKnownFunction()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc + 0x10, "Later");               // only above the PC
    names.Rename(Regs().pc - 0x20000, "TooFar");           // beyond any function's reach
    names.Rename(0x00200000u, "OtherRegion");              // below, but in LWRAM
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const sfe::CallStackFrame before = cs.Frames(0).front();
    cs.ResolveCurrentFrame(0, names, mem);
    const sfe::CallStackFrame& f0 = cs.Frames(0).front();
    CHECK(!f0.functionKnown);
    CHECK(f0.functionAddress == before.functionAddress);
    CHECK(f0.currentAddress == before.currentAddress);

    sfe::FunctionNames empty;
    cs.ResolveCurrentFrame(0, empty, mem);
    CHECK(!cs.Frames(0).front().functionKnown);
}

void TestUserRenameOutranksAnImportedSymbol()
{
    // One store, one entry per address: a rename replaces the symbol the map put there.
    sfe::FunctionNames names;
    names.Rename(Regs().pc, "FromMap");
    names.Rename(Regs().pc, "Mine");
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    cs.ResolveCurrentFrame(0, names, mem);
    CHECK(LabelOf(cs.Frames(0).front(), names) == "Mine");
}

void TestFrameZeroNamingLeavesCallersAndRecordedFramesAlone()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc, "Cur");
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0xB010u);
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const sfe::CallStackFrame caller = cs.Frames(0)[1];
    cs.ResolveCurrentFrame(0, names, mem);
    CHECK(cs.Frames(0)[1].functionAddress == caller.functionAddress);
    CHECK(cs.Frames(0)[1].functionKnown == caller.functionKnown);

    // A recorded innermost frame already has its entry; one recorded without it is not the PC row.
    sfe::CallStackFrame rec;
    rec.cpu = 1;
    rec.functionAddress = 0x06005000;
    rec.functionKnown = true;
    rec.currentAddress = rec.functionAddress;
    rec.returnAddress = 0x06001000;
    rec.returnRecorded = true;
    rec.confidence = sfe::FrameConfidence::Confirmed;
    sfe::CallStackFrame recNoEntry = rec;
    recNoEntry.functionKnown = false;
    recNoEntry.functionAddress = 0;
    recNoEntry.currentAddress = Regs().pc;
    names.Rename(0x06005000, "Rec");

    sfe::CallStack s2;
    s2.SetConfirmed(1, {rec});
    s2.ResolveCurrentFrame(1, names, mem);
    CHECK(s2.Frames(1).front().functionAddress == 0x06005000);
    s2.SetConfirmed(1, {recNoEntry});
    s2.ResolveCurrentFrame(1, names, mem);
    CHECK(!s2.Frames(1).front().functionKnown);

    sfe::CallStack none;
    none.ResolveCurrentFrame(0, names, mem);           // an empty stack is not an error
    CHECK(none.Empty(0));
}

// The slave's stack is the same code path: its PC frame resolves against the same store.
void TestFrameZeroNamedOnTheSlave()
{
    sfe::FunctionNames names;
    names.Rename(Regs().pc - 0x40, "SlaveTask");
    FakeMemory mem;
    sfe::CallStack cs;
    cs.Reconstruct(1, Regs(), mem);
    cs.ResolveCurrentFrame(1, names, mem);
    CHECK(cs.Frames(1).front().functionKnown);
    CHECK(LabelOf(cs.Frames(1).front(), names) == "SlaveTask");
}

// A 3-deep walk: leaf (frame 0, PR = kPr) <- F (bsr, ret r1) <- G (bsr, ret r2). Each caller is at
// the return address of the frame below it, not its own.
void TestCallerFramesAreAtTheCalleesReturn()
{
    const uint32_t r1 = 0x06001100, r2 = 0x06001200;
    FakeMemory mem;
    mem.PutU32(kSp, r1);       mem.PutU16(r1 - 4, 0xB010u);
    mem.PutU32(kSp + 4, r2);   mem.PutU16(r2 - 4, 0xB020u);
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 3);
    if (f.size() < 3) return;
    CHECK(f[0].currentAddress == Regs().pc);
    CHECK(f[1].returnAddress == r1);  CHECK(f[1].currentAddress == Regs().pr);
    CHECK(f[1].functionKnown);        CHECK(f[1].functionAddress == r1 + 0x20);
    CHECK(f[2].returnAddress == r2);  CHECK(f[2].currentAddress == r1);
    CHECK(f[2].functionKnown);        CHECK(f[2].functionAddress == r2 + 0x40);
}

// A code-looking stack word not preceded by a call is dropped; the chain must skip it.
void TestDroppedCandidateIsSkippedInTheChain()
{
    const uint32_t r1 = 0x06001100, junk = 0x06001180, r2 = 0x06001200;
    FakeMemory mem;
    mem.PutU32(kSp, r1);        mem.PutU16(r1 - 4, 0xB010u);
    mem.PutU32(kSp + 4, junk);  mem.PutU16(junk - 4, 0x0009u);   // nop: not a call
    mem.PutU32(kSp + 8, r2);    mem.PutU16(r2 - 4, 0x430Bu);     // jsr @R3
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 3);
    if (f.size() < 3) return;
    CHECK(f[1].currentAddress == Regs().pr);
    CHECK(f[2].returnAddress == r2);
    CHECK(f[2].currentAddress == r1);   // not junk
}

// Opcode before the return address unreadable -> Heuristic frame, still chained.
void TestUnreadableOpcodeFramesAreChained()
{
    const uint32_t r1 = 0x06001100, r2 = 0x06001200;
    FakeMemory mem;
    mem.PutU32(kSp, r1);        // no opcode written at r1 - 4
    mem.PutU32(kSp + 4, r2);    // nor at r2 - 4
    sfe::CallStack cs;
    cs.Reconstruct(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 3);
    if (f.size() < 3) return;
    CHECK(f[1].confidence == sfe::FrameConfidence::Heuristic);
    CHECK(f[1].currentAddress == Regs().pr);
    CHECK(f[2].currentAddress == r1);
    CHECK(f[2].returnAddress == r2);
}

// PR unset: nothing better is known, so the first caller falls back to its own return address.
void TestUnknownPrFallsBack()
{
    se_sh2_regs regs = Regs();
    regs.pr = 0;
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0x430Bu);
    sfe::CallStack cs;
    cs.Reconstruct(0, regs, mem);
    CHECK(cs.Frames(0).size() == 2);
    if (cs.Frames(0).size() == 2) CHECK(cs.Frames(0)[1].currentAddress == kRet);
}

// The grafted tail starts from the deepest recorded frame's return, not from PR.
void TestGraftedTailChainsFromRecordedFrame()
{
    const uint32_t r1 = 0x06001100;
    FakeMemory mem;
    mem.PutU32(kSp + 8, r1);  mem.PutU16(r1 - 4, 0xB010u);
    sfe::CallStack cs;
    sfe::CallStackFrame c;
    c.confidence = sfe::FrameConfidence::Confirmed;
    c.returnRecorded = true;
    c.returnAddress = 0x06005550;
    c.stackPointer = kSp + 4;
    cs.SetConfirmed(0, {c});
    cs.ReconcileHeuristicTail(0, Regs(), mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 2);
    if (f.size() == 2) { CHECK(f[1].returnAddress == r1); CHECK(f[1].currentAddress == 0x06005550); }
}

// (a) Non-leaf frame #0 that has pushed PR, no inner call yet: PR == the first stack word, so
// row #1 is frame #0's own function and is at the PC, not at PR (an address in the caller).
void TestSavedPrRowIsAtThePc()
{
    se_sh2_regs regs = Regs();
    regs.pr = kRet;
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0xB010u);
    sfe::CallStack cs;
    cs.Reconstruct(0, regs, mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 2);
    if (f.size() < 2) return;
    CHECK(f[1].returnAddress == kRet);
    CHECK(f[1].currentAddress == regs.pc);
    CHECK(f[1].functionAddress == kRet + 0x20);
}

// (b) Documented limit: PR pushed, an inner call returned, PR now stale inside frame #0's own
// function. Indistinguishable from a leaf without the prologue, so row #1 is at PR.
void TestStalePrKnownLimit()
{
    se_sh2_regs regs = Regs();
    regs.pr = 0x06002040;   // inside frame #0's function, != the saved return
    FakeMemory mem;
    mem.PutU32(kSp, kRet);
    mem.PutU16(kRet - 4, 0xB010u);
    sfe::CallStack cs;
    cs.Reconstruct(0, regs, mem);
    const std::vector<sfe::CallStackFrame>& f = cs.Frames(0);
    CHECK(f.size() == 2);
    if (f.size() == 2) CHECK(f[1].currentAddress == regs.pr);
}

}  // namespace

// ---- Step Out ----------------------------------------------------------------------------------
// PR holds the return address only until the function makes a call of its own. The target has to
// come from the recorded frame, and say so when there is none.

sfe::CallStackFrame ConfirmedFrame(uint32_t ret, uint32_t sp)
{
    sfe::CallStackFrame f;
    f.confidence = sfe::FrameConfidence::Confirmed;
    f.returnRecorded = true;
    f.returnAddress = ret;
    f.stackPointer = sp;
    return f;
}

se_sh2_regs RegsAt(uint32_t pc, uint32_t pr, uint32_t r15)
{
    se_sh2_regs r{};
    r.pc = pc;
    r.pr = pr;
    r.r[15] = r15;
    return r;
}

void TestStepOutUsesTheRecordedFrameNotPr()
{
    // In a non-leaf function after a nested call returned: PR now holds the nested call's return
    // address, which is INSIDE this function (even the current PC); the real return was recorded.
    const uint32_t ret = 0x06001010u, sp = 0x06080000u;
    const std::vector<sfe::CallStackFrame> frames = { ConfirmedFrame(ret, sp) };
    const se_sh2_regs regs = RegsAt(/*pc*/ 0x06002040u, /*pr*/ 0x06002040u, /*r15*/ 0x0607FFE0u);

    const sfe::StepOutTarget t = sfe::ChooseStepOutTarget(frames, regs);
    CHECK(t.ok);
    CHECK(t.returnAddress == ret);          // not PR (== the current PC here)
}

void TestStepOutRefusesWhatItCannotRecover()
{
    const se_sh2_regs regs = RegsAt(0x06002040u, 0x06001010u, 0x0607FFE0u);

    // Nothing recorded for this CPU.
    CHECK(!sfe::ChooseStepOutTarget({}, regs).ok);

    // A heuristic frame #0 returns to PR by construction: exactly the guess this must not make.
    sfe::CallStackFrame heur;
    heur.confidence = sfe::FrameConfidence::Probable;
    heur.returnAddress = regs.pr;
    heur.stackPointer = 0x06080000u;
    const sfe::StepOutTarget h = sfe::ChooseStepOutTarget({ heur }, regs);
    CHECK(!h.ok);
    CHECK(h.why[0] != '\0');               // and it says why

    // A recorded return that is the current instruction would halt at once.
    CHECK(!sfe::ChooseStepOutTarget({ ConfirmedFrame(regs.pc, 0x06080000u) }, regs).ok);
    // Not code.
    CHECK(!sfe::ChooseStepOutTarget({ ConfirmedFrame(0x00000010u, 0x06080000u) }, regs).ok);
    CHECK(!sfe::ChooseStepOutTarget({ ConfirmedFrame(0x06001011u, 0x06080000u) }, regs).ok);   // odd
    // R15 above the stack the call was made at: the callee runs BELOW it, so this recording is
    // not of this frame.
    const se_sh2_regs high = RegsAt(0x06002040u, 0x06001010u, 0x06081000u);
    CHECK(!sfe::ChooseStepOutTarget({ ConfirmedFrame(0x06001010u, 0x06080000u) }, high).ok);
    // A call's delay slot can pop (`jsr @r1 / add #4,r15`), putting the callee a few bytes ABOVE the
    // recorded stack. That is still this frame.
    const se_sh2_regs popped = RegsAt(0x06002040u, 0x06001010u, 0x06080008u);
    CHECK(sfe::ChooseStepOutTarget({ ConfirmedFrame(0x06001010u, 0x06080000u) }, popped).ok);
    // At the same depth (a leaf that never pushed) is fine.
    const se_sh2_regs same = RegsAt(0x06002040u, 0x06001010u, 0x06080000u);
    CHECK(sfe::ChooseStepOutTarget({ ConfirmedFrame(0x06001010u, 0x06080000u) }, same).ok);
}

void TestStepOutRefusesTheReconstructorsFrameZero()
{
    // The real reconstructor marks frame #0 Confirmed (its PC is exact) and fills its return
    // address from PR. With no recorded frames that PR may have been overwritten by a nested call,
    // so Step Out must not run to it.
    FakeMemory mem;
    sfe::CallStack cs;
    const se_sh2_regs regs = RegsAt(0x06002050u, 0x06002040u, 0x0607FFE0u);
    cs.Reconstruct(0, regs, mem);
    CHECK(!cs.Frames(0).empty());
    CHECK(cs.Frames(0)[0].confidence == sfe::FrameConfidence::Confirmed);
    CHECK(!cs.Frames(0)[0].returnRecorded);
    CHECK(!sfe::ChooseStepOutTarget(cs.Frames(0), regs).ok);
}

// A pause is named for what caused it: only a halt at a user breakpoint is a "BREAKPOINT HIT".
static void TestStopBannerNamesTheCause()
{
    auto label = [](bool halt, bool step, bool dma, bool bp, bool watch) {
        return std::string(sfe::StopBannerLabel(halt, step, dma, bp, watch));
    };
    CHECK(label(false, false, false, false, false) == "PAUSED");
    CHECK(label(false, true,  true,  true,  true)  == "PAUSED");   // stale flags ignored
    CHECK(label(true,  true,  false, true,  false) == "STEPPED");
    CHECK(label(true,  false, true,  false, false) == "DMA WATCH HIT");
    CHECK(label(true,  false, false, true,  true)  == "BREAKPOINT HIT");
    CHECK(label(true,  false, false, false, true)  == "WATCHPOINT HIT");
    // macOS run: a re-hit after a step read WATCHPOINT HIT with no watchpoint set. With none set,
    // a stop nothing explains is not called one.
    CHECK(label(true,  false, false, false, false) == "HALTED");

    // The Assembly panel's red row is exactly the banner's "... HIT": never after a step, a frame
    // pause or an unexplained halt. Checked over every combination so the two cannot drift.
    for (int m = 0; m < 32; ++m)
    {
        const bool halt = (m & 1) != 0, step = (m & 2) != 0, dma = (m & 4) != 0, bp = (m & 8) != 0, watch = (m & 16) != 0;
        const std::string l = label(halt, step, dma, bp, watch);
        const bool hit = l.size() >= 3 && l.compare(l.size() - 3, 3, "HIT") == 0;
        CHECK(sfe::StopIsBreakpointHit(halt, step, dma, bp, watch) == hit);
    }
    CHECK(!sfe::StopIsBreakpointHit(true, true, false, true, false));   // a step that lands on a breakpoint
}

int main()
{
    TestStepOutRefusesTheReconstructorsFrameZero();
    TestStepOutUsesTheRecordedFrameNotPr();
    TestStepOutRefusesWhatItCannotRecover();
    TestBsrCallSiteYieldsRealEntryPoint();
    TestBsrBackwardsDisplacement();
    TestJsrLeavesEntryPointUnknown();
    TestBsrfLeavesEntryPointUnknown();
    TestFrameZeroDoesNotClaimAnEntryPoint();
    TestFrameZeroNamedWhenPcIsAtASymbol();
    TestFrameZeroNamedWhenPcIsInsideANamedFunction();
    TestFrameZeroDoesNotInheritAnEarlierFunctionsName();
    TestFrameZeroNamingFollowsControlFlow();
    TestFrameZeroAcceptsTheCacheThroughSpelling();
    TestFrameZeroNamedThroughAliasesAfterReload();
    TestFrameZeroUnchangedWithNoKnownFunction();
    TestUserRenameOutranksAnImportedSymbol();
    TestFrameZeroNamingLeavesCallersAndRecordedFramesAlone();
    TestFrameZeroNamedOnTheSlave();
    TestCallerFramesAreAtTheCalleesReturn();
    TestDroppedCandidateIsSkippedInTheChain();
    TestUnreadableOpcodeFramesAreChained();
    TestUnknownPrFallsBack();
    TestSavedPrRowIsAtThePc();
    TestStalePrKnownLimit();
    TestGraftedTailChainsFromRecordedFrame();
    TestStopBannerNamesTheCause();
    if (gFailures)
    {
        std::printf("CallStackHeuristicTests: %d check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("CallStackHeuristicTests: all checks passed\n");
    return 0;
}
