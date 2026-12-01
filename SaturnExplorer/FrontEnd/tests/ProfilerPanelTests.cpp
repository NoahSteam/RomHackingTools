// The Profiler panel, driven headlessly (ImGuiHarness.h) with a hand-filled model: that the
// figures it draws are the model's, that its tabs tell the owner what to gather (the Memory tab
// asks for pool samples, the Functions checkbox for attribution -- and only where the emulator
// can do it), and that a function row's double-click reaches the host through a row that also
// holds a hoverable bar (the RowSelectable overlap trap in CLAUDE.md).
#include <cstdio>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "DrawnText.h"
#include "ImGuiHarness.h"
#include "ProfilerPanel.h"
#include "Debug/CallStack.h"
#include "Debug/DefaultFunctionName.h"
#include "WorkFiles.h"
#include "SeLiveProtocol.h"

using namespace sfe;

namespace
{
int gFailures;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

// Every text run of the windows whose name starts with 'prefix': the Profiler window and its child
// windows (the function table scrolls), or the tooltips ("##Tooltip"), or open popups ("##Popup").
const char* const kPanel = "Profiler";
const char* const kTooltips = "##Tooltip";
const char* const kPopups = "##Popup";
std::vector<drawn::Run> AllRuns(const char* prefix = kPanel)
{
    std::vector<drawn::Run> all;
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (ImGuiWindow* w : g.Windows)
    {
        if (!w || !w->Active || std::string(w->Name).find(prefix) != 0) continue;
        for (const drawn::Run& r : drawn::Runs(w->DrawList)) all.push_back(r);
    }
    return all;
}

// The harness font spaces glyphs widely enough that a run is a word (or part of one) with gaps
// inside it, so text is compared with every space removed, across consecutive runs.
bool Drawn(const std::string& text)
{
    std::string all;
    for (const drawn::Run& r : AllRuns()) all += drawn::Squash(r.text);
    return all.find(drawn::Squash(text)) != std::string::npos;
}

// The same, over the tooltip windows only: what a hover says, apart from what the panel always shows.
bool Tip(const std::string& text)
{
    std::string all;
    for (const drawn::Run& r : AllRuns(kTooltips)) all += drawn::Squash(r.text);
    return all.find(drawn::Squash(text)) != std::string::npos;
}

std::string TipDump()
{
    std::string s;
    for (const drawn::Run& r : AllRuns(kTooltips)) s += "[" + r.text + "] ";
    return s;
}

// Centre of the first run of the first place the consecutive runs spell 'text', or (-1,-1). A popup
// menu is a window of its own, apart from the Profiler window: pass kPopups to find its items.
ImVec2 Where(const std::string& text, const char* windows = kPanel)
{
    const std::string want = drawn::Squash(text);
    const std::vector<drawn::Run> runs = AllRuns(windows);
    for (size_t i = 0; i < runs.size(); ++i)
    {
        std::string got;
        for (size_t j = i; j < runs.size() && got.size() < want.size(); ++j)
        {
            got += drawn::Squash(runs[j].text);
            if (got == want)
                return ImVec2((runs[i].x0 + runs[i].x1) * 0.5f, (runs[i].y0 + runs[i].y1) * 0.5f);
        }
    }
    return ImVec2(-1.0f, -1.0f);
}

std::string Dump()
{
    std::string s;
    for (const drawn::Run& r : AllRuns()) s += "[" + r.text + "] ";
    return s;
}

// A tab (like any item that tests the previous frame's hovered id) only takes a press once the
// pointer has rested on it, so every click is a settled hover first.
void ClickAt(ImGuiHarness& h, ImVec2 p)
{
    h.Hover(p);
    h.Click(p);
}

struct Rig
{
    ProfilerModel model{ 16 };
    MemoryPoolTracker pools;
    ProfilerPanel panel;
    ProfilerPanel::Host host;
    int goCpu = -1;
    uint32_t goAddr = 0;
    int clears = 0;

    // The functions every frame attributes; the default is a named master function, a slave
    // function and a raw-PC range on the master.
    static std::vector<PerfFrame::Fn> DefaultFns()
    {
        return { { 0x06004000u, 90000 }, { 0x06010000u | SE_PERF_FN_SLAVE, 30000 },
                 { SE_PERF_FN_RAW_PC | 0x06020040u, 12000 } };
    }

    explicit Rig(const std::vector<PerfFrame::Fn>& fns = DefaultFns())
    {
        host.live = host.hasCounters = host.canFunctions = true;
        host.functionName = [](uint32_t a)
        {
            if (a == 0x06004000u) return std::string("UpdatePlayer");
            return DefaultFunctionName(a);
        };
        host.goToCode = [this](int cpu, uint32_t a) { goCpu = cpu; goAddr = a; };

        for (uint32_t i = 1; i <= 4; ++i)
        {
            PerfFrame f;
            f.seq = i;
            f.frame = 1000 + i;
            f.wireVersion = 26;   // the old elapsed VDP1 figure, under its old label
            f.c[SE_PERF_FRAME_CYCLES] = 400000;
            f.c[SE_PERF_SH2_SLEEP] = 160000;                 // master 60% busy
            f.c[SE_PERF_SSH2_ON_CYCLES] = 400000;
            f.c[SE_PERF_SH2_SLEEP + 1] = 300000;             // slave 25% busy
            f.c[SE_PERF_V26_VDP1_ELAPSED] = 120000;      // 30%
            f.c[SE_PERF_VDP1_COMMANDS] = 250;
            f.c[SE_PERF_VDP1_DRAW_STARTS] = 1;
            f.c[SE_PERF_M68K_TOTAL_CYCLES] = 1000;
            f.c[SE_PERF_M68K_CYCLES] = 80;                   // 8.0%
            f.c[SE_PERF_BUS_ACCESS + SE_PERF_DEV_WRAM_H * 2] = 5000;
            f.c[SE_PERF_BUS_ACCESS + SE_PERF_DEV_VDP1 * 2 + 1] = 640;
            f.c[SE_PERF_DMA_TRANSFERS] = 2;
            f.c[SE_PERF_DMA_LEVEL_BYTES] = 8192;
            f.c[SE_PERF_DMA_ROUTE_BYTES + SE_PERF_BUS_CPU * 3 + SE_PERF_BUS_B] = 8192;
            f.functions = true;
            f.fns = fns;
            model.Push(f);
        }
        std::vector<uint8_t> ram(4096, 0);
        ram[100] = 7;
        pools.Sample(0, "Colour RAM", 0x05F00000u, ram.data(), 4096);
        pools.MarkMissing(1, "Sound RAM", 0x05A00000u, 0x80000);
    }

    void Draw()
    {
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(900.0f, 600.0f));
        if (panel.Draw(model, pools, host)) ++clears;
    }
};

void TestFrameTab()
{
    Rig rig;
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    if (!Drawn("60% busy")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("60% busy"));            // master
    CHECK(Drawn("25% busy"));            // slave
    CHECK(Drawn("30%"));                 // VDP1 drawing
    CHECK(Drawn("8.0%"));                // the 68000, of its own clock
    CHECK(Drawn("250 commands"));
    CHECK(Drawn("4 frames recorded"));
    CHECK(!rig.panel.WantsPools());      // the Memory tab is not showing: nothing to hash
    CHECK(!rig.panel.WantsFunctions());  // attribution is opt-in

    ClickAt(harness, Where("Clear"));
    CHECK(rig.clears == 1);
}

// What the user sees for a v26 server (old figure, old label) against a v27 one whose producer has
// not filled the VDP1 command-work counter yet (a label of its own, and "not available" rather
// than a measured 0%), and then once the producer sets its bit.
void TestVdp1Presentation()
{
    {
        Rig rig;   // its frames are v26
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("VDP1 drawing"));
        CHECK(!Drawn("VDP1 command work"));
        CHECK(!Drawn("not available"));
    }
    {
        Rig rig;
        rig.model.Clear();
        for (uint32_t i = 1; i <= 3; ++i)
        {
            PerfFrame f;
            f.seq = i; f.sampleSeq = i; f.wireVersion = 27; f.valid = 0;
            f.c[SE_PERF_FRAME_CYCLES] = 400000;
            f.c[SE_PERF_SSH2_ON_CYCLES] = 400000;
            rig.model.Push(f);
        }
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("VDP1 command work"));
        CHECK(Drawn("not available"));
        CHECK(!Drawn("VDP1 drawing"));
    }
    {
        Rig rig;
        rig.model.Clear();
        for (uint32_t i = 1; i <= 3; ++i)
        {
            PerfFrame f;
            f.seq = i; f.sampleSeq = i; f.wireVersion = 27; f.valid = SE_PERF_VALID_ALL;   // every producer bit: nothing else is "not available"
            f.c[SE_PERF_FRAME_CYCLES] = 400000;
            f.c[SE_PERF_SSH2_ON_CYCLES] = 400000;
            f.c[SE_PERF_VDP1_WORK_CYCLES] = 100000;   // 25%
            rig.model.Push(f);
        }
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("VDP1 command work"));
        CHECK(Drawn("25%"));
        CHECK(!Drawn("not available"));
    }
}

void TestBusTab()
{
    Rig rig;
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Buses"));
    harness.Settle();
    if (!Drawn("High work RAM")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("High work RAM"));
    CHECK(Drawn("5000"));                // reads per frame, averaged over identical frames
    CHECK(Drawn("640"));
    CHECK(Drawn("8.0 KiB"));
    CHECK(Drawn("CPU bus to B-bus"));
}

void TestMemoryTab()
{
    {   // one harness (one ImGui context) at a time
    Rig rig;
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Memory"));
    harness.Settle();
    CHECK(rig.panel.WantsPools());
    CHECK(Drawn("Colour RAM"));
    CHECK(Drawn("not in this capture"));     // a missing region says so; it is not drawn as empty
    CHECK(Drawn("Uniform") && Drawn("Non-uniform") && Drawn("Changed since sample"));
    CHECK(Drawn("non-uniform, 0% changed since sample"));
    CHECK(!Drawn("Holds data") && !Drawn("rewritten"));
    rig.panel.NotDrawn();
    CHECK(!rig.panel.WantsPools());
    }

    // Right-click a block: Diff Prev Frame asks the owner to diff at that block's address, and is
    // offered disabled, with the owner's reason, when it cannot.
    {
    Rig rig;
    std::string refusal;
    uint32_t asked = 0;
    int asks = 0;
    uint32_t blockAddress = 0, blockSize = 0;
    rig.host.diffBlockPrevFrame = [&](uint32_t a, uint32_t size) { blockAddress = a; blockSize = size; };
    rig.host.diffPrevFrameRefusal = [&] { return refusal; };
    rig.host.diffPrevFrame = [&](uint32_t a) { asked = a; ++asks; };
    rig.host.goToMemory = [](uint32_t) {};
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Memory"));
    harness.Settle();
    // The Colour RAM grid lies between its heading line and the next region's.
    const ImVec2 heading = Where("Colour RAM"), next = Where("Sound RAM");
    const ImVec2 cell(ImGui::GetStyle().WindowPadding.x + 2.0f, (heading.y + next.y) * 0.5f);
    harness.Hover(cell);
    CHECK(Tip("Right-click for more"));
    harness.RightClick(cell);
    harness.Settle();
    CHECK((Where("Diff Prev Frame", kPopups).x >= 0.0f) && (Where("Open in Memory", kPopups).x >= 0.0f));
    ClickAt(harness, Where("Diff Prev Frame", kPopups));
    harness.Settle();
    CHECK(asks == 1 && asked >= 0x05F00000u && asked < 0x05F01000u);
    CHECK(!(Where("Diff Prev Frame", kPopups).x >= 0.0f));         // the menu closed

    harness.RightClick(cell);
    harness.Settle();
    CHECK((Where("Diff Block from Prev Frame", kPopups).x >= 0.0f));
    ClickAt(harness, Where("Diff Block from Prev Frame", kPopups));
    harness.Settle();
    CHECK(asks == 1 && blockAddress == asked && blockSize == 16);

    refusal = "Scrub to a recorded frame first.";
    harness.Hover(cell);
    harness.RightClick(cell);
    harness.Settle();
    CHECK((Where("Diff Prev Frame", kPopups).x >= 0.0f));
    ClickAt(harness, Where("Diff Prev Frame", kPopups));
    harness.Settle();
    CHECK(asks == 1);                           // disabled: nothing asked
    blockSize = 0;
    ClickAt(harness, Where("Diff Block from Prev Frame", kPopups));
    harness.Settle();
    CHECK(blockSize == 0);
    }

    // Offline (a savestate): the pools still draw; the frame tab explains why it is empty.
    Rig off;
    off.host.live = off.host.hasCounters = off.host.canFunctions = false;
    off.model.Clear();
    ImGuiHarness h2([&] { off.Draw(); });
    h2.Settle();
    CHECK(Drawn("Connect to a live emulator"));
    ClickAt(h2, Where("Memory"));
    h2.Settle();
    CHECK(Drawn("Colour RAM"));
}

void TestFunctionsTab()
{
    {
    Rig rig;
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    if (!Drawn("UpdatePlayer")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("UpdatePlayer"));            // the host's name for a recorded entry
    CHECK(Drawn("func_0x06010000"));
    CHECK(Drawn("at 06020040"));             // a raw-PC bucket is not passed off as a function
    CHECK(Drawn("Slave"));

    // Double-click the hottest row: it navigates, with the CPU the time was measured on.
    const ImVec2 row = Where("UpdatePlayer");
    CHECK(row.x >= 0.0f);
    harness.Hover(row);
    harness.Click(row);
    harness.Click(row);
    CHECK(rig.goCpu == 0 && rig.goAddr == 0x06004000u);
    const ImVec2 slaveRow = Where("func_0x06010000");
    harness.Hover(slaveRow);
    harness.Click(slaveRow);
    harness.Click(slaveRow);
    CHECK(rig.goCpu == 1 && rig.goAddr == 0x06010000u);

    // The checkbox turns attribution on...
    const ImVec2 box = Where("Attribute SH-2 time to functions");
    CHECK(box.x >= 0.0f);
    ClickAt(harness, box);
    CHECK(rig.panel.WantsFunctions());
    }

    // ...but not on an emulator that cannot do it: the control is disabled, so the emulator is
    // never asked for (and never slowed by) something it would ignore.
    Rig plain;
    plain.host.canFunctions = false;
    ImGuiHarness h2([&] { plain.Draw(); });
    h2.Settle();
    ClickAt(h2, Where("Functions"));
    h2.Settle();
    ClickAt(h2, Where("Attribute SH-2 time to functions"));
    CHECK(!plain.panel.WantsFunctions());
    CHECK(Drawn("--enable-debugger"));
}

// ---- window validity, labels, history, functions (review finding P2, F7, F10, Labels) ----

PerfFrame V27(uint64_t seq, uint32_t valid)
{
    PerfFrame f;
    f.seq = static_cast<uint32_t>(seq);
    f.sampleSeq = seq;
    f.wireVersion = 27;
    f.valid = valid;
    f.c[SE_PERF_FRAME_CYCLES] = 400000;
    f.c[SE_PERF_SSH2_ON_CYCLES] = 400000;
    return f;
}

// Four equal 400,000-cycle frames; only one carries the VDP1 work counter (120,000 = 30%). The old
// panel summed all four against the whole window and drew 7.5% with no sign that three frames had
// not measured it.
void CheckWindowCoverage(bool validFirst)
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const bool v = validFirst ? i == 1 : i == 4;
        PerfFrame f = V27(i, SE_PERF_VALID_SSH2_INT | (v ? SE_PERF_VALID_VDP1_WORK : 0u));
        if (v) f.c[SE_PERF_VDP1_WORK_CYCLES] = 120000;
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    if (!Drawn("30% (1 of 4 frames)")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("30% (1 of 4 frames)"));
    CHECK(!Drawn("7.5%"));
}

void TestWindowCoverageBothOrders()
{
    CheckWindowCoverage(false);   // the valid frame is the newest (the review's repro)
    CheckWindowCoverage(true);    // the valid frame is the oldest
    {
        Rig rig;   // none valid: "not available", and no figure at all
        rig.model.Clear();
        for (uint64_t i = 1; i <= 4; ++i) rig.model.Push(V27(i, SE_PERF_VALID_SSH2_INT));
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("VDP1 command work"));
        CHECK(Drawn("not available"));
        CHECK(!Drawn("of 4 frames"));
    }
}

// The slave's integrated on-time is gated the same way: frames without SE_PERF_VALID_SSH2_INT claim
// the slave was on all frame, and averaging them in would read 81% instead of the one measurement.
void CheckSlaveCoverage(bool validFirst)
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const bool v = validFirst ? i == 1 : i == 4;
        PerfFrame f = V27(i, v ? SE_PERF_VALID_SSH2_INT : 0u);
        if (v) f.c[SE_PERF_SH2_SLEEP + 1] = 300000;   // 25% busy
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("25% busy (1 of 4 frames)"));
    CHECK(!Drawn("81%"));
}

void TestSlaveCoverageBothOrders()
{
    CheckSlaveCoverage(false);
    CheckSlaveCoverage(true);
}

// A window holding a v26 server's frames and a v27 server's shows both VDP1 figures under their own
// labels, each over its own frames; it never adds one to the other.
void CheckMixedWire(bool v26First)
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const bool legacy = v26First ? i <= 2 : i > 2;
        PerfFrame f = V27(i, legacy ? 0u : (SE_PERF_VALID_VDP1_WORK | SE_PERF_VALID_SSH2_INT));
        if (legacy) { f.wireVersion = 26; f.c[SE_PERF_V26_VDP1_ELAPSED] = 100000; }       // 25%
        else f.c[SE_PERF_VDP1_WORK_CYCLES] = 200000;                                       // 50%
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("VDP1 drawing"));
    CHECK(Drawn("VDP1 command work"));
    CHECK(Drawn("25% (2 of 4 frames)"));
    CHECK(Drawn("50% (2 of 4 frames)"));
    CHECK(!Drawn("37%") && !Drawn("38%"));     // the blend of the two
}

void TestMixedWireBothOrders()
{
    CheckMixedWire(true);
    CheckMixedWire(false);
}

// What the v27 server adds, and the labels.
void TestFrameTabDetailsAndLabels()
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 4; ++i)
    {
        PerfFrame f = V27(i, SE_PERF_VALID_ALL);
        f.c[SE_PERF_VDP1_WORK_CYCLES] = 600000;          // 150%: instant draw
        f.c[SE_PERF_VDP1_DMA_DISCARDED] = 40000;         // 10%
        f.c[SE_PERF_M68K_TOTAL_CYCLES] = 1000;
        f.c[SE_PERF_M68K_IDLE_CYCLES] = 700;
        f.c[SE_PERF_M68K_CYCLES] = 300;
        f.mode = SE_LIVE_PROF_FUNCTIONS;
        f.cacheMode = SE_PERF_CACHE_ON;
        if (i == 4) { f.gapCount = 3; f.gapFirst = 10; f.gapLast = 12; }
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    if (!Drawn("150%")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("Busy (includes bus waits)"));
    CHECK(Drawn("150%"));                                         // above 100%, not clamped
    CHECK(Drawn("VDP1 command work exceeds the frame in 4 frames"));
    CHECK(Drawn("discarded by DMA: 10% of the frame"));
    CHECK(Drawn("70% idle (stopped)"));
    CHECK(Drawn("Function attribution: on in 4 of 4 frames"));
    CHECK(Drawn("Lost records: 3 dropped by the emulator's ring"));
    CHECK(!Drawn("not available"));
}

// A v26 window has none of the v27 detail lines, and says nothing is available that v26 never had.
// The paired 68000 detail line (idle and executing) comes from ONE frame subset: the frames that
// carry SE_PERF_VALID_M68K_IDLE. Three frames without the bit (executed 100 of 100, idle unavailable)
// and one with it (executed 0, idle 100 of 100): the measured subset is 100% idle and 0% executing;
// the old line mixed that idle with the all-frame executing share and read "75% executing".
void CheckIdleLine(bool validFirst)
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 4; ++i)
    {
        const bool v = validFirst ? i == 1 : i == 4;
        PerfFrame f = V27(i, SE_PERF_VALID_SSH2_INT | (v ? SE_PERF_VALID_M68K_IDLE : 0u));
        f.c[SE_PERF_M68K_TOTAL_CYCLES] = 100;
        f.c[SE_PERF_M68K_CYCLES] = v ? 0 : 100;
        f.c[SE_PERF_M68K_IDLE_CYCLES] = v ? 100 : 0;
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    if (!Drawn("68000: 100% idle (stopped), 0% executing, of its own clock (1 of 4 frames)"))
        std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("68000: 100% idle (stopped), 0% executing, of its own clock (1 of 4 frames)"));
    CHECK(!Drawn("75% executing"));
    // The bar row averages executing over every frame and says so, so it cannot contradict the line.
    CHECK(Drawn("75% (all 4 frames)"));
}

void TestIdleLineMixedValidity()
{
    CheckIdleLine(false);
    CheckIdleLine(true);
}

void TestFrameTabV26HasNoDetails()
{
    Rig rig;   // v26 frames
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(!Drawn("discarded by DMA"));
    CHECK(!Drawn("Function attribution:"));
    CHECK(!Drawn("Lost records"));
    CHECK(Drawn("Busy (includes bus waits)"));
}

void TestBusTabUnitCacheAndBuckets()
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 2; ++i)
    {
        PerfFrame f = V27(i, SE_PERF_VALID_ALL);
        f.cacheMode = SE_PERF_CACHE_ON;
        f.c[SE_PERF_BUS_ACCESS_X + SE_PERF_XDEV_ABUS_DUMMY * 2] = 12;
        f.c[SE_PERF_BUS_ACCESS_X + SE_PERF_XDEV_UNMAPPED * 2 + 1] = 5;
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Buses"));
    harness.Settle();
    CHECK(Drawn("SH-2 bus requests per frame"));
    CHECK(Drawn("Cache mode: instruction cache emulated"));
    CHECK(Drawn("A-bus dummy area 12 reads"));
    CHECK(Drawn("Unmapped 0 reads, 5 writes"));
}

// The history strip: a frame that did not measure the value is "no data", not 0%; the tooltip names
// the frame by its real identity, or says it has none.
ImVec2 StripNewest(const std::string& rowLabel)
{
    const ImVec2 label = Where(rowLabel);
    return ImVec2(885.0f, label.y + ImGui::GetTextLineHeight() * 0.9f);
}

void TestHistoryStripNoDataAndIdentity()
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t i = 1; i <= 6; ++i)
    {
        // Slave integrated on-time only in the first five; the newest frame did not measure it.
        PerfFrame f = V27(i, SE_PERF_VALID_IDENTITY | (i < 6 ? SE_PERF_VALID_SSH2_INT : 0u));
        f.timelineId = 2;
        f.frameNo = 5000 + i;
        f.frame = 77;   // the snapshot number of the batch: never shown
        rig.model.Push(f);
    }
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    harness.Hover(StripNewest("Slave SH-2 busy"));
    const bool shown = Tip("Frame 5006 (timeline 2)");
    if (!shown) std::printf("tooltip: %s\n", TipDump().c_str());
    CHECK(shown);
    CHECK(Tip("no data"));
    CHECK(!Tip("Frame 77"));
    CHECK(!Tip("0%"));                 // not drawn as a measured zero
    // The previous frame did measure it (all on, nothing asleep: 100%).
    harness.Hover(ImVec2(885.0f - 58.0f, StripNewest("Slave SH-2 busy").y));
    CHECK(Tip("Frame 5005 (timeline 2)"));
    CHECK(Tip("100%"));
    CHECK(!Tip("no data"));
}

void TestHistoryStripV26HasNoIdentity()
{
    Rig rig;   // v26 frames: frame = 1000 + i is the snapshot number they arrived with
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    harness.Hover(StripNewest("Master SH-2 busy"));
    CHECK(Tip("Frame: not available"));
    CHECK(!Tip("1004"));
    CHECK(Tip("60%"));
}

// F7 in the panel.
void TestFunctionsOtherAndDenominators()
{
    {
        Rig rig;
        rig.model.Clear();
        for (uint64_t i = 1; i <= 2; ++i)
        {
            PerfFrame f = V27(i, SE_PERF_VALID_OTHER | SE_PERF_VALID_SSH2_INT);
            f.functions = true;
            f.fns = { { 0x06004000u, 30000 }, { 0x06005000u, 30000 } };
            f.otherNotAdmitted[0] = 25000; f.otherEvicted[0] = 15000;
            f.fnOther = 40000;
            f.satFlags = SE_PERF_SAT_TABLE_FULL | SE_PERF_SAT_TRUNCATED;
            rig.model.Push(f);
        }
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        ClickAt(harness, Where("Functions"));
        harness.Settle();
        if (!Drawn("Other (not listed)")) std::printf("drawn: %s\n", Dump().c_str());
        CHECK(Drawn("Other (not listed)"));
        CHECK(Drawn("30%"));                  // 30,000 of 100,000 attributed, not of the 60,000 listed
        CHECK(Drawn("40%"));                  // Other
        CHECK(!Drawn("50%"));
        CHECK(Drawn("Listed rows are the retained keys"));
        CHECK(Drawn("The table filled in 2 of 2 frames"));
        CHECK(Drawn("More than 64 functions ran in 2 of 2 frames"));
        CHECK(Drawn("Not observed (estimate)"));   // busy time nobody was charged for, apart from Other; labelled as an estimate
    }
    // Master and slave filters, each against that CPU's own attributed total.
    for (int filter = 0; filter < 3; ++filter)
    {
        Rig rig;
        rig.model.Clear();
        PerfFrame f = V27(1, SE_PERF_VALID_OTHER | SE_PERF_VALID_SSH2_INT);
        f.functions = true;
        f.fns = { { 0x06004000u, 30000 }, { 0x06010000u | SE_PERF_FN_SLAVE, 10000 } };
        f.otherNotAdmitted[0] = 10000;     // master attributed 40,000
        f.otherEvicted[1] = 5000;          // slave attributed 15,000
        f.fnOther = 15000;
        rig.model.Push(f);
        rig.panel.SetFnCpuFilter(filter);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        ClickAt(harness, Where("Functions"));
        harness.Settle();
        if (filter == 0) { CHECK(Drawn("55%")); CHECK(Drawn("18%")); CHECK(Drawn("27%")); }   // of 55,000: 30k, 10k, Other 15k
        if (filter == 1) { CHECK(Drawn("75%")); CHECK(Drawn("25%")); CHECK(!Drawn("func_0x06010000")); }   // of 40,000
        if (filter == 2) { CHECK(Drawn("67%")); CHECK(Drawn("33%")); CHECK(!Drawn("func_0x06004000")); }   // of 15,000
    }
    // A CPU filter over frames with no split says so rather than inventing a split.
    Rig old;   // v26 frames: functions on, no per-CPU Other
    old.panel.SetFnCpuFilter(1);
    ImGuiHarness h2([&] { old.Draw(); });
    h2.Settle();
    ClickAt(h2, Where("Functions"));
    h2.Settle();
    CHECK(Drawn("per-CPU split"));
}
}  // namespace

// ---- A scrubbed frame: the panel shows that frame's record, found by identity ----

// Frames 100..110 on timeline 2. Frames up to 105 kept the master 80% asleep (20% busy), the later
// ones 20% asleep (80% busy), so which frames a window held is visible in the figure; a different
// slave on-time per half lets the Buses / Functions tabs be told apart too.
void FillScrubModel(Rig& rig, uint32_t timeline = 2)
{
    rig.model.Clear();
    for (uint64_t n = 100; n <= 110; ++n)
    {
        PerfFrame f = V27(n, SE_PERF_VALID_SSH2_INT | SE_PERF_VALID_IDENTITY);
        f.timelineId = timeline;
        f.frameNo = n;
        f.frame = 7;   // the snapshot number of the batch: never the key
        f.c[SE_PERF_SH2_SLEEP] = n <= 105 ? 320000 : 80000;
        f.c[SE_PERF_BUS_ACCESS + SE_PERF_DEV_WRAM_H * 2] = n <= 105 ? 1000 : 9000;
        f.functions = true;
        f.fns = { { n <= 105 ? 0x06004000u : 0x06008000u, 1000 } };
        rig.model.Push(f);
    }
}

void Scrub(Rig& rig, uint32_t timeline, uint64_t frame, bool known = true)
{
    rig.host.scrubbed = true;
    rig.host.scrubIdentityKnown = known;
    rig.host.scrubTimeline = timeline;
    rig.host.scrubFrame = frame;
}

void TestScrubbedAnchorsFigures()
{
    Rig rig;
    FillScrubModel(rig);
    {   // Live: all eleven frames, no "showing" line -- as before this feature.
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(!Drawn("(scrubbed)"));
        CHECK(!Drawn("20% busy") && !Drawn("80% busy"));   // 6 of 11 frames at 20%, 5 at 80%: 47%
        CHECK(Drawn("47% busy"));
    }
    Scrub(rig, 2, 105);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    // The window of 1 s (60 frames) ends at frame 105: only the six 20% frames.
    if (!Drawn("20% busy")) std::printf("drawn: %s\n", Dump().c_str());
    CHECK(Drawn("20% busy"));
    CHECK(!Drawn("47% busy") && !Drawn("80% busy"));
    CHECK(Drawn("Showing frame 105 (scrubbed), newest is 110"));
    // The Buses and Functions tabs follow the same anchor.
    ClickAt(harness, Where("Buses"));
    harness.Settle();
    CHECK(Drawn("1000"));                        // frame <=105's work-RAM count, not the newer 9000
    CHECK(!Drawn("9000") && !Drawn("5000"));
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    CHECK(Drawn("UpdatePlayer"));                // the function of frames up to 105
    CHECK(!Drawn("func_0x06008000"));
}

void TestScrubbedNewestHasNoNote()
{
    Rig rig;
    FillScrubModel(rig);
    Scrub(rig, 2, 110);   // scrubbed, but to the newest recorded frame
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(!Drawn("Showing frame"));
    CHECK(Drawn("47% busy"));   // the window ends at the newest frame: all eleven
}

void TestScrubbedMissingRecord()
{
    // Each of these must say so and show no figure from any other frame.
    struct Case { uint32_t timeline; uint64_t frame; bool known; };
    const Case cases[] = {
        { 2, 99, true },      // evicted / before the profiler was on
        { 2, 111, true },     // newer than anything stored
        { 3, 105, true },     // the frame number exists, on another timeline
        { 2, 105, false },    // the capture's timeline is not known
    };
    for (const Case& c : cases)
    {
        Rig rig;
        FillScrubModel(rig);
        Scrub(rig, c.timeline, c.frame, c.known);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        char want[64];
        std::snprintf(want, sizeof(want), "No profiler data for frame %llu", static_cast<unsigned long long>(c.frame));
        if (!Drawn(want)) std::printf("drawn: %s\n", Dump().c_str());
        CHECK(Drawn(want));
        CHECK(Drawn("No Profiling Data"));                        // the tab body itself
        CHECK(!Drawn("% busy") && !Drawn("Frame length"));       // nothing from another frame
        CHECK(!Drawn("Showing frame"));
        ClickAt(harness, Where("Buses"));
        harness.Settle();
        CHECK(Drawn(want) && Drawn("No Profiling Data") && !Drawn("1000") && !Drawn("9000"));
        ClickAt(harness, Where("Functions"));
        harness.Settle();
        CHECK(Drawn(want) && Drawn("No Profiling Data") && !Drawn("UpdatePlayer") && !Drawn("func_0x06008000"));
    }
    // The message names the limit it can be (the ring's capacity).
    Rig rig;
    FillScrubModel(rig);
    Scrub(rig, 2, 99);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("older than the last 16 kept"));
}

// After Clear while scrubbed the history is empty, and the scrubbed frame is still one with no record:
// every per-frame tab says so instead of "waiting for a frame" (seen on the real emulator).
void TestScrubbedAfterClear()
{
    Rig rig;
    rig.model.Clear();
    Scrub(rig, 2, 105);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("No profiler data for frame 105"));
    CHECK(Drawn("No Profiling Data") && !Drawn("Waiting for the emulator"));
    ClickAt(harness, Where("Buses"));
    harness.Settle();
    CHECK(Drawn("No Profiling Data") && !Drawn("Waiting for the emulator"));
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    CHECK(Drawn("No Profiling Data"));
}

void TestScrubbedRecordWithoutIdentity()
{
    Rig rig;
    rig.model.Clear();
    for (uint64_t n = 100; n <= 103; ++n)
    {
        PerfFrame f = V27(n, SE_PERF_VALID_SSH2_INT);   // no identity bit
        f.timelineId = 2;
        f.frameNo = n;
        rig.model.Push(f);
    }
    Scrub(rig, 2, 102);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("No profiler data for frame 102"));
}

// The status line has a fixed place: a row below it sits at the same y whether the line is empty,
// a "showing" note, or a "no data" message.
void TestScrubNoteDoesNotMoveRows()
{
    float yLive = 0, yNote = 0, yMissing = 0;
    {
        Rig rig;
        FillScrubModel(rig);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        yLive = Where("Frame length:").y;
    }
    {
        Rig rig;
        FillScrubModel(rig);
        Scrub(rig, 2, 105);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("Showing frame 105"));
        yNote = Where("Frame length:").y;
    }
    {
        Rig rig;
        FillScrubModel(rig);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        rig.host.scrubbed = true; rig.host.scrubIdentityKnown = true; rig.host.scrubTimeline = 2; rig.host.scrubFrame = 105;
        harness.Settle();
        CHECK(Drawn("Showing frame 105"));
        // And it appearing / disappearing in one panel: the row stays where it was.
        const float before = Where("Frame length:").y;
        rig.host.scrubbed = false;
        harness.Settle();
        CHECK(!Drawn("Showing frame"));
        CHECK(Where("Frame length:").y == before);
        yMissing = before;
    }
    CHECK(yLive > 0 && yLive == yNote && yNote == yMissing);

    // The missing-data message is in the same place as the note (its tab body then replaces the
    // figures, so the check is on the Window row above the tabs).
    Rig rig;
    FillScrubModel(rig);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    const float tabsLive = Where("Frame").y;
    Scrub(rig, 2, 999);
    harness.Settle();
    CHECK(Drawn("No profiler data for frame 999"));
    CHECK(Where("Frame").y == tabsLive);
}

// Hover on a strip still names the frame under the pointer, scrubbed or not.
void TestScrubbedStripHoverUnchanged()
{
    Rig rig;
    FillScrubModel(rig);
    Scrub(rig, 2, 105);
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    harness.Hover(StripNewest("Master SH-2 busy"));
    CHECK(Tip("Frame 110 (timeline 2)"));   // the newest is still at the right edge: the strip is not re-anchored
}

// ---- After a rewind the ring still holds the replaced timeline's records ----

// Eight records of timeline 1 (frames 5000..5007, master 20% busy, on in functions mode) directly
// followed by eight of timeline 2 (frames 3915..3922, master 80% busy): the shape the real emulator
// showed after "Play from here". An average that crossed the boundary would read 50% and "16 of 16".
void FillRewoundModel(Rig& rig)
{
    rig.model.Clear();
    uint64_t seq = 1;
    for (int tl = 1; tl <= 2; ++tl)
    {
        for (uint64_t i = 0; i < 8; ++i)
        {
            PerfFrame f = V27(seq++, SE_PERF_VALID_SSH2_INT | SE_PERF_VALID_IDENTITY | SE_PERF_VALID_MODE);
            f.timelineId = tl;
            f.frameNo = (tl == 1 ? 5000 : 3915) + i;
            f.mode = SE_LIVE_PROF_FUNCTIONS;
            f.c[SE_PERF_SH2_SLEEP] = tl == 1 ? 320000 : 80000;
            rig.model.Push(f);
        }
    }
}

void TestRewoundTimelineWindows()
{
    float yClean = 0, yLive = 0, yScrub = 0;
    {   // One timeline only: no cut, no note -- and where the rows are.
        Rig rig;
        rig.model.Clear();
        for (uint64_t n = 0; n < 8; ++n)
        {
            PerfFrame f = V27(n + 1, SE_PERF_VALID_SSH2_INT | SE_PERF_VALID_IDENTITY | SE_PERF_VALID_MODE);
            f.timelineId = 2; f.frameNo = 3915 + n; f.mode = SE_LIVE_PROF_FUNCTIONS;
            f.c[SE_PERF_SH2_SLEEP] = 80000;
            rig.model.Push(f);
        }
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(!Drawn("timeline change"));
        yClean = Where("Frame length:").y;
    }
    {   // Live view of the rewound ring.
        Rig rig;
        FillRewoundModel(rig);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        if (!Drawn("80% busy")) std::printf("drawn: %s\n", Dump().c_str());
        CHECK(Drawn("80% busy"));                                   // the new timeline's figure alone
        CHECK(!Drawn("50% busy") && !Drawn("20% busy"));
        CHECK(Drawn("on in 8 of 8 frames") && !Drawn("16 of 16"));   // not the replaced timeline's frames
        CHECK(Drawn("Averaging 8 of 16 frames (the rest are from before a rewind or state load)"));
        yLive = Where("Frame length:").y;
    }
    {   // Scrubbed to frame 3920 (index 13 of 16): the six new-timeline frames ending there.
        Rig rig;
        FillRewoundModel(rig);
        Scrub(rig, 2, 3920);
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("80% busy") && !Drawn("50% busy") && !Drawn("20% busy"));
        CHECK(Drawn("on in 6 of 6 frames"));
        CHECK(Drawn("Showing frame 3920 (scrubbed), newest is 3922"));
        CHECK(Drawn("; averaging 6 of 14 frames (the rest are from before a rewind or state load)"));
        yScrub = Where("Frame length:").y;
        // Scrubbed back onto the replaced timeline: its own records only, and its own figure.
        Scrub(rig, 1, 5004);
        harness.Settle();
        // The strip ends at the mark there: the ring's later records are the ones the rewind replaced
        // and the new timeline, neither of which followed this frame.
        CHECK(Drawn("the red mark is the frame shown"));
        CHECK(Drawn("20% busy") && !Drawn("50% busy") && !Drawn("80% busy"));
        CHECK(Drawn("on in 5 of 5 frames"));
        CHECK(!Drawn("timeline change"));                            // the five records before it are all timeline 1
    }
    // The status line is reserved either way: nothing moves when the cut note appears.
    CHECK(yClean > 0 && yClean == yLive && yLive == yScrub);
}

// ---- Game FPS and Emulation Speed rows ----
// Sixteen v27 frames with an identity, stamped as if they arrived 'hostPerFrame' apart; 'drawEvery' 0 =
// VDP1 never started a draw, otherwise every Nth frame did.
void FillSpeedModel(Rig& rig, int drawEvery, double hostPerFrame = 1.0 / kDisplayHzNtsc)
{
    rig.model.Clear();
    for (uint64_t i = 0; i < 16; ++i)
    {
        PerfFrame f = V27(i + 1, SE_PERF_VALID_SSH2_INT | SE_PERF_VALID_IDENTITY);
        f.timelineId = 1;
        f.frameNo = 2000 + i;
        f.arrivalSec = 50.0 + static_cast<double>(i) * hostPerFrame;
        if (drawEvery > 0 && i % static_cast<uint64_t>(drawEvery) == 0) f.c[SE_PERF_VDP1_DRAW_STARTS] = 1;
        rig.model.Push(f);
    }
}

void TestGameFpsAndSpeedRows()
{
    {   // A game that draws every other display frame, emulated in real time.
        Rig rig;
        FillSpeedModel(rig, 2);
        rig.host.nowSec = 50.0 + 15.0 / kDisplayHzNtsc + 0.01;
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        if (!Drawn("30.0 fps (8 of 16 frames drew)")) std::printf("drawn: %s\n", Dump().c_str());
        CHECK(Drawn("Game FPS"));
        CHECK(Drawn("30.0 fps (8 of 16 frames drew)"));
        CHECK(Drawn("Emulation Speed"));
        CHECK(Drawn("100%"));
        CHECK(Drawn("Display Rate"));
        CHECK(Drawn("NTSC (59.94 Hz)"));
        // The tooltips state the measure and its limits.
        for (int i = 0; i < 20; ++i) harness.Hover(Where("Game FPS"));   // item tooltips wait out a hover delay
        if (!Tip("share of display frames in the window in which VDP1 started drawing")) std::printf("tooltip: %s\n", TipDump().c_str());
        CHECK(Tip("share of display frames in the window in which VDP1 started drawing"));
        CHECK(Tip("reads the display rate"));
        CHECK(Tip("nothing with VDP1"));
        for (int i = 0; i < 20; ++i) harness.Hover(Where("Emulation Speed"));
        CHECK(Tip("100% is full speed"));
        CHECK(Tip("paused"));
    }
    {   // Half speed: each frame takes twice the host time.
        Rig rig;
        FillSpeedModel(rig, 1, 2.0 / kDisplayHzNtsc);
        rig.host.nowSec = 50.0 + 30.0 / kDisplayHzNtsc;
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("59.9 fps (16 of 16 frames drew)"));
        CHECK(Drawn("50%"));
    }
    {   // No VDP1 drawing is not 0 fps; a silent stream is paused, not a number.
        Rig rig;
        FillSpeedModel(rig, 0);
        rig.host.nowSec = 80.0;
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("no VDP1 draws"));
        CHECK(Drawn("paused"));
        CHECK(!Drawn("0.0 fps"));
    }
    {   // Records without a counter or a timestamp: nothing is invented.
        Rig rig;
        rig.model.Clear();
        for (uint64_t i = 1; i <= 4; ++i)
        {
            PerfFrame f = V27(i, 0);
            f.counterCount = 4;
            rig.model.Push(f);
        }
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        CHECK(Drawn("not measured"));
        CHECK(Drawn("no timing"));
        CHECK(!Drawn("fps ("));
    }
}

// Scrubbed back, the rows are those of the anchored window: Game FPS is counter-based, so it works on
// any recorded frame; the speed is from the records' own arrival times.
void TestGameFpsAndSpeedScrubbed()
{
    Rig rig;
    FillSpeedModel(rig, 2);
    rig.host.nowSec = 500.0;      // long after: live this would read "paused"
    rig.host.scrubbed = true;
    rig.host.scrubIdentityKnown = true;
    rig.host.scrubTimeline = 1;
    rig.host.scrubFrame = 2011;   // index 11: twelve frames end there
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("30.0 fps (6 of 12 frames drew)"));
    CHECK(Drawn("100%"));
    CHECK(!Drawn("paused"));
}

// A scrub anchored on the NEWEST record ends at the same place as the live view, but it is still a
// recorded window: the wall clock moving on must not turn its speed into "paused".
void TestGameFpsAndSpeedScrubbedNewest()
{
    Rig rig;
    FillSpeedModel(rig, 2);
    rig.host.nowSec = 500.0;
    rig.host.scrubbed = true;
    rig.host.scrubIdentityKnown = true;
    rig.host.scrubTimeline = 1;
    rig.host.scrubFrame = 2015;   // the newest of the sixteen records
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    CHECK(Drawn("30.0 fps (8 of 16 frames drew)"));
    CHECK(Drawn("100%"));
    CHECK(!Drawn("paused"));
}

// Raw-PC ranges fold into the function the host proves they belong to: their cycles join that
// function's own recorded row (one row, keyed by entry and CPU), master and slave never merge, and
// a range the host does not prove stays "at ...".
void TestFunctionsFoldRawPc()
{
    {
    Rig rig;
    std::vector<int> askedCpu;
    rig.host.functionContaining = [&](int cpu, uint32_t range, uint32_t* entry)
    {
        askedCpu.push_back(cpu);
        if (cpu == 0 && range == 0x06020040u) { *entry = 0x06004000u; return true; }
        return false;
    };
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    CHECK(!Drawn("at 06020040"));
    CHECK(Drawn("UpdatePlayer"));
    CHECK(Drawn("102.0 k"));          // 90,000 recorded + 12,000 folded, per frame
    CHECK(!Drawn("90.0 k"));          // not a second UpdatePlayer row
    CHECK(!askedCpu.empty() && askedCpu.back() == 0);
    }
    {
    // The same range and entry on both CPUs: two rows, each with its own CPU's cycles.
    Rig rig({ { 0x06004000u, 90000 }, { SE_PERF_FN_RAW_PC | 0x06020040u, 12000 },
              { SE_PERF_FN_RAW_PC | SE_PERF_FN_SLAVE | 0x06020040u, 40000 } });
    rig.host.functionContaining = [](int, uint32_t range, uint32_t* entry)
    {
        if (range == 0x06020040u) { *entry = 0x06004000u; return true; }
        return false;
    };
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    CHECK(Drawn("102.0 k"));          // master: 90,000 + 12,000
    CHECK(Drawn("40.0 k"));           // slave: its own range only
    CHECK(!Drawn("at 06020040"));
    }
    {
    // Not proven: the range keeps its own row and the "at" label.
    Rig rig;
    rig.host.functionContaining = [](int, uint32_t, uint32_t*) { return false; };
    ImGuiHarness harness([&] { rig.Draw(); });
    harness.Settle();
    ClickAt(harness, Where("Functions"));
    harness.Settle();
    CHECK(Drawn("at 06020040"));
    CHECK(Drawn("90.0 k"));

    // The Function header says how to read the rows: independent, and what "func_0x" and "at" mean.
    const ImVec2 head = Where("Function");
    CHECK(head.x >= 0.0f);
    // A tooltip on an item waits for the pointer to rest (ImGuiHoveredFlags_ForTooltip): hover a while.
    for (int i = 0; i < 10; ++i) harness.Hover(head);
    if (!Tip("rows are not nested")) std::printf("tips: %s\n", TipDump().c_str());
    CHECK(Tip("rows are not nested"));
    CHECK(Tip("func_0x0600xxxx (bios_0x... in the BIOS): an unnamed function entered at that address."));
    CHECK(Tip("whose function the profiler does not know"));
    }
}

// The Function rows print the names App gives them, FunctionNames::NameOf, which is the default spelling
// for an unnamed function and a name stored at any mirror for a named one; with no name lookup at all the
// panel's own fallback is that same default spelling (FunctionNamingPlan items 1-3).
void TestFunctionRowsUseTheSharedNames()
{
    {
        Rig rig;
        rig.host.functionName = nullptr;
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        ClickAt(harness, Where("Functions"));
        harness.Settle();
        CHECK(Drawn("func_0x06004000"));   // the fallback is the shared spelling, not a second one
        CHECK(Drawn("func_0x06010000"));
        CHECK(Drawn("at 06020040"));
    }
    {
        // A name stored under the cache-through spelling, through a save and reload of saturn_functions.txt,
        // shows on the row the profiler reports at the cached address.
        SetWorkFolder(".");
        const std::string file = WorkFilePath("saturn_functions.txt");
        std::remove(file.c_str());
        {
            FunctionNames fn;
            fn.Load();
            fn.Rename(0x26010000u, "SlaveMain");
            CHECK(fn.Save());
        }
        FunctionNames names;
        CHECK(names.Load());
        Rig rig;
        rig.host.functionName = [&](uint32_t a) { return names.NameOf(a); };
        ImGuiHarness harness([&] { rig.Draw(); });
        harness.Settle();
        ClickAt(harness, Where("Functions"));
        harness.Settle();
        CHECK(Drawn("SlaveMain"));
        CHECK(!Drawn("func_0x06010000"));
        CHECK(Drawn("func_0x06004000"));   // the unnamed one
        std::remove(file.c_str());
        std::remove((file + ".lock").c_str());   // Save locks beside the file
        SetWorkFolder("");
    }
}

int main()
{
    TestFunctionRowsUseTheSharedNames();
    TestGameFpsAndSpeedRows();
    TestGameFpsAndSpeedScrubbed();
    TestGameFpsAndSpeedScrubbedNewest();
    TestRewoundTimelineWindows();
    TestScrubbedAnchorsFigures();
    TestScrubbedNewestHasNoNote();
    TestScrubbedMissingRecord();
    TestScrubbedAfterClear();
    TestScrubbedRecordWithoutIdentity();
    TestScrubNoteDoesNotMoveRows();
    TestScrubbedStripHoverUnchanged();
    TestFrameTab();
    TestVdp1Presentation();
    TestBusTab();
    TestMemoryTab();
    TestFunctionsTab();
    TestFunctionsFoldRawPc();
    TestWindowCoverageBothOrders();
    TestSlaveCoverageBothOrders();
    TestMixedWireBothOrders();
    TestFrameTabDetailsAndLabels();
    TestFrameTabV26HasNoDetails();
    TestIdleLineMixedValidity();
    TestBusTabUnitCacheAndBuckets();
    TestHistoryStripNoDataAndIdentity();
    TestHistoryStripV26HasNoIdentity();
    TestFunctionsOtherAndDenominators();
    if (gFailures) { std::printf("%d check(s) failed\n", gFailures); return 1; }
    std::printf("ProfilerPanelTests passed\n");
    return 0;
}
