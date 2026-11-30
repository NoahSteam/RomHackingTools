// RawPcFolder: a Profiler raw-PC range is credited to a declared function only when that
// function's flow reaches every halfword of the range; answers are cached per (CPU, range) and
// dropped when anything they depend on moves; and no more than kWalksPerFrame proofs run in a
// frame. Also the shared flow walk (Debug/CodeFlow.h) on a branch into a delay slot.
#include <cstdio>
#include <map>
#include <vector>

#include "Debug/CodeFlow.h"
#include "Debug/RawPcFolder.h"
#include "Sh2Address.h"

using namespace sfe;

namespace
{
int gFailures;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

const uint16_t NOP = 0x0009, RTS = 0x000B;

// A fake memory: halfwords at addresses, big-endian, everything else zero (a nop-free 0x0000,
// which the walk treats as an ordinary instruction).
struct Mem
{
    std::map<uint32_t, uint16_t> words;
    int reads = 0;
    void Put(uint32_t at, std::initializer_list<uint16_t> ops)
    {
        for (uint16_t op : ops) { words[at] = op; at += 2; }
    }
    bool Read(uint32_t address, uint32_t size, std::vector<uint8_t>* out)
    {
        ++reads;
        out->assign(size, 0);
        for (uint32_t i = 0; i + 1 < size; i += 2)
        {
            auto it = words.find(FunctionFamily(address + i));   // every mirror reads the same bytes, as the bus does
            const uint16_t w = it == words.end() ? 0 : it->second;
            (*out)[i] = static_cast<uint8_t>(w >> 8);
            (*out)[i + 1] = static_cast<uint8_t>(w);
        }
        return true;
    }
};

struct Rig
{
    Mem mem;
    std::vector<uint32_t> entries;   // declared entries (names and user starts)
    RawPcFolder folder;
    RawPcFolder::Inputs in;

    Rig()
    {
        in.connected = true;
        in.sourceId = 1;
        in.nearestEntry = [this](uint32_t a, uint32_t* e)
        {
            bool found = false;
            for (uint32_t x : entries)
                if (x <= a && (!found || x > *e)) { *e = x; found = true; }
            return found;
        };
        in.read = [this](uint32_t a, uint32_t n, std::vector<uint8_t>* out) { return mem.Read(a, n, out); };
    }
    void Frame() { folder.BeginFrame(in); }
};

// The shape of the slave command loop this was found on (func 0600E6E4): the previous function
// ends with rts + delay slot at 0600E6E0/E2, the new one starts at E6E4 and spins at E70C-E712.
void PutSlaveLoop(Mem& m)
{
    m.Put(0x0600E6C0u, { NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP,
                         RTS, NOP });                                   // E6C0..E6E2: the previous function
    for (uint32_t a = 0x0600E6E4u; a < 0x0600E70Cu; a += 2) m.Put(a, { NOP });
    m.Put(0x0600E70Cu, { 0x63D0, 0x633C, 0x23A8, 0x89FB,                // the spin: bt back to E70C
                         0x2DE0, 0x66C3, 0x69C2, 0x7604, 0x6462, 0x5561, 0x5662, 0x490B, 0x2BE1,
                         0xAFF1, NOP });                                // E726: bra E70C, E728 delay slot
}

void TestCoversWholeRange()
{
    Rig r;
    PutSlaveLoop(r.mem);
    r.entries = { 0x0600E6C0u, 0x0600E6E4u };
    r.Frame();
    uint32_t e = 0;
    // E700-E70F and E710-E71F: every word is reached from E6E4.
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e) && e == 0x0600E6E4u);
    CHECK(r.folder.Resolve(1, 0x0600E710u, &e) && e == 0x0600E6E4u);
}

// The range may be any spelling of the code (a high work RAM repeat here) and the entry is canonical, as
// FunctionNames::FunctionContaining and FunctionBounds give it: the distance is measured between families.
void TestRangeThroughARepeatFolds()
{
    Rig r;
    PutSlaveLoop(r.mem);
    // App's nearestEntry folds the address before looking (FunctionContaining, FunctionBounds).
    r.in.nearestEntry = [](uint32_t a, uint32_t* e) {
        if (FunctionFamily(a) < 0x0600E6E4u) return false;
        *e = 0x0600E6E4u;
        return true;
    };
    r.Frame();
    uint32_t e = 0;
    CHECK(r.folder.Resolve(1, 0x07F0E700u, &e) && e == 0x0600E6E4u);
    CHECK(r.folder.Resolve(1, 0x2600E710u, &e) && e == 0x0600E6E4u);
}

void TestEntryInsideRangeStaysUnfolded()
{
    // E6E0-E6EF holds the previous function's rts and delay slot, then the next function's start.
    // Its nearest entry at or below is the previous function, whose flow stops after the delay slot,
    // so the range is not credited to it -- not even partly.
    Rig r;
    PutSlaveLoop(r.mem);
    r.entries = { 0x0600E6C0u, 0x0600E6E4u };
    r.Frame();
    uint32_t e = 0;
    CHECK(!r.folder.Resolve(1, 0x0600E6E0u, &e));
    CHECK(r.folder.Resolve(1, 0x0600E6D0u, &e) && e == 0x0600E6C0u);   // wholly inside the previous one
}

void TestLastWordUnreached()
{
    // The function returns at +0x0A (delay slot +0x0C); the range's last word, +0x0E, is not reached.
    Rig r;
    r.mem.Put(0x06001000u, { NOP, NOP, NOP, NOP, NOP, RTS, NOP, NOP });
    r.entries = { 0x06001000u };
    r.Frame();
    uint32_t e = 0;
    CHECK(!r.folder.Resolve(0, 0x06001000u, &e));
    // The same with the return one word later: the delay slot is the last word, which runs.
    Rig r2;
    r2.mem.Put(0x06001000u, { NOP, NOP, NOP, NOP, NOP, NOP, RTS, NOP });
    r2.entries = { 0x06001000u };
    r2.Frame();
    CHECK(r2.folder.Resolve(0, 0x06001000u, &e) && e == 0x06001000u);
}

void TestLiteralPoolUnreached()
{
    // A bra over a literal pool: the pool words are never reached, so a range holding them stays "at".
    Rig r;
    // 0x06002000: bra to 0x06002014 (disp = (0x14 - 4) / 2 = 8), delay slot, then 8 pool words.
    r.mem.Put(0x06002000u, { 0xA008, NOP, 0x1234, 0x5678, 0x9ABC, 0xDEF0, 0x1111, 0x2222, 0x3333, 0x4444 });
    r.mem.Put(0x06002014u, { NOP, NOP, NOP, NOP, NOP, NOP, RTS, NOP });
    r.entries = { 0x06002000u };
    r.Frame();
    uint32_t e = 0;
    CHECK(!r.folder.Resolve(0, 0x06002000u, &e));     // bra + delay slot + six pool words
    CHECK(!r.folder.Resolve(0, 0x06002010u, &e));     // two pool words, then code
    CHECK(!r.folder.Resolve(0, 0x06003000u, &e));     // past the function's return
}

void TestNoEntryOrTooFar()
{
    Rig r;
    r.mem.Put(0x06004000u, { NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP });
    r.Frame();
    uint32_t e = 0;
    CHECK(!r.folder.Resolve(0, 0x06004000u, &e));          // no entry declared
    r.entries = { 0x06004000u };
    r.in.namesGeneration = 1;
    r.Frame();
    CHECK(r.folder.Resolve(0, 0x06004000u, &e) && e == 0x06004000u);
    CHECK(!r.folder.Resolve(0, 0x06004000u + 0x20000u, &e)); // farther than kMaxFunctionSpan
}

void TestCacheAndInvalidation()
{
    Rig r;
    PutSlaveLoop(r.mem);
    r.entries = { 0x0600E6E4u };
    r.Frame();
    uint32_t e = 0;
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e));
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e));
    r.Frame();
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e));
    CHECK(r.folder.Walks() == 1);                            // proven once, then cached across frames
    CHECK(r.folder.Resolve(0, 0x0600E700u, &e));
    CHECK(r.folder.Walks() == 2);                            // per (CPU, range)

    // A names change: the name is removed, so the range is "at ..." again.
    r.entries.clear();
    r.in.namesGeneration = 7;
    r.Frame();
    CHECK(r.folder.CachedRanges() == 0);
    CHECK(!r.folder.Resolve(1, 0x0600E700u, &e));
    // ...and named again.
    r.entries = { 0x0600E6E4u };
    r.in.namesGeneration = 8;
    r.Frame();
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e));

    const size_t before = r.folder.Walks();
    r.in.boundsGeneration = 1; r.Frame(); CHECK(r.folder.CachedRanges() == 0);   // a user start changed
    r.folder.Resolve(1, 0x0600E700u, &e);
    r.in.sourceId = 2;         r.Frame(); CHECK(r.folder.CachedRanges() == 0);   // other memory
    r.folder.Resolve(1, 0x0600E700u, &e);
    r.in.scrubFrame = 5881;    r.Frame(); CHECK(r.folder.CachedRanges() == 0);   // another recorded frame
    r.folder.Resolve(1, 0x0600E700u, &e);
    r.folder.Clear();          CHECK(r.folder.CachedRanges() == 0);              // the profiler was cleared
    r.folder.Resolve(1, 0x0600E700u, &e);
    CHECK(r.folder.Walks() == before + 4);

    // Disconnected: nothing proven, nothing cached, no read.
    r.in.connected = false;
    r.Frame();
    const int reads = r.mem.reads;
    CHECK(!r.folder.Resolve(1, 0x0600E700u, &e));
    CHECK(r.mem.reads == reads && r.folder.CachedRanges() == 0);
}

void TestLiveExpiry()
{
    Rig r;
    PutSlaveLoop(r.mem);
    r.entries = { 0x0600E6E4u };
    r.in.live = true;
    r.in.nowSec = 10.0;
    r.Frame();
    uint32_t e = 0;
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e));
    r.in.nowSec = 10.5; r.Frame();
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e) && r.folder.Walks() == 1);   // still fresh
    r.in.nowSec = 11.2; r.Frame();
    CHECK(r.folder.Resolve(1, 0x0600E700u, &e) && r.folder.Walks() == 2);   // re-judged
    // Not live (a scrubbed frame or a loaded file): the bytes cannot change under it, so no expiry.
    r.in.live = false; r.in.nowSec = 100.0; r.Frame();
    r.folder.Resolve(1, 0x0600E700u, &e);
    const size_t w = r.folder.Walks();
    r.in.nowSec = 200.0; r.Frame();
    r.folder.Resolve(1, 0x0600E700u, &e);
    CHECK(r.folder.Walks() == w);
}

void TestPerFrameWalkBound()
{
    Rig r;
    for (uint32_t a = 0x06010000u; a < 0x06010200u; a += 2) r.mem.Put(a, { NOP });
    r.entries = { 0x06010000u };
    r.Frame();
    uint32_t e = 0;
    int folded = 0;
    for (uint32_t i = 0; i < 12; ++i) folded += r.folder.Resolve(0, 0x06010000u + i * 16, &e) ? 1 : 0;
    CHECK(folded == RawPcFolder::kWalksPerFrame);            // the rest wait for a later frame
    CHECK(r.folder.Walks() == static_cast<size_t>(RawPcFolder::kWalksPerFrame));
    r.Frame();
    folded = 0;
    for (uint32_t i = 0; i < 12; ++i) folded += r.folder.Resolve(0, 0x06010000u + i * 16, &e) ? 1 : 0;
    CHECK(folded == 12);                                     // cached ones are free; the other four proven now
    CHECK(r.folder.Walks() == 12);
}

void TestExpiredAnswerServedWhenOutOfBudget()
{
    // Twelve folded ranges all age out on the same frame. Only eight can be re-judged in it; the
    // other four keep their old answer for that frame instead of flickering back to "at ...".
    Rig r;
    for (uint32_t a = 0x06010000u; a < 0x06010200u; a += 2) r.mem.Put(a, { NOP });
    r.entries = { 0x06010000u };
    r.in.live = true;
    r.in.nowSec = 10.0;
    uint32_t e = 0;
    r.Frame();
    for (uint32_t i = 0; i < 12; ++i) r.folder.Resolve(0, 0x06010000u + i * 16, &e);
    r.Frame();
    for (uint32_t i = 0; i < 12; ++i) r.folder.Resolve(0, 0x06010000u + i * 16, &e);
    CHECK(r.folder.Walks() == 12);
    r.in.nowSec = 12.0;
    r.Frame();
    int folded = 0;
    for (uint32_t i = 0; i < 12; ++i)
    {
        e = 0;
        if (r.folder.Resolve(0, 0x06010000u + i * 16, &e) && e == 0x06010000u) ++folded;
    }
    CHECK(folded == 12);
    CHECK(r.folder.Walks() == 12 + static_cast<size_t>(RawPcFolder::kWalksPerFrame));
    r.Frame();
    for (uint32_t i = 0; i < 12; ++i) r.folder.Resolve(0, 0x06010000u + i * 16, &e);
    CHECK(r.folder.Walks() == 24);   // the remaining four re-judged on the next frame
}

void TestBranchIntoDelaySlot()
{
    // 0: bt 8 / 2: rts / 4: nop (delay slot) / 6: nop / 8: bra 4 / 10: nop (delay slot).
    // The rts's delay slot is first reached as a delay slot; the bra later lands on it, and the walk
    // must go on from there to offset 6.
    const std::vector<uint8_t> code = { 0x89, 0x02, 0x00, 0x0B, 0x00, 0x09, 0x00, 0x09, 0xAF, 0xFC, 0x00, 0x09 };
    const std::vector<uint8_t> reached = codeflow::ReachedWords(code, 12);
    CHECK(reached.size() == 6);
    CHECK(reached[0] && reached[1] && reached[2] && reached[3] && reached[4] && reached[5]);
    // Without the bra back, offset 6 is after the function's return.
    const std::vector<uint8_t> plain = { 0x00, 0x09, 0x00, 0x0B, 0x00, 0x09, 0x00, 0x09 };
    const std::vector<uint8_t> r2 = codeflow::ReachedWords(plain, 8);
    CHECK(r2[0] && r2[1] && r2[2] && !r2[3]);
    CHECK(!codeflow::Reaches(std::vector<uint8_t>(plain.begin(), plain.begin() + 6), 6));
}
}  // namespace

int main()
{
    TestCoversWholeRange();
    TestRangeThroughARepeatFolds();
    TestEntryInsideRangeStaysUnfolded();
    TestLastWordUnreached();
    TestLiteralPoolUnreached();
    TestNoEntryOrTooFar();
    TestCacheAndInvalidation();
    TestLiveExpiry();
    TestPerFrameWalkBound();
    TestExpiredAnswerServedWhenOutOfBudget();
    TestBranchIntoDelaySlot();
    if (gFailures) { std::printf("%d check(s) failed\n", gFailures); return 1; }
    std::printf("RawPcFolderTests passed\n");
    return 0;
}
