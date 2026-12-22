// Timeline profiler, step 0 (Docs/ProfilerTimelinePlan.md, section 3): the timing spike. The REAL patched Mednafen
// sources are run and, at the moment each existing hardware-event hook fires, the producer's OWN clock is read
// from the emulator's state. Nothing here adds a hook: the hooks apply.py already injects for the event log are
// the observation points, and what is established is which clock is trustworthy at each of them, how it relates
// to the time the hook is called, and what the frame rebase does to it. The results are written up in
// Docs/ProfilerTimelineStep0.md; every figure in that document's tables is an Expect() below.
//
// Two programs are built from this one file, as for hwev_harness.cpp:
//
//   SE_VDP1_CPP  the patched vdp1.cpp. Draw start (register write, and frame-buffer swap), draw end, the
//                relation between the emulated completion time and the command-work model, a draw that crosses
//                a frame rebase, and the terminations no hook reports today (ENDR, restart).
//   SE_SS_CPP    the patched ss.cpp: the SH-2 core (Step and the slave's resumable copy), the SCU and its DMA.
//                Exception entry on each CPU's own clock, the SLEEP pseudo-step, RTE and its delay slot, SCU DMA
//                start / modelled finish / observed end, and what RebaseTS-time adjustment does to each clock.
//
//   SE_SS_CPP + SE_TL_REAL_DSP  the same, linked with the emulator's own scu_dsp_*.cpp, running real DSP programs:
//                start, END, pause and resume on the DSP's clock, and a running DSP across the rebase.
//
// Built and run by Integration/Mednafen/check_component.py (tl_vdp1, tl_sh2, tl_dsp).
#if defined(SE_VDP1_CPP)
#include SE_VDP1_CPP
#else
#include SE_SS_CPP
#endif

#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
int gFail = 0;
void Expect(const char* what, long long got, long long want)
{
    if (got != want) { std::printf("FAIL: %s: got %lld, want %lld\n", what, got, want); ++gFail; }
    else std::printf("  ok  %s = %lld\n", what, got);
}
void ExpectRange(const char* what, long long got, long long lo, long long hi)
{
    if (got < lo || got > hi) { std::printf("FAIL: %s: got %lld, want %lld..%lld\n", what, got, lo, hi); ++gFail; }
    else std::printf("  ok  %s = %lld (in %lld..%lld)\n", what, got, lo, hi);
}
}

#if defined(SE_VDP1_CPP)
// ------------------------------------------------------------------------------------------------------------
// VDP1
// ------------------------------------------------------------------------------------------------------------
namespace MDFN_IEN_SS
{
uint32 ss_horrible_hacks;
int32 SH7095_mem_timestamp;
event_list_entry events[SS_EVENT__COUNT];
void SS_SetEventNT(event_list_entry*, const sscpu_timestamp_t) {}
void SS_SetPhysMemMap(uint32, uint32, uint16*, uint32, bool) {}
void SCU_SetInt(unsigned, bool) {}
static bool gDmaHold;   // a C-bus to VDP1 DMA is holding VDP1: Update() throws its budget away
bool SCU_CheckVDP1HaltKludge(void) { return gDmaHold; }
namespace VDP2 { sscpu_timestamp_t Update(sscpu_timestamp_t t) { return t; } }
namespace VDP1
{
int32 CMD_NormalSprite(const uint16*) { return 400; }
int32 RESUME_Sprite(const uint16*) { return 0; }
int32 CMD_ScaledSprite(const uint16*) { return 0; }
int32 CMD_DistortedSprite(const uint16*) { return 0; }
int32 CMD_Polygon(const uint16*) { return 0; }
int32 CMD_Line(const uint16*) { return 0; }
int32 RESUME_Polygon(const uint16*) { return 0; }
int32 RESUME_Line(const uint16*) { return 0; }
}
}
using namespace MDFN_IEN_SS;

// What VDP1's own state was when a hook fired.
struct Seen { unsigned kind; unsigned a[4]; int32 lastts, cycleCounter, memTs; };
static std::vector<Seen> gSeen;
extern "C"
{
unsigned long long SeSsPerfC[SE_PERF_COUNT];
unsigned int SeSsCacheMode;
unsigned int SeSsHwEvMask;
void SeMednafenHwEvent(unsigned kind, int, unsigned, unsigned a0, unsigned a1, unsigned a2, unsigned a3)
{
    Seen s = { kind, { a0, a1, a2, a3 }, VDP1::lastts, VDP1::CycleCounter, SH7095_mem_timestamp };
    gSeen.push_back(s);
}
}

namespace
{
enum : uint16 { END = 0x8000, SPRITE = 0x0000 };
enum { GRAN = 263 };   // VDP1_UpdateTimingGran: the budget StartDrawing seeds and the cap Update() applies

// Budget Update() threw away at its cap, summed. Computed here from the state before each call, because no hook
// reports it; a timeline producer that wants the work-model end needs this figure from a hook of its own.
long long gCapLoss;
// Budget the CPU-access slowdown paths debit outside the command-work counter. No hook or counter reports it.
long long gSlowdown;
sscpu_timestamp_t Upd(sscpu_timestamp_t ts)
{
    const long long before = VDP1::CycleCounter, cycles = ts - VDP1::lastts;
    if (before + cycles > GRAN) gCapLoss += before + cycles - GRAN;
    return VDP1::Update(ts);
}

void Fresh()
{
    std::memset(SeSsPerfC, 0, sizeof SeSsPerfC);
    ss_horrible_hacks = 0;
    VDP1::Reset(true);
    VDP1::lastts = 0;
    SH7095_mem_timestamp = 0;
    gSeen.clear();
    gCapLoss = 0;
    gSlowdown = 0;
    gDmaHold = false;
    SeSsHwEvMask = SE_HWEV_EN_VDP1;
}
void Cmd(unsigned n, uint16 w0) { VDP1::VRAM[n * 16] = w0; }
// A register write at bus time `ts` (WriteReg runs Update(SH7095_mem_timestamp) before it acts).
void Reg(sscpu_timestamp_t ts, unsigned r, uint16 v)
{
    const long long before = VDP1::CycleCounter, cycles = ts - VDP1::lastts;
    if (before + cycles > GRAN) gCapLoss += before + cycles - GRAN;
    SH7095_mem_timestamp = ts;
    VDP1::Write16_DB(0x100000 + (r << 1), v);
}
// PTMR = 1 at bus time `ts`: draw now. Budget capped away while VDP1 was idle before it is not the draw's loss.
void StartAt(sscpu_timestamp_t ts) { Reg(ts, 0x2, 1); gCapLoss = 0; }
const Seen* Find(unsigned kind, size_t nth = 0)
{
    for (size_t i = 0; i < gSeen.size(); i++)
        if (gSeen[i].kind == kind && nth-- == 0) return &gSeen[i];
    return nullptr;
}
size_t Count(unsigned kind)
{
    size_t n = 0;
    for (size_t i = 0; i < gSeen.size(); i++) n += gSeen[i].kind == kind;
    return n;
}

// Run an active draw to its end, calling Update() `late` cycles after each time it asked for. Returns the
// timestamp of the Update() in which the draw ended.
sscpu_timestamp_t RunToEnd(sscpu_timestamp_t first, int late)
{
    sscpu_timestamp_t t = first, nt = Upd(t);
    for (unsigned i = 0; i < 1000 && VDP1::DrawingActive; i++) { t = nt + late; nt = Upd(t); }
    return t;
}

// The relation the document states. With t0 the start, W every cycle debited as command work, L the budget lost at
// the cap for time elapsed after t0 (credit for time before the start is never the draw's), H the budget discarded
// while a DMA held VDP1, and S the budget debited by the CPU-access slowdown,
//   t0 + W  ==  T_end + (GRAN - c_end) - L - H - S
// It is budget conservation, so it holds only where the budget is a running balance: not in instant-draw mode,
// which replaces the budget outright.
// where T_end is VDP1's clock when the END hook fires and c_end the budget left at that moment.
void CheckModel(const char* what, long long t0)
{
    char nm[200];
    const Seen* e = Find(SE_HWEV_K_VDP1_DRAW_END);
    std::snprintf(nm, sizeof nm, "%s: a draw end was reported", what);
    Expect(nm, e != nullptr, 1);
    if (!e) return;
    const long long W = (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES];
    const long long H = (long long)SeSsPerfC[SE_PERF_VDP1_DMA_DISCARDED];
    std::snprintf(nm, sizeof nm, "%s: work-model end t0 + W equals T_end + (263 - c_end) - L - H - S", what);
    Expect(nm, e->lastts + (GRAN - e->cycleCounter) - gCapLoss - H - gSlowdown, t0 + W);
    // END is acted on only with budget left: the fetch debit yields first when it runs out.
    std::snprintf(nm, sizeof nm, "%s: budget left at the END command", what);
    ExpectRange(nm, e->cycleCounter, 1, GRAN - 16);
}
}

int main()
{
    VDP1::Init();

    std::printf("draw start by a PTMR write: VDP1's clock IS the bus time of the write\n");
    Fresh();
    Cmd(0, END);
    StartAt(1000);
    {
        const Seen* s = Find(SE_HWEV_K_VDP1_DRAW_START);
        Expect("start reported", s != nullptr, 1);
        if (s)
        {
            Expect("start: lastts at the hook", s->lastts, 1000);
            Expect("start: lastts == SH7095_mem_timestamp", s->lastts, s->memTs);
        }
        Expect("after StartDrawing the budget is the seed", VDP1::CycleCounter, GRAN);
    }

    std::printf("draw end: the hook fires inside Update(ts) with lastts == ts (the emulated completion time)\n");
    {
        // The register write asked for an Update one cycle later (nt = mem timestamp + 1).
        const sscpu_timestamp_t tEnd = RunToEnd(1001, 0);
        const Seen* e = Find(SE_HWEV_K_VDP1_DRAW_END);
        Expect("end reported", e != nullptr, 1);
        if (e)
        {
            Expect("end: lastts at the hook is the Update timestamp", e->lastts, tEnd);
            Expect("end: END-only table completes in the first Update", e->lastts, 1001);
            Expect("end: budget left (263 - 16)", e->cycleCounter, GRAN - 16);
        }
        Expect("cap loss: the one cycle the first Update added to a full budget", gCapLoss, 1);
        CheckModel("END-only table", 1000);
        Expect("END-only table: work-model end", 1000 + (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES], 1016);
    }

    std::printf("two sprites, every Update on time: emulated completion leads the work model by under one quantum\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, END);
    StartAt(5000);
    {
        const sscpu_timestamp_t tEnd = RunToEnd(5001, 0);
        const long long W = (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES];
        Expect("work: 3 fetches + 2 sprites", W, 3 * 16 + 2 * 400);
        CheckModel("two sprites on time", 5000);
        Expect("cap loss with on-time Updates is the first cycle only", gCapLoss, 1);
        // lead = (t0 + W) - T_end = 263 - c_end - loss, and c_end is in 1..247
        ExpectRange("lead of the emulated end over the work-model end", 5000 + W - tEnd, 16 - 1, GRAN - 1 - 1);
        Expect("exact lead in this scenario", 5000 + W - tEnd, 5000 + 848 - tEnd);
        std::printf("       (T_end = %d, t0 + W = %lld)\n", (int)tEnd, 5000 + W);
    }

    std::printf("the same table with every Update 50 cycles late: the model still holds once cap loss is counted\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, END);
    StartAt(5000);
    {
        const sscpu_timestamp_t tEnd = RunToEnd(5001, 50);
        CheckModel("two sprites, late Updates", 5000);
        std::printf("       (T_end = %d, cap loss = %lld)\n", (int)tEnd, gCapLoss);
    }

    std::printf("a DMA holds VDP1 for one Update: the discarded budget is a term of its own, H\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, END);
    StartAt(5000);
    {
        gDmaHold = true;
        Upd(5001);                                 // 263 + 1, capped to 263 (L = 1), then all 263 thrown away
        gDmaHold = false;
        Expect("budget discarded by the hold, H", SeSsPerfC[SE_PERF_VDP1_DMA_DISCARDED], 263);
        Expect("no work was done while held", SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES], 0);
        const sscpu_timestamp_t tEnd = RunToEnd(5264, 0);
        CheckModel("two sprites, one held Update", 5000);
        // Without H the right-hand side is 263 too large: the identity must fail if the term is ignored.
        const Seen* e = Find(SE_HWEV_K_VDP1_DRAW_END);
        if (e) Expect("the same sum without H overshoots by exactly H",
                      e->lastts + (GRAN - e->cycleCounter) - gCapLoss - (5000 + (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES]), 263);
        std::printf("       (T_end = %d: the elapsed draw includes the DMA wait, the command work does not)\n", (int)tEnd);
    }

    std::printf("CPU access during a draw (slowdown hack on): the debit is outside command work, a term of its own, S\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, END);
    StartAt(5000);
    {
        ss_horrible_hacks = HORRIBLEHACK_VDP1RWDRAWSLOWDOWN;
        const sscpu_timestamp_t nt = Upd(5001);
        Expect("still drawing at the accesses", VDP1::DrawingActive ? 1 : 0, 1);
        const long long workBefore = (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES];
        int c = VDP1::CycleCounter;
        VDP1::Write_CheckDrawSlowdown(0x05C00000, 5100);   // VRAM write: up to 25 cycles
        Expect("a VRAM write debits 25", c - VDP1::CycleCounter, 25);
        gSlowdown += c - VDP1::CycleCounter;
        c = VDP1::CycleCounter;
        VDP1::Read_CheckDrawSlowdown(0x05C80000, 5120);    // frame-buffer read: 44, limited to the 20 cycles since
        Expect("a frame-buffer read 20 cycles later debits 20", c - VDP1::CycleCounter, 20);
        gSlowdown += c - VDP1::CycleCounter;
        Expect("the work counter does not see either debit", (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES], workBefore);
        RunToEnd(nt, 0);
        CheckModel("two sprites, two CPU accesses", 5000);
        const Seen* e = Find(SE_HWEV_K_VDP1_DRAW_END);
        if (e) Expect("the same sum without S overshoots by exactly S",
                      e->lastts + (GRAN - e->cycleCounter) - gCapLoss - (5000 + (long long)SeSsPerfC[SE_PERF_VDP1_WORK_CYCLES]), 45);
    }

    std::printf("a draw that crosses the frame rebase: AdjustTS shifts lastts linearly, nothing is clamped\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, SPRITE); Cmd(3, END);
    StartAt(9000);
    {
        sscpu_timestamp_t nt = Upd(9001);
        Expect("still drawing before the rebase", VDP1::DrawingActive ? 1 : 0, 1);
        // The frame ends at 9100: ForceEventUpdates(end_ts) runs the handler, then the clocks move by -end_ts.
        const int endTs = 9100;
        nt = Upd(endTs);
        Expect("lastts after the forced update is end_ts", VDP1::lastts, endTs);
        const int ccBefore = VDP1::CycleCounter;
        VDP1::AdjustTS(-endTs);
        nt -= endTs;
        Expect("lastts after AdjustTS(-end_ts)", VDP1::lastts, 0);
        Expect("the budget is untouched by the rebase", VDP1::CycleCounter, ccBefore);
        Expect("still drawing after the rebase", VDP1::DrawingActive ? 1 : 0, 1);
        RunToEnd(nt, 0);
        Expect("one start, one end across the boundary", Count(SE_HWEV_K_VDP1_DRAW_START) * 10 + Count(SE_HWEV_K_VDP1_DRAW_END), 11);
        // In the new frame's coordinates the start was at 9000 - 9100 = -100: a signed frame-relative value.
        CheckModel("draw across the rebase, in the new frame's coordinates", 9000 - endTs);
    }

    std::printf("draw start by a frame-buffer swap: lastts at the hook is STALE; the event timestamp is the start\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, END);
    Reg(100, 0x1, 0);                              // FBCR: automatic swap every frame
    Reg(100, 0x2, 2);                              // PTMR = 2: start when the frame buffer swaps
    {
        VDP1::SetHBVB(200, false, true);           // enter v-blank
        VDP1::SetHBVB(300, true, true);
        VDP1::SetHBVB(400, false, false);          // leave v-blank
        gSeen.clear();
        const int before = VDP1::lastts;
        VDP1::SetHBVB(70000, true, false);         // first h-blank outside v-blank: swap, then StartDrawing
        const Seen* sw = Find(SE_HWEV_K_VDP1_FB_SWAP);
        const Seen* st = Find(SE_HWEV_K_VDP1_DRAW_START);
        Expect("swap reported", sw != nullptr, 1);
        Expect("start reported", st != nullptr, 1);
        if (sw && st)
        {
            Expect("swap: lastts at the hook is the last Update, not the event", sw->lastts, before);
            Expect("start: lastts at the hook is the last Update, not the event", st->lastts, before);
            Expect("start: that is 69,900 cycles before the event that caused it", 70000 - st->lastts, 69900);
        }
        Expect("after SetHBVB, lastts is the event timestamp (StartDrawing is followed by Update(event))", VDP1::lastts, 70000);
        // SetHBVB calls StartDrawing() and then Update(event) with lastts still stale, so that first Update adds
        // the 69,900 cycles that elapsed BEFORE the draw to the freshly seeded budget and discards all of them at
        // the cap. That is not the draw's loss: L counts only budget discarded for time after t0. With L defined
        // that way the relation holds for a swap start with t0 = the event timestamp. Counting the pre-start
        // discard would put the right-hand side 69,900 short.
        Expect("budget after the swap start's own Update: the full seed, no more", VDP1::CycleCounter <= GRAN ? 1 : 0, 1);
        Expect("pre-start elapsed time discarded by that Update (not part of L)", 70000 - before, 69900);
        gCapLoss = 0;
        RunToEnd(70263, 0);
        CheckModel("swap start, t0 = event timestamp", 70000);
    }

    std::printf("ENDR ends a draw with NO hook: the timeline needs a site of its own here\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, SPRITE); Cmd(2, END);
    Reg(2000, 0x2, 1);
    Upd(2001);
    Expect("drawing before ENDR", VDP1::DrawingActive ? 1 : 0, 1);
    Expect("the yield left the budget negative", VDP1::CycleCounter < 0 ? 1 : 0, 1);
    Reg(2100, 0x6, 0);
    Expect("drawing after ENDR", VDP1::DrawingActive ? 1 : 0, 0);
    Expect("no draw-end event for ENDR", Count(SE_HWEV_K_VDP1_DRAW_END), 0);
    Expect("ENDR clamps a negative budget to 0", VDP1::CycleCounter, 0);
    Expect("lastts at ENDR is the bus time of the write", VDP1::lastts, 2100);

    std::printf("a restart ends the previous draw with no end event; the second start says so in arg1\n");
    Fresh();
    Cmd(0, SPRITE); Cmd(1, END);
    Reg(3000, 0x2, 1);
    Reg(3040, 0x2, 1);
    Expect("two starts", Count(SE_HWEV_K_VDP1_DRAW_START), 2);
    Expect("no end between them", Count(SE_HWEV_K_VDP1_DRAW_END), 0);
    {
        const Seen* s2 = Find(SE_HWEV_K_VDP1_DRAW_START, 1);
        if (s2)
        {
            Expect("second start: previous draw still active", s2->a[1], 1);
            Expect("second start: lastts is its own bus time", s2->lastts, 3040);
        }
    }

    std::printf("an invalid command (low nibble >= 0xC) ends a draw with NO hook\n");
    Fresh();
    Cmd(0, 0x000C);
    Reg(4000, 0x2, 1);
    Upd(4001);
    Expect("drawing after the invalid command", VDP1::DrawingActive ? 1 : 0, 0);
    Expect("no draw-end event for it", Count(SE_HWEV_K_VDP1_DRAW_END), 0);

    std::printf("%s\n", gFail ? "FAILED" : "PASSED");
    return gFail ? 1 : 0;
}

#else
// ------------------------------------------------------------------------------------------------------------
// SH-2 core, SCU, SCU DMA
// ------------------------------------------------------------------------------------------------------------
// The clocks at the moment a hook called the glue.
struct Seen { unsigned kind; int cpu; unsigned a[4]; int32 ts0, ts1, memTs, dmaTime, dmaRunUntil, finish[3]; };
static std::vector<Seen> gSeen;
// The log's own records (it stamps every one with the MASTER's timestamp: SE_MDFN_HWEV_TS).
static std::vector<SeHwEvent> gLog;
extern "C"
{
void SeHarnessGlueEvent(unsigned kind, int cpu, unsigned pc, unsigned a0, unsigned a1, unsigned a2, unsigned a3);
void SeHarnessGlueDmac(int cpu, unsigned runMask, unsigned ch0chcr, unsigned sar0, unsigned dar0, unsigned tcr0,
                       unsigned ch1chcr, unsigned sar1, unsigned dar1, unsigned tcr1);
void SeMednafenHwEvent(unsigned kind, int cpu, unsigned pc, unsigned a0, unsigned a1, unsigned a2, unsigned a3)
{
    using namespace MDFN_IEN_SS;
    Seen s = { kind, cpu, { a0, a1, a2, a3 }, CPU[0].timestamp, CPU[1].timestamp, SH7095_mem_timestamp,
               SCU_DMA_TimeCounter, SCU_DMA_RunUntil,
               { DMALevel[0].FinishTime, DMALevel[1].FinishTime, DMALevel[2].FinishTime } };
    gSeen.push_back(s);
    SeHarnessGlueEvent(kind, cpu, pc, a0, a1, a2, a3);
}
// The on-chip DMAC's recalc hook: which channels can run, and the clocks at that moment.
struct DmacSeen { int cpu; unsigned runMask; int32 dmaTs, memTs, cpuTs; };
static std::vector<DmacSeen> gDmac;
void SeMednafenDmacRecalc(int cpu, unsigned runMask, unsigned ch0chcr, unsigned sar0, unsigned dar0, unsigned tcr0,
                          unsigned ch1chcr, unsigned sar1, unsigned dar1, unsigned tcr1)
{
    using namespace MDFN_IEN_SS;
    DmacSeen d = { cpu, runMask, CPU[cpu].DMA_Timestamp, SH7095_mem_timestamp, CPU[cpu].timestamp };
    gDmac.push_back(d);
    SeHarnessGlueDmac(cpu, runMask, ch0chcr, sar0, dar0, tcr0, ch1chcr, sar1, dar1, tcr1);
}
void SeHarnessHwSink(const SeHwEvent* ev) { gLog.push_back(*ev); }
void SeMednafenSetHwEvents(unsigned int mask);
void SeMednafenStateLoaded(int slaveOn);
}

namespace Mednafen
{
MDFNGI* MDFNGameInfo;
const std::vector<CheatFormatStruct> CheatFormatInfo_Empty;
}
extern "C" { char SeHarnessNvfsStorage[512] asm("_ZN8Mednafen4NVFSE") __attribute__((visibility("hidden"), aligned(64))); }
namespace MDFN_IEN_SS
{
CartInfo Cart;
const std::vector<InputPortInfoStruct> SMPC_PortInfo;
#if !defined(SE_TL_REAL_DSP)
// tl_sh2 never executes a DSP instruction. tl_dsp links the emulator's own scu_dsp_*.cpp instead of these.
void (*const DSP_GenFuncTable[2][16][8][8][4])(void) = {};
void (*const DSP_MVIFuncTable[2][16][128])(void) = {};
void (*const DSP_JMPFuncTable[2][128])(void) = {};
void (*const DSP_MiscFuncTable[2][4])(void) = {};
#endif
namespace VDP1
{
uint16 VRAM[0x40000];
uint16 FB[2][0x20000];
MDFN_FASTCALL void Write_CheckDrawSlowdown(uint32 A, sscpu_timestamp_t time_thing) {}
MDFN_FASTCALL void Read_CheckDrawSlowdown(uint32 A, sscpu_timestamp_t time_thing) {}
MDFN_FASTCALL void Write8_DB(uint32 A, uint16 DB) {}
MDFN_FASTCALL void Write16_DB(uint32 A, uint16 DB) {}
MDFN_FASTCALL uint16 Read16_DB(uint32 A) { return 0; }
}
namespace VDP2
{
uint32 Write8_DB(uint32 A, uint16 DB) { return 0; }
uint32 Write16_DB(uint32 A, uint16 DB) { return 0; }
uint16 Read16_DB(uint32 A) { return 0; }
}
uint16 SOUND_Read16(uint32 A) { return 0; }
void SOUND_Write8(uint32 A, uint8 V) {}
void SOUND_Write16(uint32 A, uint16 V) {}
void CDB_Write_DBM(uint32 offset, uint16 DB, uint16 mask) {}
uint16 CDB_Read(uint32 offset) { return 0; }
void SMPC_Write(const sscpu_timestamp_t timestamp, uint8 A, uint8 V) {}
uint8 SMPC_Read(const sscpu_timestamp_t timestamp, uint8 A) { return 0; }
}

using namespace MDFN_IEN_SS;

namespace
{
const uint32 WRAML_A = 0x00200000, WRAMH_A = 0x06000000, SCSP_A = 0x05A00000;
const uint32 VBR_A = WRAMH_A + 0x1000, STACK_A = WRAMH_A + 0x10000;

void MapFast()
{
    for (uint64 A = 0; A < (1ULL << 32); A += (1U << SH7095_EXT_MAP_GRAN_BITS))
        SH7095_FastMap[A >> SH7095_EXT_MAP_GRAN_BITS] = (uintptr_t)fmap_dummy - A;
    SS_SetPhysMemMap(0x00000000, 0x000FFFFF, BIOSROM, sizeof(BIOSROM), false);
    SS_SetPhysMemMap(0x00200000, 0x002FFFFF, WorkRAML, sizeof(WorkRAML), true);
    SS_SetPhysMemMap(0x06000000, 0x07FFFFFF, WorkRAMH, sizeof(WorkRAMH), true);
}
void W16(uint32 A, uint16 V) { ne16_wbo_be<uint16>(WorkRAMH, A & 0xFFFFF, V); }
void W32(uint32 A, uint32 V) { ne16_wbo_be<uint32>(WorkRAMH, A & 0xFFFFF, V); }

void Fresh(unsigned n, int32 ts)
{
    SH7095& c = CPU[n];
    c.timestamp = ts;
    c.Init(false, false);
    c.Reset(true, false);
    c.SetCCR(SH7095::CCR_CP);
    c.SetCCR(0);
    c.SetRegister(SH7095::GSREG_VBR, VBR_A);
    c.SetRegister(SH7095::GSREG_R0 + 15, STACK_A);
    c.SetRegister(SH7095::GSREG_SR, 0);
    c.EPending = 0;
    c.MA_until = 0;
    c.timestamp = ts;
    gSeen.clear();
    gLog.clear();
}
// `op` at `pc` in the decode stage, `next` behind it, NOPs after that. PC is the fetch pointer: pc + 4.
void Prime(unsigned n, uint32 pc, uint16 op, uint16 next = 0x0009)
{
    SH7095& c = CPU[n];
    W16(pc, op);
    W16(pc + 2, next);
    for (unsigned i = 2; i < 16; i++) W16(pc + i * 2, 0x0009);
    c.PC = pc + 4;
    c.Pipe_ID = op | ((uint32)InstrDecodeTab[op] << 24);
    c.Pipe_IF = next;
    c.IBuffer = ((uint32)next << 16) | 0x0009;
    c.EPending = 0;
    c.MA_until = 0;
}
void StepMaster() { CPU[0].Step<0, false, false>(); }
void Handler(uint32 vec, uint32 addr) { W32(VBR_A + vec * 4, addr); }
const Seen* Find(unsigned kind, size_t nth = 0)
{
    for (size_t i = 0; i < gSeen.size(); i++)
        if (gSeen[i].kind == kind && nth-- == 0) return &gSeen[i];
    return nullptr;
}

void ExceptionClocks()
{
    std::printf("exception entry: the hook sees the taking CPU's own timestamp; the log stamps the master's\n");
    SeMednafenSetHwEvents(SE_HWEV_EN_CPU_EXC);

    // Master at 5000, slave off.
    CPU[1].timestamp = SS_EVENT_DISABLED_TS;
    SH7095_mem_timestamp = 5000;
    Fresh(0, 5000);
    Handler(4, WRAMH_A + 0x2000);
    Prime(0, WRAMH_A + 0x100, 0xFFFF);              // illegal instruction
    StepMaster();
    {
        const Seen* e = Find(SE_HWEV_K_SH2_EXCEPTION);
        Expect("master exception reported", e != nullptr, 1);
        if (e)
        {
            // The hook runs inside the step, after Exception() has pushed SR and PC: the CPU's clock has already
            // advanced past the instruction's start and is not past the step's end.
            ExpectRange("master: its timestamp at the hook is inside the step", e->ts0, 5000, CPU[0].timestamp);
            std::printf("       (step 5000 -> %d, hook at %d)\n", (int)CPU[0].timestamp, (int)e->ts0);
            Expect("master: the log's stamp is the same clock", gLog.empty() ? -1 : (long long)gLog[0].ts, e->ts0);
        }
    }

    // Slave at 9000 while the master sits at 5000: the two clocks legitimately differ inside a run slice.
    Fresh(0, 5000);
    Fresh(1, 9000);
    Handler(4, WRAMH_A + 0x3000);
    Prime(1, WRAMH_A + 0x600, 0xFFFF);
    for (unsigned i = 0; i < 4 && !Find(SE_HWEV_K_SH2_EXCEPTION); i++) CPU[1].RunSlaveUntil(CPU[1].timestamp + 8);
    {
        const Seen* e = Find(SE_HWEV_K_SH2_EXCEPTION);
        Expect("slave exception reported", e != nullptr, 1);
        if (e)
        {
            Expect("slave: reported for cpu 1", e->cpu, 1);
            ExpectRange("slave: its own timestamp at the hook", e->ts1, 9000, CPU[1].timestamp);
            Expect("slave: the master's clock was not moved", e->ts0, 5000);
            Expect("slave: the log stamped the MASTER's clock on a slave event", gLog.empty() ? -1 : (long long)gLog[0].ts, 5000);
            std::printf("       (the stamp is %d cycles away from the slave's own clock)\n", (int)(e->ts1 - 5000));
        }
    }
    CPU[1].timestamp = SS_EVENT_DISABLED_TS;
    SeMednafenSetHwEvents(0);
}

void SleepSteps()
{
    std::printf("SLEEP: each idle pseudo-step is exactly 3 cycles and contiguous with the next (coalescible)\n");
    SH7095_mem_timestamp = 100;
    Fresh(0, 100);
    Prime(0, WRAMH_A + 0x800, 0x001B);              // SLEEP
    std::memset(SeSsPerfC, 0, sizeof(unsigned long long) * SE_PERF_COUNT);
    StepMaster();                                   // executes SLEEP: the CPU enters the sleep state
    const int32 enter = CPU[0].timestamp;
    const unsigned long long idleAtEnter = SeSsPerfC[SE_PERF_SH2_SLEEP + 0];
    int32 prev = enter;
    bool contiguous = true;
    for (unsigned i = 0; i < 100; i++)
    {
        StepMaster();
        if (CPU[0].timestamp - prev != 3) contiguous = false;
        prev = CPU[0].timestamp;
    }
    Expect("100 idle steps advance the clock by 300", CPU[0].timestamp - enter, 300);
    Expect("every step was exactly 3 cycles", contiguous ? 1 : 0, 1);
    Expect("the idle counter integrates to the same interval", (long long)(SeSsPerfC[SE_PERF_SH2_SLEEP + 0] - idleAtEnter), 300);
    std::printf("       (SLEEP itself: %d cycles, of which %llu were already counted as idle)\n", (int)(enter - 100), idleAtEnter);
}

void RteSlot()
{
    std::printf("RTE: the op redirects the pipeline; the delay-slot instruction runs in the NEXT dispatch\n");
    SH7095_mem_timestamp = 0;
    Fresh(0, 0);
    // Stack: return PC, then SR. The slot is ADD #1,R1; the return target starts with ADD #16,R1.
    const uint32 retPc = WRAMH_A + 0xA00;
    W32(STACK_A, retPc);
    W32(STACK_A + 4, 0x000000F0);
    W16(retPc, 0x7110);                              // ADD #16,R1
    for (unsigned i = 1; i < 8; i++) W16(retPc + i * 2, 0x0009);
    CPU[0].SetRegister(SH7095::GSREG_R0 + 1, 0);
    Prime(0, WRAMH_A + 0x900, 0x002B, 0x7101);       // RTE ; ADD #1,R1 (delay slot)
    const int32 t0 = CPU[0].timestamp;
    StepMaster();
    const int32 tRte = CPU[0].timestamp;
    Expect("after the RTE dispatch: SR already restored", CPU[0].GetRegister(SH7095::GSREG_SR, nullptr, 0) & 0xF0, 0xF0);
    Expect("after the RTE dispatch: both words popped", CPU[0].R[15], STACK_A + 8);
    Expect("after the RTE dispatch: the slot has NOT executed", CPU[0].R[1], 0);
    StepMaster();
    const int32 tSlot = CPU[0].timestamp;
    Expect("after one more dispatch: the slot executed", CPU[0].R[1], 1);
    StepMaster();
    Expect("after a third: the first instruction at the return address executed", CPU[0].R[1], 17);
    ExpectRange("the RTE dispatch has a cost", tRte - t0, 1, 64);
    ExpectRange("the slot has its own cost, after the point an RTE hook could fire", tSlot - tRte, 1, 64);
    std::printf("       (RTE %d cycles, slot %d cycles: an RTE-site marker precedes the true handler end by the slot)\n",
                (int)(tRte - t0), (int)(tSlot - tRte));
}

// The SCU DMA event is always scheduled: SCU_UpdateDMA returns timestamp + DMA_UpdateTimingGran (127) even with
// nothing active, so the transfer clock is never more than one granule behind. Stand in for that idle ticking.
void DmaIdleTo(int32 ts)
{
    SH7095_mem_timestamp = ts - 100;
    SCU_UpdateDMA(ts - 100);
    SH7095_mem_timestamp = ts;
    SCU_UpdateDMA(ts);
}
void Sreg(uint32 off, uint32 v) { uint32 db = v; SCU_RegRW_DB<uint32, true>(0x25FE0000 + off, &db); }
// Level 1: work RAM high -> SCSP (C-bus to B-bus), `bytes` long, start factor `sf` (7 = the enable write itself).
void Dma1Program(uint32 bytes, unsigned sf)
{
    for (auto& d : DMALevel) { d.Active = false; d.GoGoGadget = false; d.Enable = false; }
    SCU_DMA_ReadOverhead = 0;
    Sreg(0x20, WRAMH_A + 0x4000);
    Sreg(0x24, SCSP_A);
    Sreg(0x28, bytes);
    Sreg(0x2C, (1u << 8) | 1u);
    Sreg(0x34, sf);
}
// Run the handler as the scheduler does: it is called at exactly the time it last asked for (EventHandler passes
// event_time). Returns the timestamp of the call in which level 1 went inactive.
int32 DmaRun(int32 nt, int* calls)
{
    int32 t = nt;
    for (*calls = 0; DMALevel[1].Active && *calls < 100000; ++*calls)
    {
        t = nt;
        SH7095_mem_timestamp = t;
        nt = SCU_UpdateDMA(t);
    }
    return t;
}

void ScuDma()
{
    std::printf("SCU DMA started by its enable write: the transfer clock at the start hook is the bus time\n");
    SeMednafenSetHwEvents(SE_HWEV_EN_SCU_DMA);
    IMask = 0xFFFF;                                  // every SCU interrupt masked: no CPU involvement
    Dma1Program(0x400, 7);
    DmaIdleTo(19950);
    gSeen.clear();
    SH7095_mem_timestamp = 20000;
    Sreg(0x30, 0x101);                               // enable + start
    Expect("level 1 active", DMALevel[1].Active != 0 ? 1 : 0, 1);
    {
        const Seen* s = Find(SE_HWEV_K_SCU_DMA_START);
        Expect("start reported", s != nullptr, 1);
        if (s)
        {
            Expect("start: SCU_DMA_TimeCounter at the hook", s->dmaTime, 20000);
            Expect("start: equal to SH7095_mem_timestamp", s->dmaTime, s->memTs);
        }
    }
    {
        int calls = 0;
        const int32 hookTs = DmaRun(events[SS_EVENT_SCU_DMA].event_time, &calls);
        const Seen* e = Find(SE_HWEV_K_SCU_DMA_END);
        Expect("end reported", e != nullptr, 1);
        if (e)
        {
            Expect("end: for level 1", e->a[0], 1);
            // UpdateDMAInner records FinishTime on the transfer clock and the handler asks to be called then;
            // SCU_DoDMAEnd runs in that call.
            Expect("end: the hook fires in the update called at the modelled FinishTime", hookTs, e->finish[1]);
            Expect("end: SH7095_mem_timestamp at the hook is that time too", e->memTs, e->finish[1]);
            ExpectRange("transfer length on the transfer clock, 0x400 bytes", e->finish[1] - 20000, 0x400 / 4, 0x400 * 64);
            std::printf("       (start 20000, modelled finish = end hook = %d, %d handler calls)\n", (int)e->finish[1], calls);
        }
    }

    std::printf("SCU DMA started by an interrupt factor: the transfer clock at the hook is the LAST update\n");
    Dma1Program(0x40, 0);                            // start factor 0: V-blank IN
    Sreg(0x30, 0x100);                               // enabled, waiting for its factor
    DmaIdleTo(79950);
    gSeen.clear();
    // A device raises V-blank IN from its event handler at 80000. SCU_SetInt carries no timestamp, and nothing
    // updates the DMA before the transfer is started.
    SH7095_mem_timestamp = 80000;
    SCU_SetInt(SCU_INT_VBIN, true);
    SCU_SetInt(SCU_INT_VBIN, false);
    {
        const Seen* s = Find(SE_HWEV_K_SCU_DMA_START);
        Expect("start reported", s != nullptr, 1);
        if (s)
        {
            Expect("start: SCU_DMA_TimeCounter at the hook is the last update's time", s->dmaTime, 79950);
            Expect("start: SH7095_mem_timestamp at the hook", s->memTs, 80000);
            ExpectRange("start: the two bound the start, at most one DMA granule (127) apart", s->memTs - s->dmaTime, 0, 127);
        }
        int calls = 0;
        const int32 firstUpdate = events[SS_EVENT_SCU_DMA].event_time;
        const int32 hookTs = DmaRun(firstUpdate, &calls);
        const Seen* e = Find(SE_HWEV_K_SCU_DMA_END);
        Expect("end reported", e != nullptr, 1);
        if (e)
        {
            Expect("end at the modelled FinishTime", hookTs, e->finish[1]);
            Expect("no unit moved before the raise: the finish is after it", e->finish[1] > 80000 ? 1 : 0, 1);
        }
    }

    std::printf("SCU DMA forced stop (register 0x60): the level goes inactive with NO end event\n");
    Dma1Program(0xFFF, 7);
    DmaIdleTo(89950);
    gSeen.clear();
    SH7095_mem_timestamp = 90000;
    Sreg(0x30, 0x101);
    Expect("active before the stop", DMALevel[1].Active != 0 ? 1 : 0, 1);
    Sreg(0x60, 1);
    Expect("inactive after the stop", DMALevel[1].Active != 0 ? 1 : 0, 0);
    Expect("a start was reported", Find(SE_HWEV_K_SCU_DMA_START) != nullptr ? 1 : 0, 1);
    Expect("no end event for a forced stop", Find(SE_HWEV_K_SCU_DMA_END) == nullptr ? 1 : 0, 1);

    std::printf("SCU DMA forced early completion: an SH-2 access to the A- or B-bus finishes the transfer on the spot\n");
    Dma1Program(0xFFF, 7);
    DmaIdleTo(99950);
    gSeen.clear();
    SH7095_mem_timestamp = 100000;
    Sreg(0x30, 0x101);
    Expect("active before the access", DMALevel[1].Active != 0 ? 1 : 0, 1);
    {
        // The CPU writes a B-bus device while the DMA is active: SCU_FromSH2_BusRW_DB calls CheckForceDMAFinish first.
        SH7095_mem_timestamp = 100010;
        uint32 db = 0;
        SCU_FromSH2_BusRW_DB<uint16, true>(SCSP_A, &db, nullptr);
        Expect("inactive after the access", DMALevel[1].Active != 0 ? 1 : 0, 0);
        const Seen* e = Find(SE_HWEV_K_SCU_DMA_END);
        Expect("the end hook fired inside the bus access", e != nullptr ? 1 : 0, 1);
        if (e)
        {
            Expect("end: the bus time at the hook is the access", e->memTs, 100010);
            // ForceDMAFinish runs the whole transfer with no time limit, so FinishTime is where the transfer WOULD
            // have ended. The machine ended it now. The existing end site cannot tell the two cases apart.
            Expect("end: FinishTime at the hook is later than the access (the natural end, not this one)",
                   e->finish[1] > 100010 ? 1 : 0, 1);
            std::printf("       (forced at %d, FinishTime %d: %d cycles of modelled transfer skipped)\n",
                        (int)e->memTs, (int)e->finish[1], (int)(e->finish[1] - e->memTs));
        }
        Expect("one start and one end", (Find(SE_HWEV_K_SCU_DMA_START) && !Find(SE_HWEV_K_SCU_DMA_START, 1) &&
                                         Find(SE_HWEV_K_SCU_DMA_END) && !Find(SE_HWEV_K_SCU_DMA_END, 1)) ? 1 : 0, 1);
    }

    std::printf("forced completion of a NON-final indirect descriptor: no end event, the next descriptor starts in the access\n");
    for (auto& d : DMALevel) { d.Active = false; d.GoGoGadget = false; d.Enable = false; }
    SCU_DMA_ReadOverhead = 0;
    {
        const uint32 tab = WRAMH_A + 0x6000;
        W32(tab + 0, 0x800);  W32(tab + 4, SCSP_A);          W32(tab + 8, WRAMH_A + 0x4000);                 // count, dest, src
        W32(tab + 12, 0x800); W32(tab + 16, SCSP_A + 0x1000); W32(tab + 20, (WRAMH_A + 0x5000) | 0x80000000); // final
        Sreg(0x24, tab);
        Sreg(0x2C, (1u << 8) | 1u);
        Sreg(0x34, (1u << 24) | 7);                      // indirect, start on the enable write
        DmaIdleTo(199950);
        gSeen.clear();
        SH7095_mem_timestamp = 200000;
        Sreg(0x30, 0x101);
        Expect("indirect: the first descriptor started", Find(SE_HWEV_K_SCU_DMA_START) != nullptr ? 1 : 0, 1);
        if (const Seen* a = Find(SE_HWEV_K_SCU_DMA_START))
            Expect("indirect: first descriptor's source", a->a[1], WRAMH_A + 0x4000);
        SH7095_mem_timestamp = 200010;
        uint32 db = 0;
        SCU_FromSH2_BusRW_DB<uint16, true>(SCSP_A, &db, nullptr);
        Expect("after the access: the level is STILL active (on the second descriptor)", DMALevel[1].Active > 0 ? 1 : 0, 1);
        Expect("after the access: NO end event, the first descriptor's end has no hook", Find(SE_HWEV_K_SCU_DMA_END) == nullptr ? 1 : 0, 1);
        const Seen* b = Find(SE_HWEV_K_SCU_DMA_START, 1);
        Expect("after the access: a second start event, for the next descriptor", b != nullptr ? 1 : 0, 1);
        if (b)
        {
            Expect("second start: source is the second table entry", b->a[1], WRAMH_A + 0x5000);
            Expect("second start: the bus time at the hook is the access", b->memTs, 200010);
        }
        Expect("after the access: SCU_DMA_TimeCounter is SCU_DMA_RunUntil", SCU_DMA_TimeCounter, SCU_DMA_RunUntil);
        // A second access forces the final descriptor, and only now does the existing end hook fire.
        SH7095_mem_timestamp = 200020;
        SCU_FromSH2_BusRW_DB<uint16, true>(SCSP_A, &db, nullptr);
        Expect("second access: the level is inactive", DMALevel[1].Active != 0 ? 1 : 0, 0);
        const Seen* e = Find(SE_HWEV_K_SCU_DMA_END);
        Expect("second access: the one end event of the chain", (e != nullptr && Find(SE_HWEV_K_SCU_DMA_END, 1) == nullptr) ? 1 : 0, 1);
        if (e) Expect("second access: end at the bus time of that access", e->memTs, 200020);
    }
    SeMednafenSetHwEvents(0);
}

// ---- SH-2 on-chip DMAC ----
void OnChipDmac()
{
    std::printf("on-chip DMAC start: the DMA clock at the recalc hook can be up to 128 cycles BEHIND the enabling write\n");
    Fresh(0, 30000);
    SeMednafenSetHwEvents(SE_HWEV_EN_SH2_DMAC);
    const uint32 chcr = 1 | 0x200 | (2u << 10) | (1u << 12) | (1u << 14);   // enable, auto-request, longwords, both ++
    CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
    CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
    CPU[0].MWFP32[7](0xFFFFFF88, 4);
    CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
    CPU[0].DMA_Timestamp = 29000;                    // idle for a while: the DMA clock is stale
    gDmac.clear();
    SH7095_mem_timestamp = 30000;
    CPU[0].MWFP32[7](0xFFFFFFB0, 1);                 // DMAOR.DME: channel 0 can run
    {
        const DmacSeen* st = nullptr;
        for (auto& d : gDmac) if (d.runMask & 1) { st = &d; break; }
        Expect("a recalc saw channel 0 able to run", st != nullptr ? 1 : 0, 1);
        if (st)
        {
            Expect("start: the bus time at the hook is the write", st->memTs, 30000);
            // The write runs DMA_Update(bus time) first, which only pulls an idle DMA clock up to bus time - 128.
            Expect("start: DMA_Timestamp at the hook is the write minus 128", st->dmaTs, 30000 - 128);
        }
        // The event handler passes event_time. Transfers run while the DMA clock is behind it, so the first ones
        // are stamped BEFORE the write that enabled them.
        const int32 startDma = CPU[0].DMA_Timestamp;
        const size_t n0 = gDmac.size();
        int32 et = 30032, calls = 0;
        while ((CPU[0].DMACH[0].CHCR & 3) == 1 && calls < 1000) { et = CPU[0].DMA_Update(et); calls++; }
        const DmacSeen* en = nullptr;
        for (size_t i = n0; i < gDmac.size(); i++) if (!(gDmac[i].runMask & 1)) { en = &gDmac[i]; break; }
        Expect("a recalc saw channel 0 finished", en != nullptr ? 1 : 0, 1);
        if (en)
        {
            const int32 cost = en->dmaTs - startDma;
            Expect("end: the DMA clock advanced by the bus cost of 4 longword transfers, 20 each", cost, 80);
            // No bound against bus time is claimed for the end: the update that ran it was called for 30032.
            Expect("end: the DMA clock at the hook is behind the time the update was called for", en->dmaTs < 30032 ? 1 : 0, 1);
            std::printf("       (enabled at 30000, DMA clock %d at the hook, 4 longwords cost %d cycles, modelled end %d, "
                        "%d update(s))\n", (int)startDma, (int)cost, (int)en->dmaTs, (int)calls);
            Expect("a short transfer's modelled end is BEFORE the write that enabled it: not a bus-time interval",
                   en->dmaTs < 30000 ? 1 : 0, 1);
        }
    }

    std::printf("on-chip DMAC start with a fresh DMA clock: the hook's clock is not moved\n");
    Fresh(0, 40000);
    CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
    CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
    CPU[0].MWFP32[7](0xFFFFFF88, 8);
    CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
    CPU[0].DMA_Timestamp = 39990;
    gDmac.clear();
    SH7095_mem_timestamp = 40000;
    CPU[0].MWFP32[7](0xFFFFFFB0, 1);
    {
        const DmacSeen* st = nullptr;
        for (auto& d : gDmac) if (d.runMask & 1) { st = &d; break; }
        Expect("a recalc saw channel 0 able to run", st != nullptr ? 1 : 0, 1);
        if (st) Expect("start: DMA_Timestamp at the hook is its own last value, 10 behind the write", st->dmaTs, 39990);
    }

    std::printf("on-chip DMAC: the run condition falls without the transfer completing (control write, then NMI)\n");
    Fresh(0, 50000);
    CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
    CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
    CPU[0].MWFP32[7](0xFFFFFF88, 0x1000);
    CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
    CPU[0].DMA_Timestamp = 49990;
    SH7095_mem_timestamp = 50000;
    CPU[0].MWFP32[7](0xFFFFFFB0, 1);
    CPU[0].DMA_Update(50032);
    {
        auto last = [&]() -> const DmacSeen* { return gDmac.empty() ? nullptr : &gDmac.back(); };
        const uint32 tcrA = CPU[0].DMACH[0].TCR;
        Expect("partly run: some of 0x1000 longwords moved, not all", (tcrA > 0 && tcrA < 0x1000) ? 1 : 0, 1);
        gDmac.clear();
        SH7095_mem_timestamp = 50100;
        CPU[0].MWFP32[7](0xFFFFFFB0, 0);             // DMAOR.DME cleared
        const DmacSeen* off = last();
        Expect("DME cleared: a recalc saw channel 0 no longer able to run", (off && !(off->runMask & 1)) ? 1 : 0, 1);
        Expect("DME cleared: TE is clear, this is NOT a completion", (int)(CPU[0].DMACH[0].CHCR & 2), 0);
        // The write is charged a few cycles while a DMA is in progress, so the hook sees the write's own bus time.
        if (off) ExpectRange("DME cleared: the bus time at the hook is that of the write", off->memTs, 50100, 50110);
        const uint32 tcrB = CPU[0].DMACH[0].TCR;
        Expect("DME cleared: the count is where the transfer stopped", (tcrB > 0 && tcrB <= tcrA) ? 1 : 0, 1);
        CPU[0].DMA_Update(50150);
        Expect("while disabled nothing moves", CPU[0].DMACH[0].TCR, tcrB);
        gDmac.clear();
        SH7095_mem_timestamp = 50200;
        CPU[0].MWFP32[7](0xFFFFFFB0, 1);             // re-enabled
        const DmacSeen* on = last();
        Expect("re-enabled: a recalc saw channel 0 able to run again", (on && (on->runMask & 1)) ? 1 : 0, 1);
        if (on) ExpectRange("re-enabled: the bus time at the hook is that of the write", on->memTs, 50200, 50210);
        Expect("re-enabled: it resumes from the remaining count, not the programmed one", CPU[0].DMACH[0].TCR, tcrB);

        CPU[0].DMA_Update(50232);
        const uint32 tcrC = CPU[0].DMACH[0].TCR;
        const int32 dmaBefore = CPU[0].DMA_Timestamp;
        gDmac.clear();
        CPU[0].SetNMI(true); CPU[0].SetNMI(false); CPU[0].SetNMI(true);   // one of these is the active edge
        const DmacSeen* nmi = nullptr;
        for (auto& d : gDmac) if (!(d.runMask & 1)) { nmi = &d; break; }
        Expect("NMI: a recalc saw channel 0 no longer able to run", nmi != nullptr ? 1 : 0, 1);
        Expect("NMI: DMAOR.NMIF is set", (int)(CPU[0].DMAOR & 2), 2);
        Expect("NMI: TE is clear, this is NOT a completion", (int)(CPU[0].DMACH[0].CHCR & 2), 0);
        Expect("NMI: the count is untouched by the edge", CPU[0].DMACH[0].TCR, tcrC);
        // SetNMI does not run DMA_Update first, so the DMA clock at this hook is the last update's, not the edge's.
        if (nmi) Expect("NMI: DMA_Timestamp at the hook was not advanced to the edge", nmi->dmaTs, dmaBefore);
        Expect("NMI: mid-transfer, some count remains", (tcrC > 0 && tcrC < tcrB) ? 1 : 0, 1);
    }

    std::printf("on-chip DMAC: a reset of this CPU alone drops the run condition (not a completion, not a guest write)\n");
    Fresh(0, 60000);
    CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
    CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
    CPU[0].MWFP32[7](0xFFFFFF88, 0x1000);
    CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
    CPU[0].DMA_Timestamp = 59990;
    SH7095_mem_timestamp = 60000;
    CPU[0].MWFP32[7](0xFFFFFFB0, 1);
    CPU[0].DMA_Update(60032);
    {
        const uint32 tcrA = CPU[0].DMACH[0].TCR;
        Expect("partly run before the reset", (tcrA > 0 && tcrA < 0x1000) ? 1 : 0, 1);
        gDmac.clear();
        CPU[0].timestamp = 60050;
        CPU[0].Reset(true, false);
        Expect("reset: exactly one recalc", gDmac.size(), 1);
        if (!gDmac.empty())
        {
            Expect("reset: it saw no channel able to run", gDmac[0].runMask, 0);
            Expect("reset: the CPU's own clock at the hook is the reset", gDmac[0].cpuTs, 60050);
        }
        // Nothing at this edge says why the transfer was cut short: TE is clear and there was no control write.
        // Only the reset fence (SeMednafenCpuReset, called at the top of Reset) can name it.
        Expect("reset: TE is clear", (int)(CPU[0].DMACH[0].CHCR & 2), 0);
        Expect("reset: DMAOR is cleared", (int)CPU[0].DMAOR, 0);
        Expect("reset: only the control bits are cleared, the count is left where it stopped", CPU[0].DMACH[0].TCR, tcrA);
        // Reprogrammed afterwards, the channel gives an ordinary rising edge.
        CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
        CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
        CPU[0].MWFP32[7](0xFFFFFF88, 4);
        CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
        gDmac.clear();
        SH7095_mem_timestamp = 60200;
        CPU[0].MWFP32[7](0xFFFFFFB0, 1);
        Expect("after the reset: a recalc saw channel 0 able to run", (!gDmac.empty() && (gDmac.back().runMask & 1)) ? 1 : 0, 1);
    }

    std::printf("on-chip DMAC, two channels: one write completes channel 0 on the DMA clock, then disables channel 1 on the bus clock\n");
    Fresh(0, 70000);
    CPU[0].MWFP32[7](0xFFFFFF80, WRAMH_A + 0x8000);
    CPU[0].MWFP32[7](0xFFFFFF84, WRAML_A);
    CPU[0].MWFP32[7](0xFFFFFF88, 1);                 // channel 0: one longword left
    CPU[0].MWFP32[7](0xFFFFFF8C, chcr);
    CPU[0].MWFP32[7](0xFFFFFF90, WRAMH_A + 0x9000);
    CPU[0].MWFP32[7](0xFFFFFF94, WRAML_A + 0x1000);
    CPU[0].MWFP32[7](0xFFFFFF98, 0x100);             // channel 1: plenty left
    CPU[0].MWFP32[7](0xFFFFFF9C, chcr);
    SH7095_mem_timestamp = 70000;
    CPU[0].MWFP32[7](0xFFFFFFB0, 1);                 // both can run, channel 0 has priority
    {
        Expect("both channels able to run", (!gDmac.empty() && gDmac.back().runMask == 3) ? 1 : 0, 1);
        CPU[0].DMA_Timestamp = 70099;                // the DMA clock is one cycle behind the write that follows
        gDmac.clear();
        SH7095_mem_timestamp = 70100;
        CPU[0].MWFP32[7](0xFFFFFFB0, 0);             // DMAOR.DME cleared: DMA_Update(bus time) runs first
        const DmacSeen* done0 = nullptr; const DmacSeen* off1 = nullptr;
        for (auto& d : gDmac)
        {
            if (!done0 && d.runMask == 2) done0 = &d;
            else if (done0 && !off1 && d.runMask == 0) off1 = &d;
        }
        Expect("inside the write: first a recalc with channel 0 finished and channel 1 still able to run", done0 != nullptr ? 1 : 0, 1);
        Expect("inside the write: then a recalc with channel 1 disabled", off1 != nullptr ? 1 : 0, 1);
        Expect("channel 0 completed (TE set)", (int)(CPU[0].DMACH[0].CHCR & 2), 2);
        Expect("channel 1 did not (TE clear, count untouched)", (int)(CPU[0].DMACH[1].CHCR & 2) * 0x1000 + (int)CPU[0].DMACH[1].TCR, 0x100);
        if (done0 && off1)
        {
            std::printf("       (channel 0 ends at DMA clock %d, then channel 1 ends at bus time %d)\n", (int)done0->dmaTs, (int)off1->memTs);
            // Both are valid ends on the clocks the rules select, in hook order, and the second is EARLIER.
            Expect("the later close has the earlier end time: ends are not ordered within the CPU's DMAC", off1->memTs < done0->dmaTs ? 1 : 0, 1);
        }
    }
    SeMednafenSetHwEvents(0);
}

#if defined(SE_TL_REAL_DSP)
// ---- SCU DSP, with the emulator's real instruction tables ----
enum { DSP_GRAN = 64 };   // DSP_UpdateTimingGran: the cap SCU_UpdateDSP applies to the budget
void Dreg(int32 ts, uint32 off, uint32 v) { SH7095_mem_timestamp = ts; uint32 db = v; SCU_RegRW_DB<uint32, true>(0x25FE0000 + off, &db); }
// Load `nops` NOPs followed by `last` at program address 0, then leave the PC at 0, stopped.
void DspLoad(int32 ts, unsigned nops, uint32 last)
{
    Dreg(ts, 0x80, 1u << 15);                        // PC load, 0
    for (unsigned i = 0; i < nops; i++) Dreg(ts, 0x84, 0x00000000);
    Dreg(ts, 0x84, last);
    Dreg(ts, 0x80, 1u << 15);
}
bool DspEventOn() { return events[SS_EVENT_SCU_DSP].event_time != SS_EVENT_DISABLED_TS; }

void ScuDsp()
{
    const uint32 END = 0xF0000000;
    std::printf("SCU DSP start by the control register: the DSP clock is the bus time, and its event is scheduled\n");
    IMask = 0xFFFF;
    DSP_Reset(true);
    DSP.LastTS = 0;
    DspLoad(100, 10, END);                           // 10 NOPs, then END
    std::memset(SeSsPerfC, 0, sizeof(unsigned long long) * SE_PERF_COUNT);
    Expect("stopped before the start", DSP.IsRunning() ? 1 : 0, 0);
    Expect("the event is off while stopped", DspEventOn() ? 1 : 0, 0);
    const int32 t0 = 40000;
    Dreg(t0, 0x80, (1u << 16) | (1u << 15));         // execute, PC = 0
    Expect("running after the write", DSP.IsRunning() ? 1 : 0, 1);
    Expect("DSP.LastTS is the bus time of the write", DSP.LastTS, t0);
    // An idle DSP still accrues budget, capped: a start after any idle stretch begins with a full quantum.
    Expect("budget at the start: one full quantum", DSP.CycleCounter, DSP_GRAN);
    Expect("the event is scheduled half a quantum later", events[SS_EVENT_SCU_DSP].event_time, t0 + DSP_GRAN / 2);

    std::printf("SCU DSP END: observed in the update that ran it; related exactly to the work model\n");
    const int32 seed = DSP.CycleCounter;
    const int32 tEnd = events[SS_EVENT_SCU_DSP].event_time;
    SH7095_mem_timestamp = tEnd;
    const long long capLoss = (long long)DSP.CycleCounter + (tEnd - DSP.LastTS) - DSP_GRAN;
    const int32 nt = SCU_UpdateDSP(tEnd);
    Expect("stopped in the first scheduled update", DSP.IsRunning() ? 1 : 0, 0);
    Expect("the handler asks for no further event", nt == SS_EVENT_DISABLED_TS ? 1 : 0, 1);
    Expect("DSP.LastTS at the stop is the update's timestamp", DSP.LastTS, tEnd);
    const long long W = (long long)SeSsPerfC[SE_PERF_DSP_CYCLES];
    // One dispatch more than the 11 instructions loaded: the loop counts dispatches, and the one that follows END
    // is still dispatched (DSP.NextInstr is fetched one instruction ahead).
    Expect("instruction work: 12 dispatches at 2 cycles", W, 24);
    // t0 + W == T_end + (seed - c_end) - cap loss, as for VDP1 with a 64-cycle quantum.
    Expect("work-model end t0 + W equals T_end + (seed - c_end) - cap loss", tEnd + (seed - DSP.CycleCounter) - capLoss, t0 + W);
    std::printf("       (start %d, emulated stop %d, work-model end %lld: here the emulated stop is LATER)\n", (int)t0, (int)tEnd, t0 + W);

    std::printf("SCU DSP pause and resume: both take effect at the bus time of the write\n");
    DSP_Reset(true);
    DSP.LastTS = 0;
    DspLoad(50000, 255, 0x00000000);                 // all NOPs: the 8-bit PC wraps, it never ends
    Dreg(60000, 0x80, (1u << 16) | (1u << 15));
    int32 t = events[SS_EVENT_SCU_DSP].event_time;
    for (unsigned i = 0; i < 5; i++) { SH7095_mem_timestamp = t; t = SCU_UpdateDSP(t); }
    Expect("still running", DSP.IsRunning() ? 1 : 0, 1);
    Dreg(60333, 0x80, 1u << 25);                     // pause
    Expect("paused: not running", DSP.IsRunning() ? 1 : 0, 0);
    Expect("paused: DSP.LastTS is the bus time", DSP.LastTS, 60333);
    Expect("paused: the event is off", DspEventOn() ? 1 : 0, 0);
    Dreg(61000, 0x80, 1u << 26);                     // resume
    Expect("resumed: running", DSP.IsRunning() ? 1 : 0, 1);
    Expect("resumed: DSP.LastTS is the bus time", DSP.LastTS, 61000);
    Expect("resumed: the event is scheduled", DspEventOn() ? 1 : 0, 1);

    std::printf("a RUNNING DSP at the frame rebase: brought to end_ts first, then exactly 0, nothing clamped away\n");
    const int32 endTs = 478000;
    t = events[SS_EVENT_SCU_DSP].event_time;
    while (t < endTs) { SH7095_mem_timestamp = t; t = SCU_UpdateDSP(t); }
    Expect("the event is still scheduled at the end of the frame", DspEventOn() ? 1 : 0, 1);
    // ForceEventUpdates(end_ts) calls the handler of every scheduled event.
    SH7095_mem_timestamp = endTs;
    SCU_UpdateDSP(endTs);
    Expect("DSP.LastTS after the forced update", DSP.LastTS, endTs);
    const int32 cc = DSP.CycleCounter;
    SCU_AdjustTS(-endTs);
    Expect("DSP.LastTS after the rebase", DSP.LastTS, 0);
    Expect("the budget is untouched", DSP.CycleCounter, cc);
    Expect("still running", DSP.IsRunning() ? 1 : 0, 1);
    Dreg(10, 0x80, 0);                               // execute stop
    Expect("stopped by the control register", DSP.IsRunning() ? 1 : 0, 0);
    Expect("stop: DSP.LastTS is the bus time, in the new frame", DSP.LastTS, 10);

    std::printf("SCU DSP single step (control bit 17): one instruction at the bus time, and the DSP is never running\n");
    DSP_Reset(true);
    DSP.LastTS = 0;
    DspLoad(70000, 2, END);                          // NOP, NOP, END
    std::memset(SeSsPerfC, 0, sizeof(unsigned long long) * SE_PERF_COUNT);
    {
        const unsigned pc0 = DSP.PC;
        Dreg(71000, 0x80, 1u << 17);
        Expect("after a step: not running", DSP.IsRunning() ? 1 : 0, 0);
        Expect("after a step: the event stays off", DspEventOn() ? 1 : 0, 0);
        Expect("after a step: DSP.LastTS is the bus time", DSP.LastTS, 71000);
        Expect("after a step: one instruction was fetched", (unsigned)(uint8)(DSP.PC - pc0), 1);
        Expect("a step is not counted as scheduled instruction work", (long long)SeSsPerfC[SE_PERF_DSP_CYCLES], 0);
        Dreg(71010, 0x80, 1u << 17);
        const int32 ccBefore = DSP.CycleCounter;
        Dreg(71020, 0x80, 1u << 17);                 // dispatches END
        Dreg(71030, 0x80, 1u << 17);
        Expect("stepping through END: still not running, nothing to stop", DSP.IsRunning() ? 1 : 0, 0);
        Expect("stepping through END: the budget END subtracts to leave the loop is put back", DSP.CycleCounter, ccBefore);
        // With the execute bit in the same write the DSP starts, so the step branch (State == 0) does not run.
        const unsigned pc1 = DSP.PC;
        Dreg(71100, 0x80, (1u << 16) | (1u << 17));
        Expect("execute and step together: the DSP is running, the step did nothing", DSP.IsRunning() ? 1 : 0, 1);
        Expect("execute and step together: no instruction fetched by the write", (unsigned)(uint8)(DSP.PC - pc1), 0);
        Dreg(71110, 0x80, 0);
    }

    std::printf("SCU DSP END with a program-RAM DMA pending: the program is replaced and the DSP keeps running\n");
    DSP_Reset(true);
    DSP.LastTS = 0;
    DspLoad(80000, 255, 0x00000000);                 // NOPs everywhere
    Dreg(80000, 0x80, 1u << 15);
    Dreg(80000, 0x84, 0x00000000);
    Dreg(80000, 0x84, END);                          // NOP, END at 0 and 1
    Dreg(80000, 0x80, 1u << 15);
    DSP.TOP = 0x40;                                  // where execution resumes: NOPs
    DSP.PRAMDMABuf[0] = 0x00000000;
    DSP.PRAMDMABufCount = 1;                         // as a DMA to program RAM leaves it
    {
        // PC load clears the pending count ("Kludgy~"), so start without it.
        Dreg(81000, 0x80, 1u << 16);
        Expect("running", DSP.IsRunning() ? 1 : 0, 1);
        Expect("the pending DMA survived the start", DSP.PRAMDMABufCount, 1);
        const int32 te = events[SS_EVENT_SCU_DSP].event_time;
        SH7095_mem_timestamp = te;
        SCU_UpdateDSP(te);
        Expect("END was reached: the pending DMA was consumed", DSP.PRAMDMABufCount, 0);
        Expect("but the DSP is STILL running: this END is not a stop edge", DSP.IsRunning() ? 1 : 0, 1);
        Dreg(te + 10, 0x80, 0);
        Expect("stopped by the control register", DSP.IsRunning() ? 1 : 0, 0);
    }
}
#endif

void Rebase()
{
    std::printf("frame rebase: what AdjustTS(-end_ts) does to each producer clock\n");
    const int32 endTs = 478000;

    // SH-2: a signed carry survives. The master is at or before end_ts, the slave may be past it.
    CPU[0].timestamp = endTs - 2;
    CPU[1].timestamp = endTs + 5;
    CPU[0].AdjustTS(-endTs);
    CPU[1].AdjustTS(-endTs);
    Expect("master carry", CPU[0].timestamp, -2);
    Expect("slave carry", CPU[1].timestamp, 5);
    CPU[1].timestamp = SS_EVENT_DISABLED_TS;
    CPU[1].AdjustTS(-endTs);
    Expect("a powered-off slave keeps the disabled marker", CPU[1].timestamp == SS_EVENT_DISABLED_TS ? 1 : 0, 1);

    // SH-2 on-chip DMA clocks: clamped at -1,000,000, i.e. only when more than two frames stale.
    CPU[0].timestamp = endTs;
    CPU[0].DMA_Timestamp = endTs - 300;
    CPU[0].AdjustTS(-endTs);
    Expect("a live DMA_Timestamp shifts linearly", CPU[0].DMA_Timestamp, -300);
    CPU[0].DMA_Timestamp = -900000;
    CPU[0].AdjustTS(-endTs);
    Expect("a stale DMA_Timestamp is clamped", CPU[0].DMA_Timestamp, -1000000);

    // SCU DMA: linear, never clamped.
    SCU_DMA_TimeCounter = endTs - 40;
    SCU_DMA_RunUntil = endTs + 90;
    DMALevel[0].Active = -1;
    DMALevel[0].FinishTime = endTs + 17;
    DMALevel[2].Active = 0;
    DMALevel[2].FinishTime = 12345;
    SCU_AdjustTS(-endTs);
    Expect("SCU_DMA_TimeCounter", SCU_DMA_TimeCounter, -40);
    Expect("SCU_DMA_RunUntil", SCU_DMA_RunUntil, 90);
    Expect("FinishTime of a level waiting to end", DMALevel[0].FinishTime, 17);
    Expect("FinishTime of an inactive level is left alone (it is not meaningful)", DMALevel[2].FinishTime, 12345);
    DMALevel[0].Active = 0;

    // SCU DSP: LastTS is clamped at 0. The frame's ForceEventUpdates(end_ts) runs SCU_UpdateDSP(end_ts) whenever
    // the DSP event is scheduled (i.e. the DSP is running), so a RUNNING DSP reaches the rebase with
    // LastTS == end_ts and the clamp changes nothing; only an idle DSP's stale LastTS is clamped.
    DSP.State = 0;                                   // not running: SCU_UpdateDSP only moves the clock
    SCU_UpdateDSP(endTs);
    Expect("DSP.LastTS after the forced update", DSP.LastTS, endTs);
    SCU_AdjustTS(-endTs);
    Expect("DSP.LastTS after the rebase: exactly 0, nothing lost", DSP.LastTS, 0);
    DSP.LastTS = endTs - 5000;                       // an idle DSP that was not updated this frame
    SCU_AdjustTS(-endTs);
    Expect("an idle DSP's stale LastTS is clamped to 0 (5000 cycles of idle time vanish)", DSP.LastTS, 0);
}
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    InitEvents();
    for (unsigned i = 0; i < SS_EVENT__COUNT; i++)
        if (i != SS_EVENT__SYNFIRST && i != SS_EVENT__SYNLAST)
            SS_SetEventNT(&events[i], SS_EVENT_DISABLED_TS);
    next_event_ts = events[SS_EVENT__SYNFIRST].next->event_time;
    CPU[1].timestamp = SS_EVENT_DISABLED_TS;
    MapFast();
    std::memset(BIOSROM, 0x22, sizeof(BIOSROM));
    SeMednafenStateLoaded(0);

#if defined(SE_TL_REAL_DSP)
    ScuDsp();
#else
    ExceptionClocks();
    SleepSteps();
    RteSlot();
    ScuDma();
    OnChipDmac();
    Rebase();
#endif

    std::printf("%s\n", gFail ? "FAILED" : "PASSED");
    return gFail ? 1 : 0;
}
#endif
