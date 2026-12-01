// Profiler panel: draws what ProfilerModel holds. Four tabs --
//   Frame      where each emulated frame's time went: both SH-2s (busy / stalled / asleep / off),
//              VDP1 drawing, the SCU DSP and the 68000, as budget bars plus a history graph
//   Buses      SH-2 accesses per device grouped by bus, and SCU DMA traffic by level and route
//   Memory     how full each fixed RAM is and which parts are being rewritten, as block maps
//   Functions  the functions the SH-2s spent their time in (opt-in: it slows the emulator)
//
// The panel owns only view state (averaging window, which CPU to list). Everything it shows comes
// in through Draw's arguments and everything it wants done goes out through Host, so it draws
// headlessly under ImGuiHarness with a hand-filled model.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "Debug/ProfilerModel.h"

namespace sfe
{

class ProfilerPanel
{
public:
    struct Host
    {
        bool live = false;            // a live emulator is the source
        bool hasCounters = false;     // ...and it produces profiler counters (SE_LIVE_CAP_PROFILER)
        bool canFunctions = false;    // ...and can attribute time to functions (a debugger build)
        // Display name of the function entered at 'address' ("func_0x06004000" or the user's name).
        std::function<std::string(uint32_t address)> functionName;
        // Entry of the function a raw-PC range (its 16-byte start) on 'cpu' belongs to, when the
        // caller can PROVE it (see Debug/RawPcFolder.h); false leaves the range listed as "at ...".
        std::function<bool(int cpu, uint32_t range, uint32_t* entry)> functionContaining;
        std::function<void(int cpu, uint32_t address)> goToCode;      // show in SH-2 Assembly
        std::function<void(uint32_t address)> goToMemory;             // show in Memory
        // Memory tab block menu > Diff Prev Frame: compare the shown recorded frame with the frame
        // recorded before it, opened at 'address'. The refusal says why it cannot ("" = it can); with
        // either unset the item is not offered.
        std::function<std::string()> diffPrevFrameRefusal;
        std::function<void(uint32_t address)> diffPrevFrame;
        std::function<void(uint32_t address, uint32_t size)> diffBlockPrevFrame;
        // The caller's monotonic clock in seconds (the same clock that stamped the records), or negative
        // when unknown. Emulation Speed needs it to tell "paused" from "no record yet".
        double   nowSec = -1.0;
        // The user is scrubbed back to a recorded frame (not live at the newest). Then every Frame /
        // Buses / Functions figure and the history marker are anchored at the record with exactly
        // this identity. scrubFrame is the displayed frame's number; scrubIdentityKnown says the
        // timeline it was captured on is known too (an emulator that does not state it, or a
        // recording that predates it, can never match a record). Matching is by (timeline, frame),
        // never by position or by number alone.
        bool     scrubbed = false;
        bool     scrubIdentityKnown = false;
        uint32_t scrubTimeline = 0;
        uint64_t scrubFrame = 0;
    };

    // Returns true if the user asked for the history to be cleared.
    bool Draw(const ProfilerModel& model, const MemoryPoolTracker& pools, const Host& host);

    // What the panel needs gathered for it, read by the owner every frame.
    bool WantsFunctions() const { return mFunctions; }    // keep function attribution on
    bool WantsPools() const { return mPoolsVisible; }     // the Memory tab is showing
    void SetWantsFunctions(bool on) { mFunctions = on; }
    // The panel was not drawn this frame (hidden or collapsed): nothing is showing.
    void NotDrawn() { mPoolsVisible = false; }

    size_t WindowFrames() const;
    // Which SH-2 the Functions tab lists: 0 both, 1 master, 2 slave.
    int  FnCpuFilter() const { return mFnCpu; }
    void SetFnCpuFilter(int cpu) { mFnCpu = cpu < 0 ? 0 : (cpu > 2 ? 2 : cpu); }

private:
    // Resolve which record the Frame / Buses / Functions tabs are anchored at for this frame.
    void ResolveView(const ProfilerModel& model, const Host& host);
    void NoteWindowCut(const ProfilerModel& model);
    void DrawFrameTab(const ProfilerModel& model);
    void DrawBusTab(const ProfilerModel& model);
    void DrawMemoryTab(const MemoryPoolTracker& pools, const Host& host);
    void DrawFunctionsTab(const ProfilerModel& model, const Host& host);

    int  mWindow = 2;            // index into the averaging-window choices (1 second)
    bool mFunctions = false;
    bool mPoolsVisible = false;
    int  mFnCpu = 0;             // 0 both, 1 master, 2 slave
    // The Functions row the user last clicked (entry << 2 | slave << 1 | known), outlined until another
    // is clicked. Entries are 32-bit, so no row's key is the "none" value.
    uint64_t mFnSelected = ~0ull;
    uint32_t mBlockMenuAddress = 0;   // the Memory tab block the context menu was opened on
    uint32_t mBlockMenuSize = 0;
    // The record does not say NTSC or PAL; Game FPS and Emulation Speed convert frames to seconds with
    // this assumption. 0 = NTSC (59.94 Hz), 1 = PAL (50 Hz).
    int  mDisplayStd = 0;
    double mNowSec = -1.0;       // Host::nowSec of the frame being drawn
    // The view resolved at the top of Draw. mViewEnd is the number of frames from the oldest that the
    // windows end at (Count() when live), mAnchor the marked record's index (-1 = none), and
    // mViewMissing means a scrubbed frame has no record: nothing per-frame is shown then.
    size_t      mViewEnd = 0;
    long        mAnchor = -1;
    size_t      mStripEnd = 0;   // where the history strips end (the newest frame unless the mark would fall off)
    bool        mViewMissing = false;
    std::string mViewNote;       // the fixed status line's text
    std::string mMissingText;    // what the tab bodies show when the scrubbed frame has no record
};

}  // namespace sfe
