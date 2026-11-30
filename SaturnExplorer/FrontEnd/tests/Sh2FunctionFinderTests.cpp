// Sh2FunctionFinder over hand-built byte vectors: the rts back-scan with literal pools and nop
// padding between functions, the entry ladder, call-site extraction for bsr and for jsr through
// a literal, and the persisted user corrections.
//
// usage: SaturnExplorerSh2FunctionFinderTests <scratch dir>
#include "DecompilerTestSupport.h"

#include "Decompiler/Sh2FunctionFinder.h"

using namespace sfe::decomp;

namespace {

const uint32_t kF1 = 0x06008000u;
const uint32_t kF2 = 0x06008020u;
const uint32_t kF3 = 0x0600802Eu;
const uint32_t kF1Jsr = 0x06008004u;
const uint32_t kF2Bsr = 0x06008022u;

// Three functions, back to back, the way a compiler lays them out:
//
//   06007FFC  rts ; nop                 (the end of whatever precedes f1)
//   06008000  f1: sts.l pr,@-r15 ; mov.l @(12,pc),r1 ; jsr @r1 ; nop ; lds.l @r15+,pr ; rts ; nop
//   0600800E  nop                       (aligns the literal)
//   06008010  .long 0x06008020          (f1's literal pool: the address of f2)
//   06008014  nop nop, then zeros       (padding)
//   06008020  f2: mov r4,r0 ; bsr f3 ; add #1,r0 ; rts ; nop
//   0600802A  nop nop                   (padding)
//   0600802E  f3: rts ; add #2,r0 ; nop...
std::shared_ptr<MemorySnapshot> Functions()
{
    std::vector<uint8_t> hw;
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    put(0x06007FFCu, { 0x000B, 0x0009 });
    put(kF1, { 0x4F22, 0xD103, 0x410B, 0x0009, 0x4F26, 0x000B, 0x0009, 0x0009 });
    dts::Put32(hw, 0x06008010u - 0x06000000u, kF2);
    put(0x06008014u, { 0x0009, 0x0009 });
    put(kF2, { 0x6043, 0xB004, 0x7001, 0x000B, 0x0009, 0x0009, 0x0009 });
    put(kF3, { 0x000B, 0x7002, 0x0009, 0x0009, 0x0009 });
    // A jsr whose register was changed after the literal load, and one never loaded.
    put(0x06009000u, { 0xD102, 0x7104, 0x410B, 0x0009, 0x420B, 0x0009 });
    // After an rts, words that are not SH-2 instructions.
    put(0x0600A000u, { 0x000B, 0x0009, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF });
    // Jsrs whose register the literal load no longer holds by the call (the old literal still
    // points at f2): mova overwrites r0 implicitly; a postincrement through r1 changes r1; a
    // branch in between means the load may not have run.
    put(0x0600B000u, { 0xD007, 0xC711, 0x400B, 0x0009 });   // mov.l @(28,pc),r0 ; mova @(68,pc),r0 ; jsr @r0
    // (mova's operand fields hold 1 and 1: only its implicit write of r0 says it changes r0)
    put(0x0600B008u, { 0xD106, 0x6216, 0x410B, 0x0009 });   // mov.l @(24,pc),r1 ; mov.l @r1+,r2 ; jsr @r1
    put(0x0600B010u, { 0xD105, 0x8B00, 0x410B, 0x0009 });   // mov.l @(20,pc),r1 ; bf .+4 ; jsr @r1
    dts::Put32(hw, 0x0600B020u - 0x06000000u, kF2);   // their literals: 0x0600B020, 24, 28
    dts::Put32(hw, 0x0600B024u - 0x06000000u, kF2);
    dts::Put32(hw, 0x0600B028u - 0x06000000u, kF2);
    return dts::MakeSnapshot(hw);
}

void TestRtsScan()
{
    auto s = Functions();
    uint32_t e = 0;
    std::string why;
    CHECK(RtsScanEntry(*s, kF1 + 4, e) && e == kF1);
    CHECK(RtsScanEntry(*s, kF2 + 4, e) && e == kF2);     // past f1's literal pool and padding
    CHECK(RtsScanEntry(*s, kF2, e) && e == kF2);
    CHECK(RtsScanEntry(*s, kF2 + 8, e) && e == kF2);     // f2's own rts slot is still f2
    CHECK(RtsScanEntry(*s, kF3 + 2, e) && e == kF3);
    CHECK(RtsScanEntry(*s, 0x26008024u, e) && e == kF2); // a mirror answers canonically

    CHECK(!RtsScanEntry(*s, 0x06008012u, e, &why));     // inside the literal pool: not code
    std::printf("  literal pool -> %s\n", why.c_str());
    CHECK(why.find("literal pool") != std::string::npos);
    CHECK(!RtsScanEntry(*s, 0x0600A006u, e, &why));     // what follows the rts is not code
    std::printf("  undecodable -> %s\n", why.c_str());
    CHECK(!RtsScanEntry(*s, 0x06040000u, e, &why));     // no rts within the span
    std::printf("  no rts -> %s\n", why.c_str());
    CHECK(!RtsScanEntry(*s, 0x66008024u, e, &why));     // not memory
}

void TestLadder()
{
    auto s = Functions();
    FinderHints none;
    EntryGuess g = FindFunctionContaining(*s, kF2 + 4, none);
    CHECK(g.ok && g.entry == kF2 && g.source == EntrySource::RtsScan);
    std::printf("  no hints: %08X from %s (confidence %d)\n", g.entry, EntrySourceName(g.source), g.confidence);

    // A symbol at f1 does not claim an address past f1's rts...
    FinderHints sym;
    sym.symbols.insert(kF1);
    g = FindFunctionContaining(*s, kF2 + 4, sym);
    CHECK(g.ok && g.entry == kF2 && g.source == EntrySource::RtsScan);
    // ...but does claim its own body.
    g = FindFunctionContaining(*s, kF1 + 6, sym);
    CHECK(g.ok && g.entry == kF1 && g.source == EntrySource::Symbol);

    // A known entry is a function start: a nearer symbol is a later function, which an older
    // user entry further back does not claim (the ladder is per entry, not "user beats all").
    FinderHints mixed;
    mixed.userEntries.insert(kF1);
    mixed.symbols.insert(kF2);
    g = FindFunctionContaining(*s, kF2 + 4, mixed);
    CHECK(g.ok && g.entry == kF2 && g.source == EntrySource::Symbol);
    mixed.symbols.clear();
    mixed.callees.insert(kF3);
    g = FindFunctionContaining(*s, kF3 + 2, mixed);
    CHECK(g.ok && g.entry == kF3 && g.source == EntrySource::Callee);

    // A user-set entry wins across an rts: an early return looks just like an end, and the
    // user's correction is for exactly that.
    FinderHints user;
    user.userEntries.insert(kF1);
    g = FindFunctionContaining(*s, kF2 + 4, user);
    CHECK(g.ok && g.entry == kF1 && g.source == EntrySource::User && g.confidence == 100);

    // The same entry known two ways is named by the more trusted.
    FinderHints both;
    both.callSiteTargets.insert(kF2);
    both.symbols.insert(0x26008020u);   // a mirror of the same entry
    g = FindFunctionContaining(*s, kF2 + 4, both);
    CHECK(g.ok && g.entry == kF2 && g.source == EntrySource::Symbol);

    FinderHints site;
    site.callSiteTargets.insert(kF2);
    g = FindFunctionContaining(*s, kF2 + 4, site);
    CHECK(g.ok && g.entry == kF2 && g.source == EntrySource::CallSite);
    FinderHints callee;
    callee.callees.insert(kF3);
    g = FindFunctionContaining(*s, kF3 + 2, callee);
    CHECK(g.ok && g.entry == kF3 && g.source == EntrySource::Callee);

    // No rts to scan back to: a known entry still answers; nothing at all is an honest failure.
    FinderHints distant;   // not 'far': <windows.h> defines it away
    distant.symbols.insert(0x06040000u);
    g = FindFunctionContaining(*s, 0x06040010u, distant);
    CHECK(g.ok && g.entry == 0x06040000u && g.source == EntrySource::Symbol);
    g = FindFunctionContaining(*s, 0x06040010u, none);
    CHECK(!g.ok && !g.why.empty());
    g = FindFunctionContaining(*s, 0xC6008024u, sym);
    CHECK(!g.ok && g.why.find("cache data array") != std::string::npos);
}

void TestCallTargets()
{
    auto s = Functions();
    uint32_t t = 0;
    CHECK(CallTargetAt(*s, kF1Jsr, t) && t == kF2);     // jsr @r1, r1 from the literal pool
    CHECK(CallTargetAt(*s, kF2Bsr, t) && t == kF3);     // bsr encodes it
    CHECK(!CallTargetAt(*s, 0x06009004u, t));           // r1 changed after the load
    CHECK(!CallTargetAt(*s, 0x06009008u, t));           // r2 never loaded
    CHECK(!CallTargetAt(*s, kF1, t));                   // not a call
    CHECK(!CallTargetAt(*s, 0x0600B004u, t));           // mova overwrote r0 after the load
    CHECK(!CallTargetAt(*s, 0x0600B00Cu, t));           // @r1+ changed r1 after the load
    CHECK(!CallTargetAt(*s, 0x0600B014u, t));           // a branch between load and call
    CHECK(CallTargetsFromListing(*s, kF1, kF3 + 4) == (std::vector<uint32_t>{ kF2, kF3 }));
}

// Review of the control-flow criterion: the scan and the ladder against layouts that fool an
// rts-only boundary. An early return inside a named function; a function whose flow the finder
// cannot follow (a switch); the constant 11 in a literal pool, which reads as rts; a function that
// ends in a tail jump instead of rts; a jump table addressed with mova after an rts.
void TestBoundaries()
{
    std::vector<uint8_t> hw;
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    // An early return: the rts at +8 is not the function's end, since bt jumps past it.
    const uint32_t early = 0x06030004u;
    put(early - 4, { 0x000B, 0x0009 });
    put(early, { 0x4415,      // cmp/pl r4
                 0x8901,      // bt early+0x08
                 0x000B,      // rts
                 0xE000,      //   mov #0,r0
                 0x7401,      // add #1,r4
                 0x6043,      // mov r4,r0
                 0x000B,      // rts
                 0x0009 });   //   nop
    // A switch the finder cannot follow (jmp @r5), then an rts, then more code.
    const uint32_t sw = 0x06030100u;
    put(sw, { 0x452B, 0x0009, 0x000B, 0x0009, 0x7001, 0x7001, 0x7001, 0x7001, 0x000B, 0x0009 });
    // .long 11 in a literal pool, after a bra over it.
    const uint32_t lit = 0x06030204u;
    put(lit - 4, { 0x000B, 0x0009 });
    put(lit, { 0xD001,      // mov.l @(4,pc),r0  (the literal at lit+8)
               0xA003,      // bra lit+0x0C
               0x0009,      //   nop
               0x0009 });   // (aligns the literal)
    dts::Put32(hw, lit + 8 - 0x06000000u, 11);
    put(lit + 0x0C, { 0x7001, 0x7001, 0x7001, 0x000B, 0x0009 });
    // f2 ends in a tail jump through a literal; f3 follows its pool.
    const uint32_t f2 = 0x06030304u, f3 = 0x06030310u;
    put(f2 - 4, { 0x000B, 0x0009 });
    put(f2, { 0xD101,      // mov.l @(4,pc),r1
              0x412B,      // jmp @r1
              0x0009,      //   nop
              0x0009 });
    dts::Put32(hw, f2 + 8 - 0x06000000u, 0x06030400u);
    put(f3, { 0x4F22, 0x7401, 0x7401, 0x4F26, 0x000B, 0x0009 });
    // mova of a table placed after the rts; the table's offsets decode as instructions.
    const uint32_t mv = 0x06030500u, afterTable = 0x0603050Cu;
    put(mv, { 0xC701,      // mova @(4,pc),r0  (the table at mv+8)
              0x000B,      // rts
              0x0009,      //   nop
              0x0009,
              0x0014,      // table: two 16-bit offsets
              0x0024 });
    put(afterTable, { 0x4F22, 0x7401, 0x7401, 0x4F26, 0x000B, 0x0009 });
    // A switch the finder cannot follow, then two more functions ending in rts.
    const uint32_t farSw = 0x06030600u, farFn = 0x0603060Eu;
    put(farSw, { 0x452B, 0x0009, 0x000B, 0x0009,          // jmp @r5 ; nop ; rts ; nop
                 0x7001, 0x000B, 0x0009,                   // add #1,r0 ; rts ; nop
                 0x7001, 0x7001, 0x7001, 0x000B, 0x0009 }); // farFn
    // After an rts: a jmp through a literal to further on in the same code.
    const uint32_t farJump = 0x06030704u;
    put(farJump - 4, { 0x000B, 0x0009 });
    put(farJump, { 0xD101,      // mov.l @(4,pc),r1
                   0x412B,      // jmp @r1
                   0x0009,      //   nop
                   0x0009 });
    dts::Put32(hw, farJump + 8 - 0x06000000u, farJump + 0x10);
    put(farJump + 0x0C, { 0x7001, 0x7001, 0x7001, 0x7001, 0x7001, 0x000B, 0x0009 });
    auto s = dts::MakeSnapshot(hw);
    uint32_t e = 0;
    std::string why, doubt;

    // Flow from the symbol gets past its own early return: the symbol answers, not the scan. It gets
    // there only by branching to just after the rts, which a conditional tail call into a later
    // function does too, so that is said.
    FinderHints sym;
    sym.symbols.insert(early);
    EntryGuess g = FindFunctionContaining(*s, early + 0x0A, sym);
    std::printf("  early return: %08X from %s, %s\n", g.entry, EntrySourceName(g.source), g.doubt.c_str());
    CHECK(g.ok && g.entry == early && g.source == EntrySource::Symbol);
    CHECK(g.doubt.find("only through 0x0603000C") != std::string::npos);

    // Flow the finder cannot follow, and several returns between the symbol and the address: the
    // scan answers.
    FinderHints farHints;   // not 'far': <windows.h> defines it away (Windows run 1, A12-2)
    farHints.symbols.insert(farSw);
    g = FindFunctionContaining(*s, farFn + 4, farHints);
    std::printf("  unfollowable, far: %08X from %s\n", g.entry, EntrySourceName(g.source));
    CHECK(g.ok && g.entry == farFn && g.source == EntrySource::RtsScan);

    // A far jump within the function (through a literal, past bra's reach) is followed, not taken
    // for a tail call: the entry after the rts stands.
    CHECK(RtsScanEntry(*s, farJump + 0x14, e, &why, &doubt));
    std::printf("  far jump: %08X %s\n", e, doubt.c_str());
    CHECK(e == farJump && doubt.empty());

    // Flow the finder cannot follow: the symbol is kept, the alternative said.
    FinderHints swSym;
    swSym.symbols.insert(sw);
    g = FindFunctionContaining(*s, sw + 0x0C, swSym);
    std::printf("  unfollowable: %08X from %s, %s\n", g.entry, EntrySourceName(g.source), g.doubt.c_str());
    CHECK(g.ok && g.entry == sw && g.source == EntrySource::Symbol);
    CHECK(g.doubt.find("0x06030108") != std::string::npos && g.confidence < 90);

    // The literal 11's low half is not an rts.
    CHECK(RtsScanEntry(*s, lit + 0x10, e, &why, &doubt));
    std::printf("  .long 11: %08X\n", e);
    CHECK(e == lit && doubt.empty());

    // f2 never reaches f3: the entry is after its tail jump and pool.
    CHECK(RtsScanEntry(*s, f3 + 4, e, &why, &doubt));
    std::printf("  tail jump: %08X, %s\n", e, doubt.c_str());
    CHECK(e == f3 && doubt.find("never reaches") != std::string::npos);
    g = FindFunctionContaining(*s, f3 + 4, FinderHints());
    CHECK(g.ok && g.entry == f3 && g.source == EntrySource::RtsScan && !g.doubt.empty() && g.confidence < 60);

    // An early return with no known entry (review of 7eaa935, finding 3): the scan's boundary after
    // it is doubted, since a branch before the rts jumps past it.
    CHECK(RtsScanEntry(*s, early + 0x0A, e, &why, &doubt));
    std::printf("  early return, no symbol: %08X, %s\n", e, doubt.c_str());
    CHECK(e == early + 8 && doubt.find("branch at 0x06030006 jumps past the rts") != std::string::npos);
    g = FindFunctionContaining(*s, early + 0x0A, FinderHints());
    CHECK(g.ok && g.source == EntrySource::RtsScan && !g.doubt.empty() && g.confidence < 60);
    // Even with nothing against it, a scanned entry is said to be a guess.
    g = FindFunctionContaining(*s, f3 + 4, FinderHints());
    CHECK(!g.doubt.empty());
    g = FindFunctionContaining(*s, lit + 0x10, FinderHints());
    std::printf("  plain scan: %08X, %s\n", g.entry, g.doubt.c_str());
    CHECK(g.ok && g.entry == lit && g.doubt.find("guessed from the previous rts") != std::string::npos &&
          g.confidence == 60);

    // The mova table is skipped, and its guessed end said.
    CHECK(RtsScanEntry(*s, afterTable + 4, e, &why, &doubt));
    std::printf("  mova table: %08X, %s\n", e, doubt.c_str());
    CHECK(e == afterTable && doubt.find("jump table") != std::string::npos);
}

// The returns at the bottom of the scan window are candidates too: at the region's base, and at
// a span-limited floor.
// A function that ends in an endless loop (no rts), its literal pool, and text data after the previous
// function's rts: the entry of the function after them is its prologue, not the rts before the text (A8-58).
void TestAfterEndlessLoop()
{
    std::vector<uint8_t> hw(0x31000, 0);
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    const uint32_t prev = 0x06030800u, text = prev + 6, loop = 0x06030820u, target = 0x06030834u;
    put(prev, { 0x7001, 0x000B, 0x0009 });
    const char* str = "ABCD DATA ONE\0\0\0(C)SAMPLE 2000\0\0\0\0";
    for (size_t i = 0; i < 30; ++i) hw.at(text - 0x06000000u + i) = uint8_t(str[i]);
    put(text + 0x14, { 0x0009, 0x0009 });
    // loop: push r8, push r9, sts.l pr ; add #1,r4 ; bra loop+2 ; nop ; nop ; pool
    put(loop, { 0x2F86, 0x2F96, 0x4F22, 0x7401, 0xAFFC, 0x0009, 0x0009 });
    dts::Put32(hw, loop + 0x10 - 0x06000000u, 0x06031234u);
    dts::Put32(hw, loop + 0x14 - 0x06000000u, 0x0608B468u);
    put(loop + 0x18, { 0x0009, 0x0009 });
    // target: push r14 ; mov r15,r14 ; add #1,r4 ; rts ; mov.l @r15+,r14 ; (pool) ; next function
    put(target, { 0x2FE6, 0x6EF3, 0x7401, 0x000B, 0x6EF6, 0x0009, 0x0009 });
    put(target + 0x14, { 0x2FE6, 0x4F22, 0x7401, 0x4F26, 0x000B, 0x6EF6 });
    auto s = dts::MakeSnapshot(hw);
    FinderHints none;
    for (uint32_t q : { target, target + 2, target + 4, target + 6, target + 8 })
    {
        uint32_t e = 0;
        std::string why, doubt;
        const bool ok = RtsScanEntry(*s, q, e, &why, &doubt);
        std::printf("  %08X -> %s %08X %s%s\n", q, ok ? "entry" : "fail", e, why.c_str(), doubt.c_str());
        CHECK(ok && e == target);
        CHECK(!doubt.empty());
        EntryGuess g = FindFunctionContaining(*s, q, none);
        CHECK(g.ok && g.entry == target && g.source == EntrySource::RtsScan && !g.doubt.empty());
    }
    // Controls: an address in the text, with no code before it, still fails with its reason.
    uint32_t e = 0;
    std::string why;
    CHECK(!RtsScanEntry(*s, text + 8, e, &why));
    std::printf("  text -> %s\n", why.c_str());
    CHECK(!why.empty());
    CHECK(!FindFunctionContaining(*s, text + 0x12, none).ok);
}

// A8-58 review: a literal that reads as a push is not a prologue. mov.l @(4,PC),r1 loads 0x2F866EF3 at 0x06008008,
// which decodes as push r8 ; mov r15,r14 ; add #1,r4 and flows on into the real function at 0x06008010. Before the
// fix the prologue rung took the literal as the entry; the base finder refused both queries.
void TestPrologueNotLiteral()
{
    std::vector<uint8_t> hw(0x9000, 0);
    size_t off = 0x8000;
    for (uint16_t w : { 0xD101, 0x000B, 0x0009, 0xFFFF, 0x2F86, 0x6EF3, 0x7401, 0x0009, 0x2FE6, 0x6EF3, 0x7401, 0x000B, 0x6EF6 })
    {
        dts::Put16(hw, off, w);
        off += 2;
    }
    auto s = dts::MakeSnapshot(hw);
    FinderHints none;
    const uint32_t literal = 0x06008008u, next = 0x06008010u;
    EntryGuess g = FindFunctionContaining(*s, 0x06008014u, none);
    std::printf("  06008014 -> %s %08X %s%s\n", g.ok ? "entry" : "fail", g.entry, g.why.c_str(), g.doubt.c_str());
    CHECK(!g.ok || g.entry == next);
    CHECK(g.entry != literal);
    EntryGuess l = FindFunctionContaining(*s, literal, none);
    std::printf("  06008008 -> %s %08X %s\n", l.ok ? "entry" : "fail", l.entry, l.why.c_str());
    CHECK(!l.ok || l.entry != literal);
}

// The Shining Force III shape (slave command loop, 0600C0B8): a small function far back that returns
// after a loop, a few functions, a function whose rts is followed by a literal pool holding words that
// do not decode, then a function with no prologue that is only ever reached through a pointer, and the
// address inside it. The far function used to be taken because the scan failed on the pool and the
// nearest known entry was then accepted without asking whether its flow reaches the address.
void TestDataBeforePointerOnlyFunction()
{
    std::vector<uint8_t> hw(0x80000, 0);
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    const uint32_t S = 0x06050000u;   // the far function: a copy loop, then rts at S+0x16
    put(S, { 0xC607, 0xE704, 0x6146, 0x6246, 0x6346, 0x1010, 0x1024, 0x1038, 0x4710, 0x8FF7, 0x7004, 0x000B, 0x0009 });
    put(S + 0x1C, { 0x7001, 0x000B, 0x0009 });            // two more functions
    put(S + 0x22, { 0x7002, 0x000B, 0x0009 });
    put(S + 0x28, { 0xD001,                                // mov.l @(4,pc),r0   (the literal at S+0x30)
                    0x6002,                                // mov.l @r0,r0
                    0x000B, 0x0009 });                     // rts ; nop
    dts::Put32(hw, S + 0x30 - 0x06000000u, 0x0601FC24u);   // the pool: a literal the load reads...
    put(S + 0x34, { 0xFFFF, 0x0714, 0x25C0, 0x0020 });     // ...and words nothing loads: they do not decode,
                                                           // or decode only for a word or two
    const uint32_t E = S + 0x3C;                           // no prologue; only a pointer names it
    put(E, { 0xE100,                                       // mov #0,r1
             0x7101,                                       // add #1,r1        <- loop
             0x3140,                                       // cmp/eq r4,r1
             0x8BFC,                                       // bf E+2
             0x000B, 0x0009 });
    dts::Put32(hw, S + 0x100 - 0x06000000u, E);            // the pointer
    const uint32_t T = E + 4;
    auto s = dts::MakeSnapshot(hw);

    uint32_t e = 0;
    std::string why, doubt;
    CHECK(RtsScanEntry(*s, T, e, &why, &doubt));
    std::printf("  after the pool: %08X, %s\n", e, doubt.c_str());
    CHECK(e == E && doubt.find("is data") != std::string::npos);

    // Only the far entry hinted: it is not returned; the start after the pool is.
    FinderHints farOnly;
    farOnly.callSiteTargets.insert(S);
    EntryGuess g = FindFunctionContaining(*s, T, farOnly);
    std::printf("  far entry hinted: %s %08X from %s, %s\n", g.ok ? "entry" : "fail", g.entry, EntrySourceName(g.source),
                g.doubt.c_str());
    CHECK(g.ok && g.entry == E && g.entry != S && g.source == EntrySource::RtsScan && !g.doubt.empty() && g.confidence < 60);

    // A hinted entry that does reach is still used.
    FinderHints sym;
    sym.symbols.insert(E);
    g = FindFunctionContaining(*s, T, sym);
    CHECK(g.ok && g.entry == E && g.source == EntrySource::Symbol);
    // A user-set start still wins, even one whose flow does not reach: the user's correction is
    // for exactly the cases the finder gets wrong.
    FinderHints user;
    user.userEntries.insert(S);
    g = FindFunctionContaining(*s, T, user);
    CHECK(g.ok && g.entry == S && g.source == EntrySource::User);

    // In the pool itself: no start after it reaches a literal, and the far entry is still refused.
    g = FindFunctionContaining(*s, S + 0x30, farOnly);
    std::printf("  in the pool: %s %08X %s\n", g.ok ? "entry" : "fail", g.entry, g.why.c_str());
    CHECK(!g.ok || g.entry != S);
}

// A long run of data after an rts (a table, cleared memory) must not cost a backward literal search per
// word: the finder runs on the UI thread. 64 KiB of FF took about a second when it did.
void TestLongDataAfterRtsIsCheap()
{
    std::vector<uint8_t> hw(0x10000, 0xFF);
    hw[0] = 0x00; hw[1] = 0x0B; hw[2] = 0x00; hw[3] = 0x09;   // rts ; nop
    auto s = dts::MakeSnapshot(hw);
    uint32_t e = 0;
    std::string why, doubt;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!RtsScanEntry(*s, 0x0600FFFEu, e, &why, &doubt));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  64 KiB of data after an rts: %.1f ms\n", ms);
    CHECK(ms < 250.0);   // a few ms even under a sanitizer; the per-word search took about 1000
}

// When the scan has no answer at all, a known entry whose flow stops short of the address is not
// taken; one whose flow cannot be followed (Unknown) still is, as before.
void TestScanFailsKnownMustReach()
{
    std::vector<uint8_t> hw(0x80000, 0);
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    const uint32_t F = 0x06070000u;
    put(F, { 0xE000, 0x000B, 0x0009 });                    // far: mov #0,r0 ; rts ; nop
    put(F + 0x06, { 0x7001, 0x000B, 0x0009 });
    put(F + 0x0C, { 0x000B, 0x0009, 0xFFFF, 0xFFFF });     // rts ; nop ; two words that do not decode
    const uint32_t X = F + 0x14;
    put(X, { 0x452B,                                       // jmp @r5 (a switch the finder cannot follow)
             0x0009,
             0x7001, 0x7001, 0x000B, 0x0009 });
    const uint32_t T = X + 6;
    auto s = dts::MakeSnapshot(hw);

    uint32_t e = 0;
    std::string why;
    CHECK(!RtsScanEntry(*s, T, e, &why));                  // no start after the data provably reaches T
    std::printf("  scan: %s\n", why.c_str());

    FinderHints farOnly;
    farOnly.callSiteTargets.insert(F);
    EntryGuess g = FindFunctionContaining(*s, T, farOnly);
    std::printf("  far entry, no scan: %s %s\n", g.ok ? "entry" : "fail", g.why.c_str());
    CHECK(!g.ok && g.why.find("never reaches") != std::string::npos);

    FinderHints nearHint;   // not "near": <windows.h> defines it away
    nearHint.callSiteTargets.insert(X);
    g = FindFunctionContaining(*s, T, nearHint);
    CHECK(g.ok && g.entry == X && g.source == EntrySource::CallSite);
}

// A body with two entries, the outer one falling into the inner (Shining Force III 0600E868 / 0600E882):
// the outer entry, known, still answers for an address past the inner one; with both known, the
// nearer one does.
void TestTwoEntryBody()
{
    std::vector<uint8_t> hw(0x80000, 0);
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    const uint32_t O = 0x06060000u, I = O + 8;
    put(O - 4, { 0x000B, 0x0009 });
    put(O, { 0x6021,                                       // mov.w @r2,r0     <- wait
             0xC802,                                       // tst #2,r0
             0x89FC,                                       // bt O
             0x7001,                                       // add #1,r0
             0x4F22,                                       // I: sts.l pr,@-r15
             0x7401, 0x7401, 0x4F26, 0x000B, 0x0009 });
    auto s = dts::MakeSnapshot(hw);
    FinderHints outer;
    outer.callSiteTargets.insert(O);
    EntryGuess g = FindFunctionContaining(*s, I + 4, outer);
    CHECK(g.ok && g.entry == O && g.source == EntrySource::CallSite);
    FinderHints both;
    both.callSiteTargets.insert(O);
    both.callSiteTargets.insert(I);
    g = FindFunctionContaining(*s, I + 4, both);
    CHECK(g.ok && g.entry == I && g.source == EntrySource::CallSite);
    g = FindFunctionContaining(*s, I + 4, FinderHints());
    CHECK(g.ok && g.entry == O && g.source == EntrySource::RtsScan);
}

void TestScanFloor()
{
    std::vector<uint8_t> hw;
    auto put = [&](uint32_t a, std::initializer_list<uint16_t> words) {
        size_t off = a - 0x06000000u;
        for (uint16_t w : words) { dts::Put16(hw, off, w); off += 2; }
    };
    put(0x06000000u, { 0x000B, 0x0009, 0x6043, 0x7001, 0x000B, 0x0009 });   // rts at the base
    auto s = dts::MakeSnapshot(hw);
    uint32_t e = 0;
    CHECK(RtsScanEntry(*s, 0x06000006u, e) && e == 0x06000004u);
    CHECK(RtsScanEntry(*s, 0x06000004u, e) && e == 0x06000004u);

    // An rts exactly kMaxFunctionSpan below the address, and one at floor + 2.
    std::vector<uint8_t> hw2;
    const uint32_t a = 0x06020000u;
    for (uint32_t rts : { a - kMaxFunctionSpan, a - kMaxFunctionSpan + 2 })
    {
        hw2.assign(0x30000, 0);
        for (uint32_t x = rts + 4; x < a + 8; x += 2) dts::Put16(hw2, x - 0x06000000u, 0x7001);   // add #1,r0
        dts::Put16(hw2, rts - 0x06000000u, 0x000B);
        dts::Put16(hw2, rts + 2 - 0x06000000u, 0x0009);
        auto s2 = dts::MakeSnapshot(hw2);
        std::string why;
        const bool ok = RtsScanEntry(*s2, a, e, &why);
        std::printf("  rts at floor%s: %s\n", rts == a - kMaxFunctionSpan ? "" : " + 2", ok ? "found" : why.c_str());
        CHECK(ok && e == rts + 4);
    }
}

void TestBoundsPersistence(const std::string& scratch)
{
    const std::string path = dts::Join(scratch, "saturn_function_bounds.txt");
    FunctionBounds b;
    CHECK(b.Load(path));   // missing: empty, not an error
    CHECK(b.Entries().empty());
    b.SetEntry(0x26008020u);   // stored canonically
    b.SetEntry(kF1);
    b.SetEntry(0x66000000u);   // not memory: ignored
    CHECK(b.Save(path));
    FunctionBounds c;
    CHECK(c.Load(path));
    CHECK(c.Entries() == (std::set<uint32_t>{ kF1, kF2 }));
    c.ClearEntry(kF1);
    CHECK(c.Entries() == (std::set<uint32_t>{ kF2 }));
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::printf("usage: %s <scratch dir>\n", argv[0]);
        return 2;
    }
    dts::PrepareProcess();
    const auto start = std::chrono::steady_clock::now();
    const std::string scratch = argv[1];
    dts::RemoveTree(scratch);
    CHECK(sfe::MakeDirectory(scratch));
    RUN(TestRtsScan());
    RUN(TestLadder());
    RUN(TestCallTargets());
    RUN(TestScanFloor());
    RUN(TestBoundaries());
    RUN(TestAfterEndlessLoop());
    RUN(TestPrologueNotLiteral());
    RUN(TestDataBeforePointerOnlyFunction());
    RUN(TestLongDataAfterRtsIsCheap());
    RUN(TestScanFailsKnownMustReach());
    RUN(TestTwoEntryBody());
    RUN(TestBoundsPersistence(scratch));
    dts::RemoveTree(scratch);
    return dts::Finish("Sh2FunctionFinderTests", start);
}
