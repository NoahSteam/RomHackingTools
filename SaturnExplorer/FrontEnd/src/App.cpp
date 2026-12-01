#include "App.h"
#include "HwEventFormat.h"
#include "saturnexplorer/SeFilePath.h"   // UTF-8 paths on Windows (A12-25)
#include "ArgSplit.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <system_error>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"  // DockBuilder + BeginViewportSideBar for the default layout

#include "Platform/IPlatform.h"
#include "Debug/BreakpointEdit.h"   // Breakpoints panel Add/Edit dialog text parsing
#include "Debug/FunctionExport.h"   // SH-2 Assembly's Export SH-2 Function / Export Decompiled Code text
#include "PanelWidgets.h"     // shared row/cell widget helpers (row Selectable flags)
#include "SaturnRegions.h"
#include "Theme.h"
#include "Disc/IsoBuilder.h"      // rebuild the data track's ISO-9660 filesystem
#include "Disc/DiscBuilder.h"     // Build Disc Image: BIN/CUE (+ audio tracks) or ISO
#include "Disc/PathUtil.h"        // ReadWholeFile: a checked read of IP.BIN
#include "DataSearch.h"           // IsDirectory / PathExists for the disc build
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include "FileWrite.h"
#include "WorkFiles.h"           // SetWorkFolder: the names, notes and starts files stay where the app started (A9-23)          // FileOrDirectoryExists: an unused folder for each diff comparison
#include "DiffTool.h"             // hand the two compared frames to an external diff program
#include "BinaryWriter.h"         // PushU16/PushU32 + the shared BMP encoders
#include "Debug/FormatString.h"   // tracepoint output mini-syntax
#include "Debug/PokeReport.h"     // the words for an emulator edit that may not have landed
#include "Debug/ConditionEval.h"  // conditional-breakpoint / gated-tracepoint guards
#include "Debug/Sh2Disasm.h"      // disassemble the accessing instruction in the Access Log
#include "Debug/Sh2RegInfo.h"     // SH-2 register names / meanings + the SR decode
#include "Debug/InspectionRouting.h"  // pseudocode inspection: restore gate and request routing
#include "Debug/FunctionSymbol.h"   // the assembler's name lookup
#include "Sh2Operands.h"          // Sh2MayAccessRange: could the halting instruction touch a watchpoint
#include "ScspMix.h"              // mix the frame's sounding voices into one preview
#include "Debug/M68kDisasm.h"     // SCSP 68000 sound-CPU disassembly
#include "SavestateDriver.h"
#include "SeLiveProtocol.h"  // pure protocol constants: SE_LIVE_VERSION, SE_PAD_* masks.
                             // Safe in every build (no threads/sockets); the pad-mask
                             // decode below and ControllerPanel both need it unconditionally.
#include "Sh2Address.h"       // CanonicalAddress: a breakpoint matches a halt at any mirror
#include "LayoutAdoption.h"
#ifdef SE_ENABLE_LIVE
#include "LiveDriver.h"      // native builds only (threads/sockets)
#include "LiveCapture.h"
#endif

namespace sfe
{

namespace
{

// Monotonic host seconds, for stamping profiler records on arrival (Emulation Speed). Lives here so the
// profiler model and panel never read a clock themselves and stay unit-testable.
double ProfilerClockSeconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The web guides (SaturnExplorer/web/guides), deployed to GitHub Pages by saturn-explorer-guides.yml.
const char* const kGuidesSiteUrl = "https://noahsteam.github.io/RomHackingTools/";

#ifdef SE_ENABLE_LIVE
// Saturn runs at ~60 fps; the recorder's window is expressed in frames, so the
// UI converts its seconds knob through this. Pre-capture memory estimate uses a
// typical compressed frame size until a real average is available.
constexpr int    kFramesPerSecond   = 60;
constexpr int    kMaxRecordSeconds  = 30;   // the longest scrub history the user can ask for
// The Profiler keeps a record for every frame the user can scrub to, or the panel would have nothing to
// show for the older ones. Its ring is twice that (kProfilerScrubCapacity): the frame recorder drops
// frames while its compressor is behind, so its entries span more emulated frames than they number.
static_assert(static_cast<size_t>(kMaxRecordSeconds) * kFramesPerSecond <= kProfilerScrubCapacity,
              "the profiler ring must cover the longest scrub history");
constexpr double kEstBytesPerFrame  = 1.3 * 1024.0 * 1024.0;
#endif

// Swaps a context pointer for the lifetime of the scope and restores it on exit,
// so pointing the panels at a scrub context mid-frame can't leak past this draw
// (even if an early return is added between the swap and the end of the frame).
struct ScopedContextSwap
{
    se_context** slot;
    se_context*  saved;
    ScopedContextSwap(se_context** s, se_context* now) : slot(s), saved(*s) { *s = now; }
    ~ScopedContextSwap() { *slot = saved; }
    ScopedContextSwap(const ScopedContextSwap&) = delete;
    ScopedContextSwap& operator=(const ScopedContextSwap&) = delete;
};

// ImGui::Checkbox wants a bool*, but se_render_opts stores flags as uint8_t.
// Bridge them safely rather than aliasing a uint8_t* as bool*.
bool CheckboxU8(const char* label, uint8_t* value)
{
    bool checked = (*value != 0);
    bool changed = ImGui::Checkbox(label, &checked);
    if (changed)
    {
        *value = checked ? 1 : 0;
    }
    return changed;
}

// --- Small hand-drawn vector icons (no icon font). Each draws centered at 'c'
// with half-extent ~'r' onto 'dl'. Colors come from the theme so they track it. ---
void IconPlay(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
{
    dl->AddTriangleFilled(ImVec2(c.x - r * 0.6f, c.y - r), ImVec2(c.x - r * 0.6f, c.y + r),
                          ImVec2(c.x + r, c.y), col);
}
void IconPause(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
{
    const float w = r * 0.38f;
    dl->AddRectFilled(ImVec2(c.x - r * 0.55f, c.y - r), ImVec2(c.x - r * 0.55f + w, c.y + r), col, 1.0f);
    dl->AddRectFilled(ImVec2(c.x + r * 0.17f, c.y - r), ImVec2(c.x + r * 0.17f + w, c.y + r), col, 1.0f);
}
void IconStep(ImDrawList* dl, ImVec2 c, float r, ImU32 col)   // play + bar (step forward)
{
    dl->AddTriangleFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x - r, c.y + r),
                          ImVec2(c.x + r * 0.35f, c.y), col);
    dl->AddRectFilled(ImVec2(c.x + r * 0.55f, c.y - r), ImVec2(c.x + r, c.y + r), col, 1.0f);
}

void IconTri(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool left)
{
    const float s = left ? -1.0f : 1.0f;
    dl->AddTriangleFilled(ImVec2(c.x - s * r, c.y - r), ImVec2(c.x - s * r, c.y + r),
                          ImVec2(c.x + s * r, c.y), col);
}
enum class Ico { Play, Pause, Step, Prev, Next, PlayHere };

// Icon-only button (fixed square-ish size). 'id' must be unique (kept invisible
// with "##"); the glyph is drawn over the button rect. Returns true when pressed.
bool IconButton(const char* id, Ico ico, const char* tip, bool disabled = false)
{
    const float h = ImGui::GetFrameHeight();
    if (disabled) ImGui::BeginDisabled();
    const bool pressed = ImGui::Button(id, ImVec2(h * 1.5f, h));
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    const ImVec2 c((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
    const float r = h * 0.22f;
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    switch (ico)
    {
    case Ico::Play:  IconPlay(dl, c, r, col); break;
    case Ico::Pause: IconPause(dl, c, r, col); break;
    case Ico::Step:  IconStep(dl, c, r, col); break;
    // Prev / Next are frame *steps*, so they get the conventional bar-on-the-leading-edge
    // glyph. A bare triangle is what Play draws, and Play sits directly between them in
    // the transport bar — three identical shapes there read as three play buttons.
    case Ico::Prev:
        dl->AddRectFilled(ImVec2(c.x - r * 1.3f, c.y - r), ImVec2(c.x - r * 0.95f, c.y + r), col, 1.0f);
        IconTri(dl, ImVec2(c.x + r * 0.15f, c.y), r, col, true); break;
    case Ico::Next:
        IconTri(dl, ImVec2(c.x - r * 0.15f, c.y), r, col, false);
        dl->AddRectFilled(ImVec2(c.x + r * 0.95f, c.y - r), ImVec2(c.x + r * 1.3f, c.y + r), col, 1.0f); break;
    // Play-from-here is Play anchored to a point: a marker bar, then the play triangle. It is
    // the mirror of Next (triangle, then bar), so the two cannot be mistaken for each other.
    case Ico::PlayHere:
        dl->AddRectFilled(ImVec2(c.x - r * 1.3f, c.y - r), ImVec2(c.x - r * 0.95f, c.y + r), col, 1.0f);
        IconTri(dl, ImVec2(c.x + r * 0.15f, c.y), r, col, false); break;
    }
    if (disabled) ImGui::EndDisabled();
    // Also when disabled: a disabled button's tip is the one place that says why (Pause on a build without the
    // frame gate passes exactly that), and skipping it here meant that text was never seen.
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tip);
    return pressed;
}

const char* CommandTypeName(se_command_type type)
{
    switch (type)
    {
    case SE_CMD_NORMAL_SPRITE:    return "Normal";
    case SE_CMD_SCALED_SPRITE:    return "Scaled";
    case SE_CMD_DISTORTED_SPRITE: return "Distorted";
    case SE_CMD_POLYGON:          return "Polygon";
    case SE_CMD_POLYLINE:         return "Polyline";
    case SE_CMD_LINE:             return "Line";
    case SE_CMD_USER_CLIP:        return "User Clip";
    case SE_CMD_SYSTEM_CLIP:      return "System Clip";
    case SE_CMD_LOCAL_COORD:      return "Local Coord";
    default:                      return "Unknown";
    }
}

const char* CdStatusName(uint8_t status)
{
    switch (status)
    {
    case SE_CD_IDLE:  return "idle";
    case SE_CD_SEEK:  return "seeking";
    case SE_CD_READ:  return "reading";
    case SE_CD_PLAY:  return "playing (CD-DA)";
    case SE_CD_PAUSE: return "paused";
    case SE_CD_SCAN:  return "scanning";
    default:          return "?";
    }
}

const char* ColorModeName(se_color_mode mode)
{
    switch (mode)
    {
    case SE_COLOR_BANK_16:  return "16 (bank)";
    case SE_COLOR_LUT_16:   return "16 (LUT)";
    case SE_COLOR_BANK_64:  return "64 (bank)";
    case SE_COLOR_BANK_128: return "128 (bank)";
    case SE_COLOR_BANK_256: return "256 (bank)";
    case SE_COLOR_RGB555:   return "RGB555";
    default:                return "?";
    }
}

// Bytes this command's texture occupies in VDP1 VRAM. Mirrors the core's
// TextureByteSize (Core/src/Context.h) — bpp keyed by colour mode. Non-textured
// commands (clips, coords) have zero width/height and so return 0.
uint32_t TextureVramBytes(const se_command& c)
{
    const uint32_t pixels = static_cast<uint32_t>(c.width) * c.height;
    switch (c.color_mode)
    {
    case SE_COLOR_BANK_16:
    case SE_COLOR_LUT_16:   return pixels / 2;   // 4 bpp
    case SE_COLOR_RGB555:   return pixels * 2;   // 16 bpp
    default:                return pixels;       // 8 bpp bank modes
    }
}

const char* DrawModeName(se_draw_mode mode)
{
    switch (mode)
    {
    case SE_DRAW_NORMAL:     return "Normal";
    case SE_DRAW_MESH:       return "Mesh";
    case SE_DRAW_SHADOW:     return "Shadow";
    case SE_DRAW_HALF_LUM:   return "Half Luminance";
    case SE_DRAW_HALF_TRANS: return "Half Transparent";
    default:                 return "?";
    }
}

// Whether hover help is enabled (Settings > Tooltips). App mirrors mShowTooltips here each
// frame so the free-function panel helpers don't have to thread a bool through every call.
bool g_tooltipsEnabled = true;

// The script that rebuilds the patched emulator, as Integration/Mednafen/README.md names it per platform: messages
// that tell the user to rebuild name the one they can run.
#ifdef _WIN32
#define SE_UPDATE_SCRIPT "update.bat"
#else
#define SE_UPDATE_SCRIPT "./update.sh"
#endif

// What the Rewind menu item does and what it costs. Unconditional, not gated on the "hover help"
// preference: this is the only place the feature is explained, and it is the one setting with a
// cost worth stating.
const char* const kRewindHelp =
    "Lets you scrub back to an earlier frame, change memory, and press Play From Here (the "
    "bar-and-triangle button beside Play) to re-run the game from there with your change in "
    "effect. Play on its own carries on from the present.\n\n"
    "To do that the emulator has to save its entire state every frame, which costs frame "
    "rate. Turn this off if the game runs slowly; everything else keeps working, and you "
    "can still step back through recorded frames to look at them.";

// The executable as typed: surrounding spaces and quotes dropped, since "Copy as path" in Explorer
// puts the path in quotes.
std::string CleanDiffExe(const char* text)
{
    std::string s = text;
    const char* skip = " \t\"";
    const size_t first = s.find_first_not_of(skip);
    if (first == std::string::npos) return std::string();
    return s.substr(first, s.find_last_not_of(skip) - first + 1);
}

// A path that is not there. A bare program name (meld) is left to the OS to find on PATH.
bool DiffExeMissing(const std::string& exe)
{
    return exe.find_first_of("/\\") != std::string::npos && !PathExists(exe);
}

// Attach a hover explanation to the item just drawn, when tooltips are on. SetItemTooltip
// already gates on hover (with the standard delay), so this is the whole gesture.
void HoverHelp(const char* desc)
{
    if (g_tooltipsEnabled && desc && *desc) ImGui::SetItemTooltip("%s", desc);
}

// One "Label: value" row in the inspector; hovering the label explains the field (tooltips on).
void InspectorRow(const char* label, const char* desc, const char* fmt, ...)
{
    ImGui::TextDisabled("%s", label);
    HoverHelp(desc);
    ImGui::SameLine(160.0f);
    va_list args;
    va_start(args, fmt);
    ImGui::TextV(fmt, args);
    va_end(args);
}

}  // namespace

void App::Initialize()
{
    se_default_render_opts(&mRenderOpts);

#ifdef SE_ENABLE_LIVE
    mRecorder.Configure(mRecordSeconds * kFramesPerSecond);
    // Route edits made against a scrubbed frame into mEdits (per frame), so a rewind (Play from
    // here) can replay that frame's edits atop the restored savestate. Set before the first scrub Select,
    // whose data source latches SE_CAP_MEM_WRITE from this sink being present.
    mRecorder.SetEditSink(this, &App::OnScrubEdit);
#endif

    // Relocate ImGui's layout file into the per-user config dir so the dock layout
    // the user arranges is saved to a stable local setting, independent of the
    // working directory. The ImGui context already exists (the platform created it
    // before App::Initialize) and settings load lazily on the first NewFrame, so
    // pointing IniFilename here takes effect before anything is loaded or saved.
    // mIniPath must outlive the context — ImGui stores the pointer, not a copy.
    if (!Settings::EnsureConfigDir().empty())
    {
        mIniPath = Settings::LayoutFilePath();   // config-dir path assembly lives in Settings
        if (!mIniPath.empty()) ImGui::GetIO().IniFilename = mIniPath.c_str();
    }
    // The names, notes and function starts are files in the folder the app started in. Fixed here as an absolute path: the
    // Windows open dialogs change the process's current directory, and a relative name would follow them (A9-23).
    {
        char cwd[4096];
#ifdef _WIN32
        if (_getcwd(cwd, sizeof cwd)) SetWorkFolder(cwd);
#else
        if (::getcwd(cwd, sizeof cwd)) SetWorkFolder(cwd);
#endif
    }
    mAssemblyPanel.SetSaveErrorHandler([this](const std::string& why) { mLog.Error(why); });   // begins with its subject (A9-51)
    // Branch targets and absolute PC-relative operands in the assembler may be function names. Read at call time, so a
    // rename made after this line is seen.
    mAssemblyPanel.SetSymbolResolver([this](const std::string& name, uint32_t& addr, std::string& err)
                                     { return ResolveFunctionSymbol(mFunctionNames.Visible(), name, addr, err); });
    LoadSettings();                // panel visibility, data dir, emulator paths

    mWatchPanel.LoadSession();     // restore the session's watch list, if any
    {
        // A file that is there and was not usable is said once here; the panel holds its text and refuses to overwrite it.
        std::string err;
        if (!mStructPanel.LoadSession(&err)) mLog.Error("Structs: " + err);
    }
    {
        std::string err;
        if (!mAssemblyPanel.LoadComments(&err)) mLog.Error("Assembly comments: " + err);   // restore the session's assembly comments
        else if (mAssemblyPanel.SkippedCommentLines())
            mLog.Warn("assembly_comments.txt: " + std::to_string(mAssemblyPanel.SkippedCommentLines()) + " line(s) are not \"<hex-address> <note>\" (an address is eight hex digits, or 0x and up to eight) and were skipped (a line that begins with the letters a-f alone, like \"dead\", or with a number below 80000 without 0x, like \"2026\", may be an old unpadded address: write it as eight digits, e.g. 0000DEAD, or put a remark after a semicolon); they stay in the file");
    }
    {
        // A file that is there and was not read, or lines in it that were not entries, are said (A9-2, A9-4): the names
        // used to be missing with nothing to say why, and the next save wrote the file over without them.
        std::string err;
        if (!mFunctionNames.Load(&err)) mLog.Error("Function names: " + err);
        else if (mFunctionNames.SkippedLines())
            mLog.Warn("saturn_functions.txt: " + std::to_string(mFunctionNames.SkippedLines()) + " line(s) are not \"<hex-address> <name>\" (an address is eight hex digits, or 0x and up to eight) and were skipped (a line that begins with the letters a-f alone, like \"dead\", or with a number below 80000 without 0x, like \"2026\", may be an old unpadded address: write it as eight digits, e.g. 0000DEAD, or put a remark after a semicolon); they stay in the file (the first is line " +
                      std::to_string(mFunctionNames.FirstSkippedLine()) + ")");
        err.clear();
        mFunctionNames.Import(WorkFilePath("saturn_symbols.txt").c_str(), &err);  // merge a symbol map if present
        if (!err.empty()) mLog.Error("Symbol map: " + err);
        else if (mFunctionNames.SkippedLines())
            mLog.Warn("saturn_symbols.txt: " + std::to_string(mFunctionNames.SkippedLines()) + " line(s) are not \"<hex-address> <name>\" (an address is eight hex digits, or 0x and up to eight) and were skipped (a line that begins with the letters a-f alone, like \"dead\", or with a number below 80000 without 0x, like \"2026\", may be an old unpadded address: write it as eight digits, e.g. 0000DEAD, or put a remark after a semicolon); they stay in the file (the first is line " +
                      std::to_string(mFunctionNames.FirstSkippedLine()) + ")");
    }
#if SE_ENABLE_DECOMPILER
    {
        std::string err;
        if (!mFunctionBounds.Load(WorkFilePath(decomp::FunctionBounds::kDefaultFile), &err)) mLog.Error("Function starts: " + err);
        else if (mFunctionBounds.SkippedLines())
            mLog.Warn(std::string(decomp::FunctionBounds::kDefaultFile) + ": " + std::to_string(mFunctionBounds.SkippedLines()) +
                      " line(s) are not an address in memory or a comment and were skipped (a start is eight hex digits or 0x and up to eight: write it as eight digits, e.g. 00002026, and put a remark after the address or after a semicolon, not a number or a word in front of it); they stay in the file (the first is line " + std::to_string(mFunctionBounds.FirstSkippedLine()) + ")");
    }
    // The process's one engine thread (PLAN.md A4). It is optional: if it cannot be started (the OS
    // refuses the thread, memory runs out) the app opens without it and the panel says why, rather
    // than an exception ending Initialize. An unwritable config dir is reported by the panel as
    // "unavailable" on the first request instead.
    mDecompilerRunner = decomp::DecompilerRunner::Start(Settings::EnsureConfigDir(), mDecompilerUnavailable);
    if (!mDecompilerRunner) mLog.Error("Decompiler unavailable: " + mDecompilerUnavailable);
#endif
    mLog.Info("Saturn Explorer started");
}

// The names are saved whole or not at all (A9-3); a save that failed is said, once per attempt, where it used to vanish.
bool App::SaveFunctionNames()
{
    std::string err;
    if (mFunctionNames.Save(&err)) return true;
    mLog.Error(err);   // the store's text begins with its subject (A9-51)
    mFunctionNamesError = err;
    return false;
}

void App::Shutdown()
{
    // Stop and join any in-flight data search before tearing down.
    mSearchRunner.Stop();
#if SE_ENABLE_DECOMPILER
    // Cancel, join the engine thread and shut the engine down (PLAN.md A4), first and explicitly:
    // the worker reads only its own snapshot copies, so nothing below has to outlive it, but it
    // must be gone before static destruction -- not left to whenever App's members are destroyed.
    mDecompilerRunner.reset();
#endif
    // The window is closing and the Log goes with it (A9-46): a lock held by another instance is waited for up to 10 s instead of 3,
    // and a save still refused is said in a box (NoticeAtExit) before the window goes, not only in the Log.
    FileLock::SetClosing(true);
    // The user's own work first (notes, names, starts), then the settings and the watches: the 10 s are shared, and a stuck settings lock
    // must not spend them before the names are tried (A9-58).
    std::string lost;
    // The stores' texts end in "this session's changes are kept in memory only": true until now, and the box says they are lost (A9-61).
    auto addLost = [&lost](std::string text) {
        const size_t p = text.find("this session's changes");
        if (p != std::string::npos)
        {
            text.erase(p);
            while (!text.empty() && (text.back() == ' ' || text.back() == ';')) text.pop_back();
            if (text.size() > 4 && text.compare(text.size() - 4, 4, " and") == 0) text.erase(text.size() - 4);
        }
        lost += "\n  " + text;
    };
    {
        std::string err;
        if (!mAssemblyPanel.SaveComments(&err)) { mLog.Error(err); addLost(err); }
    }
    if (!SaveFunctionNames()) addLost(mFunctionNamesError);
#if SE_ENABLE_DECOMPILER
    {
        // The function starts are saved when they change; one whose save was refused (the lock, a full disk) is tried again here,
        // like the names and notes above (A9-43). Nothing is written when nothing is pending.
        std::string err;
        if (!mFunctionBounds.Save(WorkFilePath(decomp::FunctionBounds::kDefaultFile), &err))
        {
            mLog.Error(err);
            addLost(err);
        }
    }
#endif
    if (!SaveSettings()) addLost(mSettingsStatus);   // set by every failure, so it is this attempt's text (A9-61)
    {
        std::string err;
        if (!mWatchPanel.SaveSession(&err)) { mLog.Error(err); addLost(err); }   // A9-57
    }
    {
        // Only when there is something to lose: a file that failed to load stays as it is and is not a loss to announce at every exit.
        std::string err;
        if (mStructPanel.NeedsSave() && !mStructPanel.SaveSession(&err)) { mLog.Error(err); addLost(err); }
    }
    if (!lost.empty())
        NoticeAtExit("These changes were not saved:" + lost + "\n\nThe files were left as they were, and the Log panel closes with the window, so the changes are lost. "
                     "At exit all the saves share 10 seconds of waiting for another instance.");
    CloseData();
}

// Adding a panel here makes it save/restore AND appear in the Windows menu with no
// other edits. Order is the Windows-menu display order (settings keys are order-free).
const std::vector<App::PanelInfo>& App::PanelList()
{
    // The last field is the Windows-menu category (submenu) the panel is grouped under.
    static const std::vector<PanelInfo> kList = {
        {"vramMap",         "VRAM Map (VDP1)",    &Panels::vramMap,         "Graphics"},
        {"archiveExplorer", "Archive Explorer",   &Panels::archiveExplorer, "Files & Input"},
        {"searchRom",       "Search ROM / Files", &Panels::searchRom,       "Files & Input"},
        {"vdpOutput",       "VDP Output",         &Panels::vdpOutput,       "Graphics"},
        {"worldView",       "3D View",            &Panels::worldView,       "Graphics"},
        {"commandList",     "VDP1 Command List",  &Panels::commandList,     "Graphics"},
        {"vdp1Table",       "VDP1 Table",         &Panels::vdp1Table,       "Memory & Data"},
        {"vdp2Table",       "VDP2 Table",         &Panels::vdp2Table,       "Memory & Data"},
        {"registers",       "Registers",          &Panels::registers,       "Memory & Data"},
        {"colorRam",        "Color RAM",          &Panels::colorRam,        "Memory & Data"},
        {"textureViewer",   "Texture Viewer",     &Panels::textureViewer,   "Graphics"},
        {"paletteViewer",   "Palette Viewer",     &Panels::paletteViewer,   "Graphics"},
        {"references",      "References",         &Panels::references,      "Memory & Data"},
        {"selectedObject",  "Selected Object",    &Panels::selectedObject,  "Graphics"},
        {"watch",           "Watch",              &Panels::watch,           "Debugger"},
        {"structs",         "Structs",            &Panels::structs,         "Debugger"},
        {"assembly",        "SH-2 Assembly",      &Panels::assembly,        "Debugger"},
#if SE_ENABLE_DECOMPILER
        {"decompiler",      "SH-2 Pseudocode",    &Panels::decompiler,      "Debugger"},
#endif
        {"hexEditor",       "Memory",             &Panels::hexEditor,       "Memory & Data"},
        {"controller",      kControllerPanel,     &Panels::controller,      "Files & Input"},
        {"log",             "Log",                &Panels::log,             "Files & Input"},
        {"actions",         "Tracepoints",        &Panels::actions,         "Debugger"},
        {"callStack",       "Call Stack",         &Panels::callStack,       "Debugger"},
        {"breakpoints",     "Breakpoints",        &Panels::breakpoints,     "Debugger"},
        {"ramSearch",       "RAM Search",         &Panels::ramSearch,       "Debugger"},
        {"accessLog",       "Access Log",         &Panels::accessLog,       "Debugger"},
        {"profiler",        "Profiler",           &Panels::profiler,        "Debugger"},
        {"soundCpu",        "Sound CPU (68K)",    &Panels::soundCpu,        "Audio"},
        {"sound",           "Sound (SCSP)",       &Panels::sound,           "Audio"},
        {"discExplorer",    "Disc Explorer",      &Panels::discExplorer,    "Files & Input"},
        {"memoryCompare",   "Memory Compare",     &Panels::memoryCompare,   "Memory & Data"},
    };
    // The per-layer viewers are one table already (LayerPanelList), so their keys and
    // labels are taken from it rather than written out a second time here — a label that
    // drifted from the window title would silently break the dock layout.
    static const std::vector<PanelInfo> kAll = []
    {
        // Keyed by LayerId, not by position in LayerPanelList: indexing that table by
        // position would silently rebind every checkbox if it were ever reordered, and
        // read past the end if a layer were added.
        static bool Panels::* const kLayerFlag[kLayerCount] = {
            &Panels::layerNbg0, &Panels::layerNbg1, &Panels::layerNbg2,
            &Panels::layerNbg3, &Panels::layerRbg0, &Panels::layerVdp1 };
        std::vector<PanelInfo> all = kList;
        for (const LayerPanelDesc& layer : LayerPanelList())
            all.push_back({ layer.key, layer.title, kLayerFlag[layer.id], "Graphics" });
        return all;
    }();
    return kAll;
}

void App::LoadSettings()
{
    {
        std::string err;
        if (!mSettings.Load(&err)) mLog.Error("Settings: " + err);
    }
    mTheme.Load(mSettings);
    mLog.Load(mSettings);   // which hardware event sources are armed
    mTheme.ApplyPending();
    for (const PanelInfo& p : PanelList())
        mPanels.*(p.flag) = mSettings.GetBool("panels", p.key, mPanels.*(p.flag));
    mDataDir      = mSettings.Get("data", "dir", mDataDir);
    mLayerPanels.Load(mSettings);   // export folder + per-layer tile-grid toggles
    mShowTooltips = mSettings.GetBool("ui", "tooltips", true);
    mRewindEnabled = mSettings.GetBool("debug", "rewind", true);
    mDiffExe  = mSettings.Get("diff", "exe", "");
    mDiffArgs = mSettings.Get("diff", "args", kDefaultDiffArgs);
    // Frames handed to the diff tool by earlier runs. Only the old ones: the tool outlives this program on
    // purpose, so a restart must not delete the folders of a comparison still open in it.
    PurgeDiffFolders(Settings::ConfigSubDir("diff", false), static_cast<uint64_t>(std::time(nullptr)),
                     kDiffKeepSeconds);
    mCallStackSplit = mSettings.GetFloat("callstack", "split", 0.0f);
#if SE_ENABLE_DECOMPILER
    mDecompilerPanel.SetAutoRefresh(mSettings.GetBool("decompiler", "autorefresh", false));
    if (!mDecompilerPanel.SetVolatileMemory(mSettings.Get("decompiler", "volatile", "")))
    {
        mLog.Error("settings.ini [decompiler] volatile does not parse; no volatile memory set");
        mDecompilerPanel.KeepUnparsedVolatileMemory(mSettings.Get("decompiler", "volatile", ""));   // saved back as it is
    }
    mBiosPath = mSettings.Get("decompiler", "bios", "");
    mBiosImage.reset();
    if (!mBiosPath.empty()) LoadBiosImage(mBiosPath);
#endif
    LoadSearchOptions();
    // Launch Session: emulator specs (exe from the installer's [emulators]), selection,
    // recent ROMs, and the set-data-dir coupling.
    mLauncher.Load(mSettings);
    mOpenBundledNotice = mLauncher.UsesBundledMednafen() && mSettings.Get("notice", "bundledmednafen", "") != "1";
    RefreshLaunchValidation();
    mController.Load(mSettings);
#ifdef SE_ENABLE_LIVE
    int savedSeconds = mRecordSeconds;
    std::sscanf(mSettings.Get("recording", "maximumseconds", "5").c_str(), "%d", &savedSeconds);
    mRecordSeconds = std::max(5, std::min(kMaxRecordSeconds, savedSeconds));
    mRecorder.Configure(mRecordSeconds * kFramesPerSecond);
#endif
}

bool App::SaveSettings(bool wait)
{
    for (const PanelInfo& p : PanelList())
        mSettings.SetBool("panels", p.key, mPanels.*(p.flag));
    mSettings.Set("data", "dir", mDataDir);
    mTheme.Store(mSettings);
    mLog.Store(mSettings);
    mSettings.SetBool("ui", "tooltips", mShowTooltips);
    mSettings.SetBool("debug", "rewind", mRewindEnabled);
    mSettings.Set("diff", "exe", mDiffExe);
    mSettings.Set("diff", "args", mDiffArgs);
    mSettings.SetFloat("callstack", "split", mCallStackSplit);
#if SE_ENABLE_DECOMPILER
    mSettings.SetBool("decompiler", "autorefresh", mDecompilerPanel.AutoRefresh());
    mSettings.Set("decompiler", "volatile", mDecompilerPanel.VolatileMemory());
    mSettings.Set("decompiler", "bios", mBiosPath);
#endif
    mLayerPanels.Save(mSettings);
    SaveSearchOptions();
    // Launch Session: emulator overrides (exe/args/workdir), selection, recent ROMs,
    // and the coupling. Exe paths live under [emulators]; the installer read-modify-writes
    // that section, so a rebuild refreshes the path without disturbing the rest.
    mLauncher.Save(mSettings);
    mController.Save(mSettings);
#ifdef SE_ENABLE_LIVE
    mSettings.Set("recording", "maximumseconds", std::to_string(mRecordSeconds));
#endif
    std::string error;
    if (mSettings.Save(&error, wait))
    {
        mSettingsDirty = false;
        if (mSettingsSaveFailed && mOperationError && mOperationStatus == mSettingsStatus)
        {
            mOperationStatus.clear();   // the retry saved it: the line that said otherwise is stale (A9-52)
            mOperationError = false;
        }
        mSettingsSaveFailed = false;
        return true;
    }
    // Keep the changes pending and try again shortly -- the previous file is still intact -- but say so
    // once, not every attempt.
    mSettingsDirty = true;
    mSettingsRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(wait ? 5 : 2);   // the frame's try takes no wait, so it tries again sooner
    const std::string text = error.rfind("Settings: ", 0) == 0 ? error : "Settings: not saved, " + error;   // A9-51, A9-60: the subject once
    // Every failure sets mSettingsStatus: the exit notice must show this attempt's text, not the first one's (A9-61). The status line
    // follows it while it still shows the settings' text.
    const bool lineShowsIt = mSettingsSaveFailed && mOperationError && mOperationStatus == mSettingsStatus;
    mSettingsStatus = text;
    if (lineShowsIt) mOperationStatus = text;
    if (!mSettingsSaveFailed)
    {
        mSettingsSaveFailed = true;
        mOperationStatus = text;
        mOperationError = true;
        mLog.Error(mOperationStatus);
    }
    return false;
}

// "Search Options..." persistence: compression type + the file/folder list (joined with
// '|', which practically never appears in a path).
void App::LoadSearchOptions()
{
    mSearchOptions.compression =
        mSettings.Get("search", "compression", "0") == "1" ? SearchCompression::Prs
                                                           : SearchCompression::None;
    mSearchOptions.paths.clear();
    const std::string joined = mSettings.Get("search", "paths", "");
    size_t start = 0;
    while (start <= joined.size())
    {
        const size_t bar = joined.find('|', start);
        const std::string p =
            bar == std::string::npos ? joined.substr(start) : joined.substr(start, bar - start);
        if (!p.empty())
        {
            mSearchOptions.paths.push_back(p);
        }
        if (bar == std::string::npos)
        {
            break;
        }
        start = bar + 1;
    }
}

void App::SaveSearchOptions()
{
    mSettings.Set("search", "compression",
                  mSearchOptions.compression == SearchCompression::Prs ? "1" : "0");
    std::string joined;
    for (size_t i = 0; i < mSearchOptions.paths.size(); ++i)
    {
        if (i)
        {
            joined += '|';
        }
        joined += mSearchOptions.paths[i];
    }
    mSettings.Set("search", "paths", joined);
}

// What a debugging session accumulates that means nothing against another game: RAM-search hits
// and their comparison baseline, access-log rows (keyed by PC, so a new game's hit would merge
// into the old row), and tracepoint hit counts. Retained tracepoints are re-sent to whatever
// emulator attaches next, so the sync generation is forced stale too.
void App::ResetSessionDebugState()
{
    mRamSearchRunner.Stop();   // a scan in flight belongs to the game being left
    mRamSearch.Reset();
    mRamSearchStatus.clear();
    mAccessLog.Clear();
    mAccessSelected = -1;
    mLastTpGeneration = mActions.Generation() - 1;
    mActions.ResetCounts();
#if SE_ENABLE_DECOMPILER
    // A new session: bump the runner's epoch -- never a join; a decompilation still running is
    // cancelled and its answer dropped -- and forget what the panel held for the old one.
    if (mDecompilerRunner) mDecompilerRunner->InvalidateSession();
    mDecompilerPanel.ResetSession();
    ++mScrubTimeline;
#endif
}

void App::CloseData(bool cancelAutoConnect)
{
    ++mSourceSerial;
    mProfiler.Clear();       // another source's frames and pools are not this one's
    mRawPcFolder.Clear();
    mPoolTracker.Reset();
    ResetCompareSession();   // whatever is loaded next is a different run: nothing marked carries over
    if (mbLiveSource && mContext)
    {
        mController.ClearAll();
        SendInput(0);
    }
#ifdef SE_ENABLE_LIVE
    mbRecording = false;
#endif
    if (cancelAutoConnect)
    {
        mbAutoConnectLive = false;
    }
#ifdef SE_ENABLE_LIVE
    if (mScrubContext)
    {
        se_destroy(mScrubContext);
        mScrubContext = nullptr;
    }
    mbScrubbing = false;
    mScrubIndex = -1;
    mScrubShownIndex = -1;
    mScrubShownFrame = 0;
    mScrubTargetFrame = 0;
    mRecorder.Clear();
    mStateSlots.Reset();         // its cached savestate is the previous game's
    ClearAllEdits();
    // The next source gets its own driver with its own counter starting at zero, so this
    // must start over too or its first attach would look like a replacement.
    mLiveConnGeneration = 0;
#endif
    // Destroying the context closes the data source. For a live source that also
    // releases any pause the debugger applied — the LiveDriver resumes the emulator
    // on close (race-free, from its own poll thread) so Yabause is never left paused
    // after a disconnect, a load of another source, or app shutdown.
    if (mContext)
    {
        se_destroy(mContext);
        mContext = nullptr;
    }
    // The context owned the data source and has freed its state; the copy kept here still points
    // at it, and the live driver's accessors trust any data source they produced. Forget it, and
    // the slot list read from it, or the top bar keeps calling into freed memory after Disconnect
    // (a hang on a held-looking lock in an MSVC Debug heap, an access violation in Release).
    mDataSource = se_data_source{};
#ifdef SE_ENABLE_LIVE
    mEmuSlotCount = 0;
#endif
    mFrameKey.Invalidate();
    mMemBackend.NoteSourceChanged();   // a new source reusing this address is still a new source
    mRestoreOutstanding = 0;
    mBlockEpochFloor = 0;
    mRestoreTimedOut = mRestoreUnconfirmable = false;
    mbHasData = false;
    mbLiveSource = false;
    mbPaused = false;
    mSource = SourceState{};
    mCallStack.ClearAll();       // stale stack; a new source rebuilds it
    CallStackCleared();
    mCallStackDirty = true;
    mSelectedCommand = -1;
    mSelection.clear();
    mCramPaletteCount = 0;
    mNavigateToCramPalette = false;
    ResetSessionDebugState();
    // The frame texture is freed lazily (on next size change) or with the
    // platform's device at shutdown; mark it stale so a new dump recreates it.
    mFrameWidth = 0;
    mFrameHeight = 0;
}

namespace
{
// Wrap interleaved 16-bit PCM in a canonical 44-byte-header WAV (all fields little-endian,
// so PushU16/PushU32 apply directly; PCM samples are written LE regardless of host order).
std::vector<uint8_t> BuildWav(const int16_t* pcm, size_t frames, int sampleRate, int channels)
{
    std::vector<uint8_t> w;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * 2);
    const uint32_t dataBytes = static_cast<uint32_t>(frames * static_cast<size_t>(blockAlign));
    w.reserve(44u + dataBytes);   // 44-byte header + PCM payload, no reallocation
    auto tag = [&](const char* s) { w.insert(w.end(), s, s + 4); };
    tag("RIFF"); PushU32(w, 36u + dataBytes); tag("WAVE");
    tag("fmt "); PushU32(w, 16u);
    PushU16(w, 1u);                                   // PCM
    PushU16(w, static_cast<uint16_t>(channels));
    PushU32(w, static_cast<uint32_t>(sampleRate));
    PushU32(w, static_cast<uint32_t>(sampleRate) * blockAlign);   // byte rate
    PushU16(w, blockAlign);
    PushU16(w, 16u);                                  // bits per sample
    tag("data"); PushU32(w, dataBytes);
    for (size_t i = 0; i < frames * static_cast<size_t>(channels); ++i)
        PushU16(w, static_cast<uint16_t>(pcm[i]));
    return w;
}

// Which side an SCSP DIPAN/EFPAN register leans to. Bit 4 attenuates the RIGHT channel
// (SDL_PAN_ToVolume, and outlr[0]/[1] are L/R), so a set bit means louder on the LEFT.
// Single source of the convention for every Sound-panel pan cell.
char PanSide(uint8_t pan) { return (pan & 0x10) ? 'L' : 'R'; }

// Fit a w×h image into 'avail' preserving aspect (scale by the tighter axis, with a
// >0 guard) and center it in both axes; returns the top-left draw origin (relative to
// the current cursor) and writes the chosen scale. Shared by the image panels that
// letterbox — VDP Output and the Texture Viewer.
ImVec2 AspectFit(const ImVec2& avail, int w, int h, float& outScale)
{
    float scale = 1.0f;
    if (w > 0 && h > 0)
    {
        const float sx = avail.x / static_cast<float>(w);
        const float sy = avail.y / static_cast<float>(h);
        scale = sx < sy ? sx : sy;
        if (scale <= 0.0f) scale = 1.0f;
    }
    outScale = scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    return ImVec2(origin.x + (avail.x - w * scale) * 0.5f,
                  origin.y + (avail.y - h * scale) * 0.5f);
}
}  // namespace

// Snapshot every region the current source exposes and pack it into one
// self-describing ".sedump": an 8-byte magic, a section table, then the raw bytes
// (VRAM/CRAM/work-RAM big-endian as the Saturn stores them; registers as a
// hardware-offset big-endian image). The section table names each region and gives
// its Saturn bus address + size + file offset, so a region is trivial to carve out.
// Called by everything that writes the displayed frame to a file. The output has to come from
// the context the scrub swap selected, which happens well after commands are dispatched -- so
// being called during dispatch means someone has wired a save back to where the command
// arrives and it is now silently exporting the live frame while a past one is on screen.
// Reported rather than refused: a loud wrong answer beats a feature that quietly stops.
void App::WarnIfNotFromDisplayedSnapshot(const char* what)
{
    if (!mDispatchingCommands) return;
    char msg[192];
    std::snprintf(msg, sizeof(msg),
                  "BUG: %s ran during command dispatch, before the displayed frame was "
                  "selected. It must be queued and run after the scrub swap.", what);
    mOperationStatus = msg;
    mOperationError = true;
    mLog.Error(msg);
}

// One place that turns a SaveOutcome into what the user sees, so every save in the app says
// the same three things -- and so "cancelled" never reads as a failure. 'what' names the
// artifact ("saturn_frame_42.sedump", "the screenshot"). With 'platform', a successful save names
// the path the user actually chose in the dialog instead: 'what' is only the suggested name.
bool App::ReportSave(SaveOutcome outcome, const std::string& what, const IPlatform* platform)
{
    switch (outcome)
    {
    case SaveOutcome::Saved:
    {
        const std::string path = platform ? platform->LastSavedPath() : std::string();
        mOperationStatus = "Saved " + (path.empty() ? what : path) + ".";
    }
        mOperationError = false;
        mLog.Info(mOperationStatus);
        return true;
    case SaveOutcome::Cancelled:
        // Not an error: nothing was written because nothing was asked for any more.
        mOperationStatus = "Save cancelled; " + what + " was not written.";
        mOperationError = false;
        mLog.Info(mOperationStatus);
        return false;
    case SaveOutcome::Failed:
    default:
        mOperationStatus = "Could not write " + what + ". Nothing was saved.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return false;
    }
}

void App::DumpMemory(IPlatform& platform)
{
    WarnIfNotFromDisplayedSnapshot("Dump Memory");
    if (!mbHasData || !mContext)
    {
        // Reachable: the dump is queued during command handling and run later in the frame,
        // so a Close Source queued alongside it lands first and there is nothing left to read.
        mOperationStatus = "No data is loaded, so there was nothing to dump.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return;
    }

    struct Section { char name[16]; uint32_t address; std::vector<uint8_t> bytes; };
    std::vector<Section> sections;
    auto push = [&](const char* name, uint32_t addr, std::vector<uint8_t> bytes) {
        Section s{};
        std::strncpy(s.name, name, sizeof(s.name) - 1);
        s.address = addr;
        s.bytes = std::move(bytes);
        sections.push_back(std::move(s));
    };

    // Bulk memory regions, in canonical order. Bus addresses are informational
    // (for the section table); sizes come from the shared SaturnRegions constants.
    struct RegionDesc { se_vram_kind kind; const char* name; uint32_t addr; uint32_t size; };
    static const RegionDesc kRegions[] = {
        { SE_VRAM_KIND_VDP1_VRAM, "VDP1_VRAM", 0x25C00000u, kVdp1VramSize },
        { SE_VRAM_KIND_VDP2_VRAM, "VDP2_VRAM", 0x25E00000u, kVdp2VramSize },
        { SE_VRAM_KIND_CRAM,      "CRAM",      0x25F00000u, kCramSize },
        { SE_VRAM_KIND_WRAM_LOW,  "WRAM_LOW",  0x00200000u, kWramSize },
        { SE_VRAM_KIND_WRAM_HIGH, "WRAM_HIGH", 0x06000000u, kWramSize },
        { SE_VRAM_KIND_VDP1_FB,   "VDP1_FB",   0x25C80000u, kVdp1FbSize },
    };
    for (const RegionDesc& d : kRegions)
    {
        std::vector<uint8_t> b(d.size);
        const size_t got = se_read_vram(mContext, d.kind, 0, b.data(), d.size);
        if (got == 0) continue;   // region not provided by this source
        b.resize(got);
        push(d.name, d.addr, std::move(b));
    }

    // Register images, packed big-endian like VRAM.
    auto readRegs = [&](uint32_t byteLen, uint16_t (*get)(se_context*, uint32_t)) {
        std::vector<uint8_t> b(byteLen);
        for (uint32_t o = 0; o < byteLen; o += 2)
        {
            const uint16_t v = get(mContext, o);
            b[o]     = static_cast<uint8_t>(v >> 8);
            b[o + 1] = static_cast<uint8_t>(v & 0xFF);
        }
        return b;
    };
    if (se_has_vdp1_registers(mContext)) push("VDP1_REGS", 0x25D00000u, readRegs(kVdp1RegBytes, se_get_vdp1_register));
    if (se_has_vdp2_registers(mContext)) push("VDP2_REGS", 0x25F80000u, readRegs(kVdp2RegBytes, se_get_vdp2_register));

    if (sections.empty())
    {
        mOperationStatus = "This source provided no memory regions to dump.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return;
    }

    // Header: magic(8) + version(u32) + count(u32); then per section a 32-byte
    // entry: name[16] + address(u32) + size(u32) + offset(u32) + pad(u32).
    const uint32_t count = static_cast<uint32_t>(sections.size());
    const uint32_t headerBytes = 8 + 4 + 4 + count * 32u;
    uint32_t total = headerBytes;
    for (const Section& s : sections) total += static_cast<uint32_t>(s.bytes.size());

    std::vector<uint8_t> out;
    out.reserve(total);
    const char magic[8] = { 'S', 'E', 'M', 'D', 'U', 'M', 'P', '1' };
    out.insert(out.end(), magic, magic + 8);
    PushU32(out, 1u);       // version
    PushU32(out, count);

    uint32_t offset = headerBytes;
    for (const Section& s : sections)
    {
        out.insert(out.end(), s.name, s.name + 16);
        PushU32(out, s.address);
        PushU32(out, static_cast<uint32_t>(s.bytes.size()));
        PushU32(out, offset);
        PushU32(out, 0u);   // pad
        offset += static_cast<uint32_t>(s.bytes.size());
    }
    for (const Section& s : sections)
    {
        out.insert(out.end(), s.bytes.begin(), s.bytes.end());
    }

    char name[64];
    std::snprintf(name, sizeof(name), "saturn_frame_%llu.sedump",
                  static_cast<unsigned long long>(se_frame_number(mContext)));
    ReportSave(platform.SaveFile(name, out.data(), out.size()), name, &platform);
}

// Data > Dump Textures. The work itself is the layer viewer's export (LayerExport.cpp), so the
// menu and the panel button write the same files into the same folder -- for VDP1 that is every
// sprite on screen as its own BMP, for a VDP2 screen its tileset plus the tile-index CSV.
//
// Only queued here, never run here. Toolbar and menu commands are executed near the top of
// BuildUI, before the scrub swap picks the context the panels will show, so exporting on the
// spot would write the live frame while the user is looking at a past one. LayerPanels::Draw
// runs the request against the frame it draws, the same way a screenshot waits for the
// displayed context (see mScreenshotRequested).
void App::RequestTextureDump(int layer)
{
    if (layer < 0 || layer >= kLayerCount)
    {
        return;   // a stale menu id; the decoder bounds the range, so this is belt-and-braces
    }
    mLayerPanels.RequestExport(static_cast<LayerId>(layer));
}

// Snapshot what a dump needs and start the job. Everything is taken here, once, so a dump is a
// consistent picture of one moment even though the writing spans several frames -- and so the
// job holds no se_context*, which matters because the source can be closed while it runs.
//
// "One moment" means the frame on screen. This is reached from the options dialog, which
// DrawDumpSh2Modal draws after the scrub swap, so mContext is the displayed context and
// mMemBackend -- which holds se_context** rather than a context -- follows it. The guard below
// is what notices if that ever stops being true.
void App::BeginDumpSh2()
{
    WarnIfNotFromDisplayedSnapshot("Dump SH-2");
    if (!mbHasData || !mContext)
    {
        mOperationStatus = "No data is loaded, so there was nothing to dump.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return;
    }

    Sh2DumpInput in;
    in.opt = mDumpSh2Options;
    in.cpu = mDumpSh2Cpu;
    in.haveRegs = se_get_sh2_regs(mContext, mDumpSh2Cpu, &in.regs) == SE_OK;
    in.userComments = mAssemblyPanel.UserComments();
    // An unselected region is still read when generated comments are on, because one resolves
    // literal-pool loads from any region -- but only then. Each region is a megabyte, read and
    // copied twice on the way in, so reading one nothing can consult is a hitch in the frame the
    // user clicked Dump for no gain.
    // (ReadRegionBytes, not one big request: a single read is capped at 64 KiB.)
    const bool poolsNeeded = in.opt.comments && in.opt.autoComments && in.haveRegs;
    for (size_t i = 0; i < kSh2DumpRegionCount; ++i)
        if (in.opt.regions[i] || poolsNeeded)
            ReadRegionBytes(mMemBackend, Sh2DumpRegionAt(i).base, Sh2DumpRegionAt(i).size,
                            in.memory[i]);

    char name[64];
    std::snprintf(name, sizeof(name), "saturn_sh2_%s_frame_%llu.txt", mDumpSh2Cpu ? "slave" : "master",
                  static_cast<unsigned long long>(se_frame_number(mContext)));
    mDumpSh2FileName = name;
    mDumpSh2Job.reset(new Sh2DumpJob(std::move(in)));
    mOpenDumpSh2Progress = true;
}

void App::DrawDumpSh2Modal(IPlatform& platform)
{
    static const char* const kOptionsTitle = "Dump SH-2";
    static const char* const kProgressTitle = "Writing SH-2 dump";

    if (mOpenDumpSh2Modal)
    {
        mOpenDumpSh2Modal = false;
        mDumpSh2Cpu = mAssemblyPanel.Cpu();   // default to the CPU the panel is showing
        // Which regions this source can actually read, for the checkbox state and the estimate.
        // Cosmetic and allowed to go stale while the dialog is open: what actually gets written
        // is decided by the read in BeginDumpSh2.
        for (size_t i = 0; i < kSh2DumpRegionCount; ++i)
            mDumpSh2Available[i] = mbHasData && IsReadableAddress(&mMemBackend, Sh2DumpRegionAt(i).base);
        ImGui::OpenPopup(kOptionsTitle);
    }

    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kOptionsTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        Sh2DumpOptions& o = mDumpSh2Options;
        ImGui::TextWrapped("Write the SH-2 disassembly to a text file, one instruction per line, "
                           "as the SH-2 Assembly panel shows it.");
        ImGui::Spacing();

        ImGui::TextUnformatted("Include");
        ImGui::Checkbox("Memory addresses", &o.addresses);
        ImGui::SetItemTooltip("The address of each instruction, e.g. 06005210.");
        ImGui::Checkbox("Bytes", &o.bytes);
        ImGui::SetItemTooltip("The instruction's raw 16-bit word, e.g. D108.");
        ImGui::Checkbox("Op codes", &o.opcodes);
        ImGui::SetItemTooltip("The decoded instruction: mnemonic and operands, e.g. mov.l @(0x06005234),r1.");
        ImGui::Checkbox("Comments", &o.comments);
        ImGui::SetItemTooltip("Your own notes from the Assembly panel, and the generated comment "
                              "next to instructions you have not annotated.");

        // The generated comments read registers (what r2 holds, where a branch lands), so they need
        // a CPU's register file and are only as meaningful as that CPU's state at this moment.
        const bool haveRegs = [&]
        {
            se_sh2_regs r = {};
            return mbHasData && se_get_sh2_regs(mContext, mDumpSh2Cpu, &r) == SE_OK;
        }();
        ImGui::Indent();
        ImGui::BeginDisabled(!o.comments || !haveRegs);
        ImGui::Checkbox("Generated comments", &o.autoComments);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(haveRegs
            ? "The panel's grey comments (\"r2 = 0x0\", \"if T set -> loc_...\"). Some resolve "
              "registers, so they describe this CPU's state right now.\nOff: only your own notes."
            : "This source has no registers for that CPU, so only your own notes can be written.");
        ImGui::Unindent();
        if (o.comments)
        {
            ImGui::SetNextItemWidth(130.0f);
            const char* const kCpus[] = { "Master SH-2", "Slave SH-2" };
            ImGui::Combo("Comments from", &mDumpSh2Cpu, kCpus, 2);
            ImGui::SetItemTooltip("Which SH-2's registers the generated comments are resolved against.");
        }

        ImGui::Spacing();
        ImGui::TextUnformatted("Memory");
        for (size_t i = 0; i < kSh2DumpRegionCount; ++i)
        {
            const Sh2DumpRegion& r = Sh2DumpRegionAt(i);
            char label[96];
            std::snprintf(label, sizeof(label), "%s   %08X-%08X", r.label,
                          r.base, r.base + r.size - 1u);
            ImGui::BeginDisabled(!mDumpSh2Available[i]);
            ImGui::Checkbox(label, &o.regions[i]);
            ImGui::EndDisabled();
            if (!mDumpSh2Available[i])
                ImGui::SetItemTooltip("This source does not provide that memory.");
        }

        ImGui::Spacing();
        ImGui::Separator();
        const uint64_t rows = Sh2DumpJob::EstimateInstructions(o, mDumpSh2Available);
        const bool valid = o.Valid() && rows > 0;
        if (valid)
            ImGui::TextDisabled("%llu instructions, roughly %llu MB of text",
                                static_cast<unsigned long long>(rows),
                                static_cast<unsigned long long>(Sh2DumpJob::EstimateBytes(o, rows) >> 20));
        else
            ImGui::TextDisabled("Pick at least one column and one memory region.");

        ImGui::BeginDisabled(!valid);
        if (ImGui::Button("Dump...", ImVec2(110, 0)))
        {
            // The selection is NOT filtered against the probe here. It used to be, which edited
            // the user's remembered checkboxes from a transient fact about one source -- open a
            // source without HWRAM and that box stayed off afterwards -- and it hid the case the
            // job is built to report: a selected region whose bytes do not come through is named
            // in the dump's header as skipped. Availability is a property of the read, and the
            // read reports it.
            BeginDumpSh2();
            ImGui::CloseCurrentPopup();   // the progress modal opens next frame, from outside this popup
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // The work is stepped HERE, not inside the progress popup below, and the distinction
    // matters: a popup that loses its slot (another OpenPopup at the same level -- several
    // modals are drawn right after this one) would stop a job that is holding ~50 MB of text
    // and never finish it. Driven from the frame instead, a displaced popup costs the progress
    // bar and nothing else. Safe from anywhere in the frame because the job owns its snapshot
    // and holds no se_context.
    //
    // A slice a frame keeps the window responsive; 20000 rows is a few milliseconds, so a full
    // dump takes about a second.
    if (mDumpSh2Job && mDumpSh2Job->Step(20000))
    {
        const std::string text = mDumpSh2Job->TakeText();
        const std::string name = mDumpSh2FileName;
        mDumpSh2Job.reset();
        // A dump is a second of work, so staying silent about where it went -- or about its not
        // going anywhere -- is the worst of the save paths to leave unreported. ReportSave also
        // keeps "cancelled at the file dialog" from reading as a failure.
        ReportSave(platform.SaveFile(name.c_str(), text.data(), text.size()), name, &platform);
    }

    // Opened once when the job starts, from outside the options popup: a popup opened from
    // within another is its child and goes with it when that one closes.
    if (mOpenDumpSh2Progress)
    {
        mOpenDumpSh2Progress = false;
        ImGui::OpenPopup(kProgressTitle);
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kProgressTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        // Draw-only. The job finishing above is what closes this, which is also what happens
        // when it was cancelled or never started.
        if (!mDumpSh2Job)
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            ImGui::Text("Writing %s", mDumpSh2FileName.c_str());
            ImGui::ProgressBar(mDumpSh2Job->Progress(), ImVec2(360, 0));
            if (ImGui::Button("Cancel", ImVec2(90, 0)))
            {
                // Dropped before any file is opened, so there is nothing written to clean up.
                mDumpSh2Job.reset();
                ImGui::CloseCurrentPopup();
                mOperationStatus = "SH-2 dump cancelled; nothing was written.";
                mOperationError = false;
                mLog.Info(mOperationStatus);
            }
        }
        ImGui::EndPopup();
    }
}

void App::SelectCommand(int command, bool additive)
{
    if (command < 0)
    {
        return;
    }
    if (additive)
    {
        // Toggle this command in/out of the multi-selection.
        auto it = std::find(mSelection.begin(), mSelection.end(), command);
        if (it != mSelection.end())
        {
            mSelection.erase(it);
            if (mSelectedCommand == command)
            {
                mSelectedCommand = mSelection.empty() ? -1 : mSelection.back();
            }
        }
        else
        {
            mSelection.push_back(command);
            mSelectedCommand = command;   // newest becomes primary
        }
    }
    else
    {
        mSelection.assign(1, command);
        mSelectedCommand = command;
    }
}

bool App::IsSelected(int command) const
{
    return command >= 0 &&
           std::find(mSelection.begin(), mSelection.end(), command) != mSelection.end();
}

// A selection arriving from a panel that is neither index table (the 2D/3D views or the
// VRAM Map) should scroll into view in BOTH the Command List and the VDP1 Table. The two
// index tables themselves only cross-reveal the *other* one (see DrawCommandList /
// DrawVdp1Table) so a click doesn't yank the panel the user is scrolling under the cursor.
void App::RevealSelectionInTables()
{
    mScrollCommandListToSelection = true;
    mScrollVdp1TableToSelection = true;
}

void App::RenderFrameToTexture(IPlatform& platform)
{
    if (!mbHasData)
    {
        return;
    }
    // A static dump, a paused game and a halted breakpoint present the same snapshot every UI
    // frame; drawing it again would repeat the compositor pass and the texture upload for the
    // same pixels. The key says when the image can differ: the context's derive serial moves
    // on every capture and every in-place edit, and the options are the other input.
    if (mFrameTexture != 0 && mFrameKey.Matches(mContext, mRenderOpts))
    {
        return;
    }
    mFrameKey.Invalidate();

    se_image img = {};
    size_t needed = 0;
    if (se_render_frame(mContext, &mRenderOpts, &img, &needed) != SE_OK)
    {
        return;
    }
    const int w = static_cast<int>(img.width);
    const int h = static_cast<int>(img.height);
    if (w <= 0 || h <= 0)
    {
        return;
    }

    mFrameTexture = EnsureTexture(platform, mFrameTexture, mFrameWidth, mFrameHeight, w, h);
    mFrameBuffer.resize(needed);
    img.pixels = mFrameBuffer.data();
    img.capacity = mFrameBuffer.size();
    if (se_render_frame(mContext, &mRenderOpts, &img, &needed) == SE_OK && mFrameTexture != 0)
    {
        platform.UpdateTexture(mFrameTexture, mFrameBuffer.data(), w, h);
        mFrameKey.Set(mContext, mRenderOpts);
    }
}

// Finish opening: create the context around an already-opened data source.
static bool CreateContextFromSource(se_data_source& dataSource, se_context** ctxOut)
{
    se_config config;
    config.abi_version = SE_ABI_VERSION;
    config.reserved = 0;

    se_context* ctx = se_create(&dataSource, &config);
    if (!ctx)
    {
        if (dataSource.close)
        {
            dataSource.close(dataSource.user);
        }
        return false;
    }
    // Snapshot + parse + build geometry once, here. The current drivers are
    // static (savestate / dump), so there's no need to re-run it every frame.
    // A future live driver would re-call se_begin_frame per frame instead.
    se_begin_frame(ctx);
    *ctxOut = ctx;
    return true;
}

bool App::OpenFullDump(const char* path, uint32_t baseAddress)
{
    se_data_source dataSource = {};
    if (se_savestate_open_full_dump(path, baseAddress, &dataSource) != 0)
    {
        return false;
    }
    se_context* context = nullptr;
    if (!CreateContextFromSource(dataSource, &context))
    {
        return false;
    }
    CloseData();
    mContext = context;
    mDataSource = dataSource;
    mbHasData = true;
    mSource.type = SourceType::Dump;
    mSource.label = path ? PathBasename(path) : "Raw memory dump";
    mSource.path = path ? path : "";
    mOperationStatus = "Loaded " + mSource.label + ".";
    mOperationError = false;
    mLog.Info("Loaded raw memory dump: " + mSource.path);
    return true;
}

bool App::OpenSavestate(const char* path)
{
    se_data_source dataSource = {};
    // Generic entry: dispatches by file magic to the right emulator's parser.
    if (se_savestate_open(path, &dataSource) != 0)
    {
        // Say why (A12-25): a path that did not open used to fail with no line in the Log, so a command-line savestate
        // looked ignored. The probe tells "cannot be opened" (with the system's reason) from "opened but not a savestate".
        std::string reason;
        errno = 0;
        if (std::FILE* probe = path ? se::OpenFile(path, "rb") : nullptr) { std::fclose(probe); reason = "not a savestate this build reads, or too large"; }
        else reason = errno != 0 ? std::strerror(errno) : "cannot be opened";
        mLog.Error(std::string("Could not open savestate ") + (path ? path : "") + ": " + reason);
        return false;
    }
    se_context* context = nullptr;
    if (!CreateContextFromSource(dataSource, &context))
    {
        mLog.Error(std::string("Could not use savestate ") + (path ? path : "") + ": the data could not be set up");
        return false;
    }
    CloseData();
    mContext = context;
    mDataSource = dataSource;
    mbHasData = true;
    mSource.type = SourceType::Dump;
    mSource.label = path ? PathBasename(path) : "Savestate";
    mSource.path = path ? path : "";
    mOperationStatus = "Loaded " + mSource.label + ".";
    mOperationError = false;
    mLog.Info(std::string("Loaded savestate: ") + (path ? path : ""));
    return true;
}

bool App::OpenLive(const char* endpoint)
{
#ifdef SE_ENABLE_LIVE
    se_data_source dataSource = {};
    if (se_live_open(endpoint, &dataSource) != SE_OK)
    {
        return false;
    }
    return AttachLiveSource(dataSource, endpoint);
#else
    (void)endpoint;
    return false;
#endif
}

#ifdef SE_ENABLE_LIVE
// Everything after the driver has connected: build the context around it and make it the
// current source. Takes ownership of 'dataSource': CreateContextFromSource closes it when it
// cannot build a context, and the context owns it otherwise.
bool App::AttachLiveSource(se_data_source& dataSource, const char* endpoint)
{
    se_context* context = nullptr;
    if (!CreateContextFromSource(dataSource, &context))   // closes the source itself on failure
    {
        return false;
    }
    CloseData(false);
    mContext = context;
    mDataSource = dataSource;
    mbHasData = true;
    mbLiveSource = true;   // re-snapshot every frame (see BuildUI)
    mbPaused = false;      // a fresh connection is free-running
    mbAutoConnectLive = false;
    // Roll the rewind ring from the moment we connect, so the transport's scrub bar
    // always has recent frames to step back through (bounded; Stop from Session > Source).
    if (!mbRecording) { mbRecording = true; mRecordingStartedAt = ImGui::GetTime(); }
    mSource.type = SourceType::Live;
    mSource.label = "Emulator";
    mSource.endpoint = endpoint && *endpoint ? endpoint : "default endpoint";
    mOperationStatus = "Connected to " + mSource.label;
    mOperationError = false;
    mLog.Info(std::string("Connected to emulator (live): ") + (endpoint ? endpoint : "default"));
    // Force a breakpoint re-sync so any set from before connecting (or a prior
    // session) installs into this emulator instance.
    mLastBpGeneration = mBreakpoints.Generation() - 1;
    return true;
}

// Establishing a connection can take a while -- a TCP endpoint whose host drops SYNs waits out
// the driver's connect timeout, and a name lookup has no bound of its own -- and the UI thread
// is the one drawing, so it never does that itself: the attempt runs on a worker (see
// LiveOpenJob in App.h) and the result is collected on a later frame. One attempt at a time; a
// request made while one is running is ignored (the auto-connect timer simply asks again).
void App::StartLiveOpen(const char* endpoint, bool reportFailure)
{
    if (mLiveOpen.job) { return; }
#if defined(__EMSCRIPTEN__)
    // No threads in the browser build; its socket calls are proxied and do not block the page.
    if (!OpenLive(endpoint) && reportFailure)
    {
        mOperationStatus = "No compatible live emulator endpoint was found.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
    }
#else
    auto job = std::make_shared<LiveOpenJob>();
    job->endpoint = endpoint ? endpoint : "";
    job->reportFailure = reportFailure;
    job->sourceSerial = mSourceSerial;
    try
    {
        // Detached: the attempt may be inside a name lookup that cannot be cancelled, and the
        // worker owns what it needs through the shared_ptr (see LiveOpenJob).
        std::thread([job] {
            se_data_source source = {};
            const se_result r = se_live_open(job->endpoint.empty() ? nullptr : job->endpoint.c_str(),
                                             &source);
            job->Finish(r, source);
        }).detach();
    }
    catch (const std::system_error&)
    {
        return;   // could not start a thread: try again later
    }
    if (reportFailure)
    {
        mOperationStatus = "Connecting to the live emulator...";
        mOperationError = false;
    }
    mLiveOpen.job = std::move(job);
#endif
}

// Collect a finished connection attempt, if any. Cheap when none is running.
void App::PollLiveOpen()
{
    if (!mLiveOpen.job || !mLiveOpen.job->done.load()) { return; }
    std::shared_ptr<LiveOpenJob> job = std::move(mLiveOpen.job);
    mLiveOpen.job.reset();
    se_result result = SE_ERR_IO;
    se_data_source source = {};
    if (!job->Take(result, source)) { return; }
    bool attached = false;
    bool declined = false;
    if (result == SE_OK)
    {
        // A user's Connect replaces what is open; a file opened while connecting, or anything
        // open under an auto-connect, is kept and the unused connection closed.
        if (LiveOpenMayAttach(mbHasData || mContext != nullptr, job->reportFailure, job->sourceSerial,
                              mSourceSerial))
        {
            attached = AttachLiveSource(source, job->endpoint.empty() ? nullptr : job->endpoint.c_str());
        }
        else
        {
            declined = true;
            if (source.close) source.close(source.user);
        }
    }
    if (!attached && job->reportFailure)
    {
        mOperationStatus = declined ? "Not connected: another source was opened while connecting."
                                    : "No compatible live emulator endpoint was found.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
    }
}
#endif

void App::EnableLiveAutoConnect(const char* endpoint)
{
#ifdef SE_ENABLE_LIVE
    // Auto-connect must never displace something the user is already inspecting.
    // Manual Connect remains available when replacing a source is intentional.
    if (mbHasData || mContext)
    {
        return;
    }
    mbAutoConnectLive = true;
    mLiveEndpoint = endpoint ? endpoint : "";
    mLiveRetrySeconds = 1.0f;   // attempt on the very first frame
    mOperationStatus = "Waiting for emulator live endpoint...";
    mOperationError = false;
#else
    (void)endpoint;
#endif
}

bool App::OpenSavestateBuffer(const uint8_t* data, size_t size)
{
    se_data_source dataSource = {};
    // Same magic-dispatch as OpenSavestate, but from bytes the host already holds
    // (e.g. a browser reading a File into WASM memory) rather than a file path.
    if (se_savestate_open_buffer(data, size, &dataSource) != 0)
    {
        return false;
    }
    se_context* context = nullptr;
    if (!CreateContextFromSource(dataSource, &context))
    {
        return false;
    }
    CloseData();
    mContext = context;
    mDataSource = dataSource;
    mbHasData = true;
    mSource.type = SourceType::Dump;
    mSource.label = "Uploaded savestate";
    mOperationStatus = "Loaded uploaded savestate.";
    mOperationError = false;
    return true;
}

void App::BuildUI(IPlatform& platform)
{
    // The emulator the app launched was closed by hand: it owns nothing now, so Launch does not treat whatever
    // the live source reattaches to next as an emulator it can close and replace.
    if (mbLaunchedEmulator && platform.LaunchedEmulatorRunning() == 0) mbLaunchedEmulator = false;
    // Menus may have pushed style overrides. Apply their request next frame, before
    // any windows, so PopStyleColor cannot restore pieces of the old palette.
    mTheme.ApplyPending();
    g_tooltipsEnabled = mShowTooltips;   // let the free-function panel helpers see the setting
    PollSearchWorker();   // reap a finished data-search worker before drawing its results
#ifdef SE_ENABLE_LIVE
    // Background auto-connect: while no source is loaded, retry about once a second
    // so Saturn Explorer latches onto an emulator even when it starts much later.
    // The attempt itself runs on a worker thread (StartLiveOpen), so a host that is slow to
    // refuse cannot stall the frame; a failed poll costs a thread start, not a hitch.
    PollLiveOpen();
    if (mbAutoConnectLive && !mbHasData && !mContext)
    {
        mLiveRetrySeconds += ImGui::GetIO().DeltaTime;
        if (mLiveRetrySeconds >= 1.0f)
        {
            mLiveRetrySeconds = 0.0f;
            StartLiveOpen(mLiveEndpoint.empty() ? nullptr : mLiveEndpoint.c_str(), false);
        }
    }
#endif

    // A live source changes every frame: re-snapshot before anything reads it, so
    // all panels reflect the running emulator's current VDP state. (Static sources
    // snapshot once at load, in CreateContextFromSource.)
    if (mbLiveSource && mContext)
    {
        // (Session adoption happens AFTER the capture below, keyed to the capture's own session.)
        // Re-snapshot the running emulator each frame — except while paused, so an in-place
        // memory edit (e.g. tweaking VDP VRAM/CRAM to preview a change) isn't immediately
        // overwritten by the next capture. A step re-enables capture for a few frames
        // (the settle window) so the newly-stepped frame settles in over the socket and shows.
        // While halted at a breakpoint/step, keep capturing too: the emulator
        // republishes a fresh snapshot from inside the halt, so this is how the halted CPU's
        // registers/memory reach the panels and how a step's new state shows. (A bare
        // frame-pause leaves the halt inactive, so the edit-preview case above is unaffected.)
        // Also while a state load is unresolved: its completion shows up in the capture stream,
        // so pausing must not stop the very captures that would end the wait. The 10 s timeout
        // (mRestoreTimedOut) does not end this: the wait is still open, and a confirmation that
        // comes late is seen only by capturing. It costs what a running emulator costs, and since
        // CaptureLiveFrame keeps the decompiler's identity still across captures of the same
        // bytes, it no longer costs the panel its answer (A1-7). Skipping unchanged captures after
        // the timeout would also have to read the counters without capturing, or a confirmation
        // already inside the last capture would never be resolved.
        bool restoreSignal = false;
        uint32_t restoreDone = 0, restoreFailed = 0;
#ifdef SE_ENABLE_LIVE
        const bool restoreWaiting = mRestoreOutstanding > 0;
#else
        const bool restoreWaiting = false;
#endif
        // Whether a paused display still has frames to catch up on after a step. A fixed number
        // of UI frames is a guess: if the step takes longer than that to reach the emulator, run
        // and arrive, every capture in the window reads the pre-step snapshot, capture then
        // stops, and the stepped frame never shows. A server that can say (v20+) is asked
        // instead; the settle window is the fallback for one that cannot.
        bool followingStep = mStepHalt.Settling();
#ifdef SE_ENABLE_LIVE
        {
            const int catchUp = se_live_capture_pending(&mDataSource);
            if (catchUp >= 0) followingStep = catchUp == 1;
        }
#endif
        // The display is of an older session than the connection's: capture whatever else is going
        // on, so the new emulator's first frame is what is adopted (and edits become possible)
        // rather than leaving a paused display of a machine that is gone.
        bool sessionBehind = false;
#ifdef SE_ENABLE_LIVE
        sessionBehind = se_live_captured_generation(&mDataSource) !=
                        se_live_connection_generation(&mDataSource);
#endif
        bool capture = !mbPaused || followingStep || mStepHalt.HaltActive() || restoreWaiting ||
                       sessionBehind;
#ifdef SE_ENABLE_LIVE
        // A halt that is the only reason to capture re-publishes the same machine state every
        // poll; copying it again (several MB, then re-parsing and rebuilding the geometry and
        // dropping the tile-map caches) shows nothing new. Skip it while the newest snapshot's
        // content is what this thread already captured. Everything that can change what a
        // halted display shows -- a step, an edit the emulator applied, a restore -- changes
        // the content, and the connection / restore / session conditions above still force a
        // capture on their own.
        if (capture && !(!mbPaused || followingStep || restoreWaiting || sessionBehind) &&
            se_live_capture_unchanged(&mDataSource) == 1)
            capture = false;
#endif
        if (capture)
        {
#ifdef SE_ENABLE_LIVE
            // Read the counters BEFORE capturing: the driver only moves forward, so what the
            // capture then holds is at least as new as what was read.
            if (restoreWaiting)
                restoreSignal = se_live_restore_state(&mDataSource, &restoreDone, &restoreFailed) != 0;
#endif
#ifdef SE_ENABLE_LIVE
            // Through the tracker: the derive serial moves on every capture, and the decompiler's
            // view of the context must not when the emulator published nothing new (A1-7).
            CaptureLiveFrame(mLiveCaptures, mContext, &mDataSource);
#else
            se_begin_frame(mContext);
#endif
            mStepHalt.ConsumeSettleFrame();
        }
#ifdef SE_ENABLE_LIVE
        // Reconcile per-session state with the session that was just captured, before anything is
        // drawn or any edit is committed against it: a pending Memory edit begun against the old
        // emulator is voided here, in the same frame the new one's first snapshot appears.
        AdoptNewEmulatorInstance();
        // The restore counters were read before the capture, from the session then current. If
        // adoption just reset the wait (a different emulator), they mean nothing here.
        if (restoreSignal && mRestoreOutstanding > 0) ResolveRestoreWait(restoreDone, restoreFailed);
#endif
        mControllerFrame = se_frame_number(mContext);
        // Propagate any breakpoint changes (Assembly gutter, Watch "Break on...")
        // to the emulator, then reflect a breakpoint halt in the UI run state.
        SyncBreakpointsToLive();
        SyncTracepointsToLive();   // push tracepoint set (v8)
        DrainTraceEvents();        // pull fired tracepoints into the Log
        DrainHwEvents();           // request and pull hardware events (live only)
#ifdef SE_ENABLE_LIVE
        sfe::StopReport report;
        report.stopped = se_live_get_stop(&mDataSource, &report.reason, &report.cpu, &report.pc);
        if (report.stopped)
        {
            // Identity (which halt this is, not just where) and whether the user's own breakpoints
            // explain the address: what the machine needs to tell a step arriving from the other
            // core reaching the same PC, and a new halt at the PC the last one was at.
            report.hasSeq = se_live_get_stop_seq(&mDataSource, &report.seq) != 0;
            report.userBreakpoint = mBreakpoints.HasEnabledExecutionAt(report.pc);
            report.dmaWatch = report.reason == SE_LIVE_STOP_DMA_WATCH;
        }
        // Fold the report into the run-control machine, which owns the halt presentation, the step
        // hold and the transient's identity (Debug/StepHaltMachine.h). What comes back describes
        // the halt; the policy below -- condition guards, access logging, which panels to bring
        // up -- stays here, because only App can resume the emulator or evaluate an expression.
        const sfe::StepOutcome halt = mStepHalt.Observe(report);
        // 'stopped' stays a local because the policy below clears it to mean "handled, do not
        // fall into the pause path"; the other three are read straight off the report.
        bool stopped = report.stopped;
        const bool atStepBp     = halt.atStepTarget;
        const bool haltFromStep = halt.fromStep;
        // The transient step breakpoint is a PC breakpoint, and those stop whichever SH-2 gets there
        // first. The other core reaching it is not the step finishing: resume, and the step carries
        // on.
        // A re-report of a halt already declined is dropped without a second resume: the resume that
        // followed the first is what is crossing the socket.
        if (halt.declinedEcho) { stopped = false; }
        if (halt.strayTarget && !mbPaused)
        {
            Continue();
            stopped = false;
            mStepHalt.SuppressHalt();
        }
        // An SCU-DMA watchpoint halt is explained by the emulator, not by the instruction at the PC
        // (which has not run, and whose execution breakpoint, if any, has not been reached): any
        // armed watchpoint may be the one. A logging one is recorded; the halt stands only if a
        // break-on-access one is armed.
        if (stopped && !mbPaused && report.dmaWatch)
        {
            const BreakpointManager::WatchCauses w = mBreakpoints.WatchCausesFor(
                [](uint32_t, uint32_t, bool, bool) { return true; });
            if (w.logging) RecordAccess(static_cast<int>(report.cpu), report.pc);
            if (!w.halting)
            {
                Continue();
                stopped = false;
                mStepHalt.SuppressHalt();
            }
        }
        // Conditional breakpoint: if the halt is at a user execution breakpoint whose guard
        // evaluates false (and it isn't the transient step target), resume without surfacing
        // the halt — the break only "sticks" once the guard holds. The guard reads the halted
        // CPU's registers, which are exact at this PC. PC breakpoints are shared across both
        // SH-2s, so match on address regardless of the breakpoint's stored CPU.
        // The same stop reason covers a data watchpoint on this instruction, so a false guard only
        // retires the execution breakpoint's own claim on the halt: an independent break-on-access
        // watchpoint that may have hit still stops here, and a logging one is recorded either way.
        if (stopped && !mbPaused && report.reason == SE_LIVE_STOP_EXEC_BP && !atStepBp &&
            report.userBreakpoint)
        {
            const Breakpoint* guarded = mBreakpoints.ConditionalExecutionAt(report.pc);
            const bool guardFailed =
                guarded && !EvalCondition(guarded->condition, static_cast<int>(report.cpu));
            const BreakpointManager::WatchCauses w =
                WatchCausesAtHalt(static_cast<int>(report.cpu), report.pc);
            if (w.logging) RecordAccess(static_cast<int>(report.cpu), report.pc);
            if (guardFailed && !w.halting)
            {
                Continue();      // guard not satisfied and nothing else to stop for — keep running
                stopped = false; // don't fall into the pause path this frame
                mStepHalt.SuppressHalt();
            }
        }
        // "Find what accesses this address": a data watchpoint reports the accessing
        // instruction's PC through the same stop path as an execution BP. When the halt PC
        // carries no execution breakpoint and every active watchpoint is a logging one, treat
        // it as a data-BP hit — record the accessor + its call stack and resume silently.
        if (stopped && !mbPaused && report.reason == SE_LIVE_STOP_EXEC_BP && !atStepBp &&
            mBreakpoints.IsAccessLogHalt(report.pc))
        {
            RecordAccess(static_cast<int>(report.cpu), report.pc);
            Continue();
            stopped = false;
            mStepHalt.SuppressHalt();
        }
        if (stopped && !mbPaused)
        {
            mbPaused = true;   // halted; panel follows the halted PC
            mHaltFromStep = haltFromStep;
            mHaltDmaWatch = report.dmaWatch;
            // A breakpoint at any mirror of the halt PC is the user's: the PC an emulator
            // reports need not be the spelling the breakpoint was set at.
            mHaltUserBp = report.userBreakpoint;
            mHaltWatchArmed = false;
            {
                uint32_t haltCanon = 0;
                const bool canon = sfe::CanonicalAddress(report.pc, haltCanon);
                for (const sfe::Breakpoint& b : mBreakpoints.All())
                {
                    if (!b.enabled) continue;
                    if (b.kind != sfe::BpKind::Execution) { mHaltWatchArmed = true; continue; }
                    uint32_t bpCanon = 0;
                    if (canon && sfe::CanonicalAddress(b.address, bpCanon) && bpCanon == haltCanon)
                        mHaltUserBp = true;
                }
            }
            // A transient step breakpoint (Step Over / Step Out) has done its job once we
            // halt at it — retire it so it doesn't linger as a stray breakpoint.
            // ...and a halt shown anywhere else ends a step that has not finished: its transient goes
            // too (decided here, not in Observe, because the guards above may have resumed instead).
            if (atStepBp)
            {
                mStepHalt.RetireStepTarget();   // next SyncBreakpointsToLive drops it from the emulator
            }
            else
            {
                mStepHalt.HaltPresented(false);
            }
            // Bring up the paused-state workspace: rebuild the halted CPU's call stack
            // and surface the Call Stack panel.
            mCallStackCpu = (report.cpu == 1) ? 1 : 0;
            mRegSh2Cpu = mCallStackCpu;
            mCallStackDirty = true;
            mFocusCallStack = true;
            // And the Assembly panel, which is where the halt actually is. Opened if the
            // user had closed it -- "brought up" is the point, and they asked for this halt
            // by setting the breakpoint. Only for a real hit: landing a step is not one, and
            // re-surfacing the panel on every step would yank focus back from whatever the
            // user clicked between steps.
            if (!haltFromStep)
            {
                mPanels.assembly = true;
                mAssemblyPanel.Reveal(mCallStackCpu);
                // The halted CPU's register file, on its own tab rather than whichever VDP
                // tab was last open. Registers docks away from the Assembly/Call Stack
                // group, so bringing it forward costs nothing else its space.
                mPanels.registers = true;
                mFocusRegisters = true;
                mSelectSh2RegTab = true;
                // And the breakpoint list, so the set that produced this halt is in view.
                // It owns a column in the default layout rather than tabbing with Call
                // Stack, so bringing it forward doesn't hide the BREAKPOINT HIT banner --
                // the focus request is still worth making for a layout the user has
                // rearranged into tabs.
                mPanels.breakpoints = true;
                mFocusBreakpoints = true;
            }
        }
#endif
    }
    else
    {
        // No halt state off a static source, and drop any in-flight step hold (e.g. the emulator
        // disconnected mid-step). The transient stays installed: it lives in the emulator.
        mStepHalt.ResetHalt();
    }

#ifdef SE_ENABLE_LIVE
    // Record each live frame into the rolling ring buffer while the game is
    // running. Gated on the run state (not the emulator's frame counter) so the
    // ring fills regardless of how — or whether — the counter advances; paused and
    // history-scrubbing states never capture, so the buffer holds only real play.
    // Not while a state load is outstanding either: the emulator applies it later, so until it
    // does mContext still shows the frame the user left (say 100) and capturing it would put
    // that frame back in the ring right after "Play from here" cut it away -- and its number
    // would make the recorder refuse the real 41, 42, ... as stale. A load that never
    // resolves must not leave recording off for good, so a timed-out wait lets it resume.
    const bool restorePending = mRestoreOutstanding > 0 && !mRestoreTimedOut;
    if (mbRecording && mbLiveSource && mContext && !mbPaused && !mbScrubbing && !restorePending)
    {
        // The timeline the captured snapshot belongs to, stored with the frame: the Profiler finds
        // the record of a scrubbed frame by (timeline, frame), and the number alone repeats after a
        // rewind. Left 0 (unknown) unless the server states it for exactly this frame.
        uint32_t captureTimeline = 0;
        uint64_t captureFrame = 0;
        const uint64_t frameNo = se_frame_number(mContext);
        if (se_live_captured_identity(&mDataSource, &captureTimeline, &captureFrame) == 0 || captureFrame != frameNo)
            captureTimeline = 0;
        mRecorder.Capture(mContext, frameNo, captureTimeline);
    }
    // Drain the emulator's savestate blocks (v16) into the recorder each frame, and track
    // whether the server supports rewind so the transport can offer "Play from here".
    if (mbLiveSource)
    {
        se_live_drain_state_blocks(&mDataSource, &App::OnStateBlock, this);
        RefreshEmulatorSlots();
        // Restate the user's setting every frame rather than tracking when to send it: the
        // driver only queues a message when the value actually changes, and this way a
        // reconnect (which resets the emulator to capturing) cannot leave the two disagreeing.
        se_live_set_rewind_enabled(&mDataSource, mRewindEnabled ? 1 : 0);
        // "Play from here" needs states to rewind to. With capture off there are none, so the
        // transport must not offer it -- and scrubbed memory stays read-only, since an edit
        // could not be re-simulated forward.
        ReconcilePokes();   // first: it refreshes the capability word the line below reads
        mSeekSupported = mRewindEnabled && se_live_server_version(&mDataSource) >= 16u &&
                         LiveHas(SE_LIVE_CAP_FRAME_GATE) && LiveHas(SE_LIVE_CAP_STATE_REWIND);
    }
#endif

    // Top toolbar + bottom bars (status + timeline) reserve space from the
    // viewport; the dockspace fills what's left. They always operate on the live
    // context, so draw them before any scrub swap below.
    std::vector<TopBarCommand> topBarCommands;
    // Keyboard shortcuts run on every platform, whether or not the ImGui toolbar is drawn, so
    // hotkeys keep working under the native Win32 menu bar (which replaces that toolbar).
#ifdef SE_ENABLE_LIVE
    // The native Run menu has no "menu opened" event to refresh on, so without this a restart
    // showed every slot saved in the previous run as empty, and Load stayed greyed out.
    if (mLauncher.Rom() != mSlotCacheRom) RefreshSlotCache();
#endif
    const TopBarViewModel topBarState = BuildTopBarViewModel();
    CollectToolbarShortcuts(topBarCommands, topBarState);
#ifdef SE_NATIVE_MENUBAR
    // Windows: drive the native OS menu bar instead of drawing the ImGui toolbar. App still owns
    // every side effect — menu selections drain into the same TopBarCommand path below.
    platform.SyncNativeMenu(BuildNativeMenuState(topBarState));
    std::vector<NativeMenuAction> menuActions;
    platform.DrainNativeMenu(menuActions);
    // An open modal owns the app, exactly as it does for the ImGui toolbar (whose menus cannot be
    // clicked through it) and for the keyboard shortcuts (AppShortcut). The OS menu bar is outside
    // ImGui, so it has to be held back here: a selection made behind a dialog is dropped, not queued
    // to run when the dialog closes, by which time what it was chosen against may be gone.
    const bool modalOpen = ImGui::GetTopMostAndVisiblePopupModal() != nullptr;
    for (const NativeMenuAction& action : menuActions)
        if (!modalOpen) DispatchNativeMenuAction(action, topBarCommands);
#else
    DrawToolbar(topBarCommands);
#endif
    {
        // Marked for the guard in WarnIfNotFromDisplayedSnapshot: anything that turns the
        // frame on screen into a file must not run in here, because the context that decides
        // which frame that is has not been chosen yet. App's frame loop has no test harness,
        // so this is what catches the mistake being reintroduced.
        mDispatchingCommands = true;
        for (const TopBarCommand& command : topBarCommands)
        {
            // Enablement was decided when the command was queued -- from a menu, or a shortcut -- and an
            // earlier command in this same batch can have changed it since (Disconnect, then Pause). The
            // policy is re-applied against the state as it is now, so a command never runs on a source or
            // session that no longer qualifies.
            if (!TopBarCommandEnabled(command.type, BuildTopBarViewModel())) continue;
            ExecuteTopBarCommand(command, platform);
        }
        mDispatchingCommands = false;
    }
    // Service Demo Mode before the frame renders, so a beat's layer/selection changes take
    // effect this frame. Reads the hotkey/menu requests set during DrawToolbar above.
    UpdateDemo(platform);
    DrawStatusBar();

    // If the transport (bottom of the VDP Output view) selected a past frame, point the
    // data panels at a context rebuilt over that recorded frame for the rest of this draw.
    // The guard restores the live context when BuildUI returns; frame control / capture
    // stay live. mLiveCtx keeps the live context reachable while the panels see the scrub
    // context, so the transport's play/step still drive the real emulator.
    se_context* view = mContext;
#ifdef SE_ENABLE_LIVE
    mLiveCtx = mContext;
    ReconcileFrameEdits();   // before the refresh: a frame that aged out must not be rebuilt with its edits
    if (mbScrubbing && RefreshScrubContext())
    {
        view = mScrubContext;
    }
    else
    {
        ScrubBarLeave(mbScrubbing, mScrubIndex);
    }
    // Editing a scrubbed frame is durable only when the server can rewind (the edits replay on
    // Play). Without rewind, make the Memory panel read-only so no-op edits aren't offered.
    if (mRestoreOutstanding > 0 && !mRestoreTimedOut)
    {
        // The emulator answers a load through the capture stream. Silence is reported, once, but
        // does NOT end the wait: it may still apply the load, and writes made before it does are
        // lost or land on the restored state. Editing returns when the load resolves, another
        // load resolves it, or the connection is replaced or closed.
        mRestoreWaitSeconds += ImGui::GetIO().DeltaTime;
        if (mRestoreWaitSeconds > 10.0f)
        {
            mRestoreTimedOut = true;
            mLog.Error("The emulator has not confirmed the state load after 10 s. Editing stays "
                       "off until it does; reconnecting or loading a state again clears it.");
        }
    }
    // A scrubbed frame's edit is only worth taking if Play From Here can replay it. That needs
    // rewind on (mSeekSupported) and an emulator that stamps its states (v22): Play From Here is
    // never offered to an older one, so its edits would be labelled staged and replayed by nothing.
    // It also needs the frame itself to be restorable: a frame whose savestate block never arrived
    // (dropped while the emulator's worker was behind) or has been pruned is never offered either.
    // Looked up by frame number, since the ring's indexes shift as it evicts. A block that arrives
    // late makes the frame editable from then on.
    const bool scrubVersionOk = mSeekSupported && EmulatorStampsStates();
    bool scrubFrameRestorable = false;
    if (mbScrubbing && scrubVersionOk)
    {
        const int at = mRecorder.IndexOfFrame(mScrubShownFrame);
        scrubFrameRestorable = at >= 0 && mRecorder.CanReconstruct(static_cast<size_t>(at));
    }
    mMemBackend.SetReadOnly((mbScrubbing && !(scrubVersionOk && scrubFrameRestorable)) ||
                            mRestoreOutstanding > 0 || mRestoreUnconfirmable,
                            mRestoreOutstanding > 0
                                ? "A state load is still being applied; editing returns when the emulator confirms it."
                            : mRestoreUnconfirmable
                                ? "The emulator did not confirm the last state load; reconnect or load a state again."
                            : !scrubVersionOk
                                ? "This recorded frame cannot be resumed from (rewind is off or the emulator is too old), "
                                  "so an edit to it could not be re-simulated."
                                : "This recorded frame has no savestate to restore, so an edit to it could not be "
                                  "re-simulated. Pick another frame.");
    // CRAM and the VDP1 frame buffer are outside the emulator's ordinary bus writer: only a server
    // with a VDP writer applies an edit there, live or replayed. Without one they are not offered,
    // rather than accepting the typing and then reporting "Not written".
    mMemBackend.SetVdpWindowsWritable(!(mbLiveSource || mbScrubbing) || mVdpPokeSupported);
    // The VDP register windows are served through the snapshot's setters, which reach neither an
    // emulator nor a replay: on a live emulator or a recorded frame an edit there would show for a
    // moment and be undone by the next capture. Only a loaded dump or savestate keeps it.
    mMemBackend.SetRegistersReadOnly(mbLiveSource || mbScrubbing);
    // A scrubbed frame's edits go to the replay list (Play From Here), not to the emulator; a
    // loaded dump or savestate takes them into its own copy and nothing else.
    {
        // The Memory panel's per-frame note: the frame on screen, and how many bytes it has edited.
        const FrameEdits* shown = mbScrubbing ? mEdits.Find(ShownFrameKey()) : nullptr;
        mMemBackend.SetRecordedFrameEdits(mbScrubbing, shown ? shown->ByteCount() : 0, mScrubShownFrame);
        mMemBackend.SetRevertRecordedFrameEdits([this] { return RevertShownFrameEdits(); });
    }
    mMemBackend.SetEditSink(mbScrubbing     ? IMemoryBackend::WriteDest::Staged
                            : mbLiveSource ? IMemoryBackend::WriteDest::Emulator
                                           : IMemoryBackend::WriteDest::ViewOnly);
#endif
    ScopedContextSwap contextSwap(&mContext, view);
#ifdef SE_ENABLE_LIVE
    {
        // A stack built for one frame is not the stack of another: rebuild on every change of
        // the scrubbed frame, and on entering or leaving the scrub.
        const int viewKey = (mScrubContext && view == mScrubContext) ? mScrubShownIndex : -1;
        if (viewKey != mCallStackViewKey) { mCallStackViewKey = viewKey; mCallStackDirty = true; }
    }
#endif

    // Everything that turns the displayed frame into a file runs HERE, after the swap above
    // chose which context that is, and never where the command arrived. A toolbar or menu
    // command is handled near the top of this function, where mContext is still the live
    // context, so a dump taken there wrote frame 3000 while the user was looking at 2800.
    //
    // Both are flags rather than captured contexts on purpose: Close Source is a command too,
    // so it can be handled in the same batch and destroy the context before this point. A
    // retained se_context* would dangle; a flag just finds mContext null and says so.
    if (mScreenshotRequested)
    {
        mScreenshotRequested = false;
        SaveScreenshot(platform);   // mContext is the context on screen (scrubbed frame or live)
    }
    if (mDumpMemoryRequested)
    {
        mDumpMemoryRequested = false;
        DumpMemory(platform);       // likewise: the bytes AND the filename are the shown frame's
    }

    const ImGuiID dockId = ImGui::DockSpaceOverViewport(
        0, ImGui::GetMainViewport(), ImGuiDockNodeFlags_PassthruCentralNode);

    // Arrange the panels into the default layout the first time (unless the user
    // already has a saved layout in imgui.ini), or whenever "Reset Layout" is picked.
    if (!mbLayoutBuilt)
    {
        mbLayoutBuilt = true;
        const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockId);
        if (node == nullptr || node->IsLeafNode())
        {
            BuildDefaultLayout(dockId);
        }
        else
        {
            AdoptNewPanels(dockId);   // a saved layout predates windows added since
        }
    }
    if (mForceRebuildLayout)
    {
        mForceRebuildLayout = false;
        BuildDefaultLayout(dockId);   // snap back to the default arrangement
    }
    if (mController.ConsumeResetLayoutRequest())
    {
        BuildDefaultLayout(dockId);
    }

    // Left column. Each panel is gated by its visibility flag (toolbar "Windows"
    // menu); a hidden panel is simply not drawn, so its dock tab disappears.
    if (mPanels.vramMap)         DrawVramMap();
    if (mPanels.archiveExplorer) DrawPlaceholder("Archive Explorer", "Disc filesystem tree — arrives in M6 (needs disc access).");
    if (mPanels.searchRom)       DrawPlaceholder("Search ROM / Files", "ROM & archive search — arrives in M6 (needs disc access).");

    // Center: VDP Output and its sibling tabs, then the command list, then the
    // texture/palette/reference row.
    if (mPanels.vdpOutput)       DrawVdpOutput(platform);
    if (mPanels.worldView)       DrawWorldView(platform);
    DrawLayerPanels(platform);   // the per-layer viewer tabs; each gated by its own flag
    if (mPanels.vdp1Table)       DrawVdp1Table();
    if (mPanels.vdp2Table)       DrawVdp2Table();
    if (mPanels.colorRam)        DrawColorRam();
    if (mPanels.registers)       DrawRegisters();
    if (mPanels.commandList)     DrawCommandList(platform);
    if (mPanels.textureViewer)   DrawTextureViewer(platform);
    if (mPanels.paletteViewer)   DrawPaletteViewer();
    if (mPanels.references)      DrawReferences();

    // Right column. (The old Texture Preview / Palette (CLUT) panels duplicated the
    // center Texture/Palette viewers; the debugger Watch + Assembly panels live here
    // now.)
    if (mPanels.selectedObject)  DrawSelectedObject();
    if (mPanels.watch)           DrawWatch(platform);
    if (mPanels.structs)         DrawStructs(platform);
    if (mPanels.assembly)        DrawAssembly();
#if SE_ENABLE_DECOMPILER
    UpdateDecompiler(platform);   // every frame (results, budget); draws when the panel is shown
#endif
    if (mPanels.hexEditor)       DrawHexEditor();
    if (mPanels.memoryCompare)   DrawMemoryCompare(platform);
    PumpCompareExport(platform);
    if (mLaunchDiffRequested) LaunchExternalDiff(platform);
    if (mPanels.controller)      DrawController(platform);
    else
    {
        mController.ReleaseManualInput();
    }
    // Advanced controller tools are independent dockable windows and remain available
    // when the primary Controller tab is hidden.
    uint64_t controllerViewFrame = mControllerFrame;
#ifdef SE_ENABLE_LIVE
    if (mbScrubbing && mScrubIndex >= 0 && static_cast<size_t>(mScrubIndex) < mRecorder.Count())
        controllerViewFrame = mRecorder.FrameNumber(static_cast<size_t>(mScrubIndex));
#endif
    mController.DrawAuxiliary(mbLiveSource, mControllerFrame, controllerViewFrame, platform);
#ifdef SE_ENABLE_LIVE
    // Mirror the emulator's own host keyboard bindings (v10+) so the panel's keys match
    // the user's Mednafen config automatically — no config-file upload. Cheap; the panel
    // only re-adopts when the reported mapping actually changes.
    if (mbLiveSource)
    {
        int32_t km[SE_LIVE_KEYMAP_BUTTONS];
        const uint32_t n = se_live_poll_keymap(&mDataSource,
            static_cast<uint32_t>(mController.Port()), km, SE_LIVE_KEYMAP_BUTTONS);
        if (n) mController.ApplyLiveKeyMap(km, static_cast<int>(n));
    }
#endif
    SendInput(mController.FinalState());
    if (mPanels.log)             DrawLog();
    if (mPanels.actions)         DrawActions();
    // Breakpoints before Call Stack: both request focus on a halt, and the later submission
    // wins it -- the Call Stack is the one to land on, since it carries the run control.
    if (mPanels.breakpoints)     DrawBreakpoints();
    if (mPanels.callStack)       DrawCallStack(platform);
    if (mPanels.ramSearch)       DrawRamSearch();
    if (mPanels.accessLog)       DrawAccessLog();
    UpdateProfiler();             // before the draw, and even when hidden: it also disarms the emulator
    if (mPanels.profiler)        DrawProfiler();
    else                         mProfilerPanel.NotDrawn();
    if (mPanels.soundCpu)        DrawSoundCpu();
    if (mPanels.sound)           DrawSound(platform);
    if (mPanels.discExplorer)    DrawDiscExplorer(platform);
    DrawRenameFunctionModal();    // Call Stack and SH-2 Pseudocode both open it

    // Game-data-directory modal + texture search results (both floating, drawn last
    // so they overlay the docked panels).
    DrawDataDirModal(platform);
    DrawDumpSh2Modal(platform);
    DrawSearchOptionsModal(platform);    // modal; no-op until the texture menu requests it
    DrawLaunchSettingsModal(platform);   // modal; no-op until the menu requests it
    DrawRecordingSettingsModal();
    DrawDiffSettingsModal(platform);
    DrawHelpModal();
    DrawAboutModal();
    DrawBundledMednafenNotice();
    DrawUpdateModal(platform);
    DrawDataSearchResults(platform);
#ifdef SE_ENABLE_LIVE
    DrawLocatePopup();            // modal; context-bytes chooser for "Find in game files"
    DrawLocateResults();          // floating; accept/reject matches into the patch library
    DrawManageLocationsModal();   // modal; list/remove known locations
    DrawPatchResultsModal();      // modal; Apply-changes-to-disc summary
    DrawBuildDiscModal(platform); // modal; Build Disc Image options
    DrawBuildResultModal();       // modal; Build Disc Image summary
    // Window-close veto: when the user first asks to close, either let it proceed or (if there
    // are unsaved patch locations) raise the confirmation prompt exactly once. mClosePromptActive
    // edge-guards it so the modal isn't re-opened every frame while it's up.
    if (platform.CloseRequested() && !mClosePromptActive)
    {
        if (mPatchLib.Dirty()) { mClosePrompt = true; mClosePromptActive = true; }
        else                   platform.AcknowledgeClose();
    }
    DrawClosePromptModal(platform);   // modal; unsaved-changes-on-close warning
#endif
    DrawTracepointEditor();   // modal; no-op until OpenTracepointEditor requests it
    DrawTextureExportResults(platform);
    // Focus a demo beat's panel now that every panel has been submitted this frame (the
    // window must exist before ImGui can find it by name).
    if (!mDemoPendingFocus.empty())
    {
        ImGui::SetWindowFocus(mDemoPendingFocus.c_str());
        mDemoPendingFocus.clear();
    }
    DrawDemoOverlay();        // operator HUD; only while a demo is playing
    // contextSwap restores the live context here as it goes out of scope.

    // Persist any preference the user changed this frame (panel visibility, data
    // dir). Dock-layout changes are saved separately by ImGui into imgui.ini.
    if (mController.ConsumeSettingsDirty()) mSettingsDirty = true;
    if (mLog.ConsumeSettingsDirty()) mSettingsDirty = true;
    if (mSettingsDirty && std::chrono::steady_clock::now() >= mSettingsRetryAt) SaveSettings(false);   // no wait for the lock in a frame (A9-46)
}

// Programmatic default dock layout: a left inspector column (Texture/Palette live
// here now), a wide center (views + command list), a slim right column (Selected
// Object + Hex Editor), and a full-width debugger strip along the bottom (Watch +
// SH-2 Assembly). Runs once on first launch or after "Reset Layout"; the user's own
// rearrangements are saved by ImGui to imgui.ini and take precedence on later runs.
//
// NB: each docked title string must exactly match the panel's ImGui::Begin(...)
// title or the window silently floats. Hidden-by-default panels (Archive Explorer,
// Search ROM / Files, References) are docked next to a visible neighbour so they tab
// in when re-enabled from the Windows menu.
void App::BuildDefaultLayout(unsigned int dockspaceId)
{
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImGui::GetMainViewport()->WorkSize);

    // Carve a full-width debugger strip off the bottom first, then split the top.
    ImGuiID top = dockspaceId;
    const ImGuiID bottom = ImGui::DockBuilderSplitNode(
        top, ImGuiDir_Down,
        BottomDockFraction(ImGui::GetMainViewport()->WorkSize.y, ImGui::GetTextLineHeightWithSpacing()),
        nullptr, &top);

    ImGuiID center = top;
    const ImGuiID left  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.22f, nullptr, &center);
    const ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.34f, nullptr, &center);

    // Left inspector: VRAM map on top, the Texture + Palette viewers tabbed below.
    ImGuiID leftRest = left;
    const ImGuiID lVram   = ImGui::DockBuilderSplitNode(leftRest, ImGuiDir_Up, 0.42f, nullptr, &leftRest);
    const ImGuiID lTexPal = leftRest;

    // Center: a clean image stage — only the visual views tab here. The data tables (VDP1/
    // VDP2 Table, Color/Palette RAM, Work RAM, Registers) moved to the right column so the
    // display you watch never gets swapped out for a lookup table.
    const ImGuiID cViews = center;

    // Right column: the select-and-inspect pair (Command List + Selected Object) on top,
    // the structured-data tables + Memory below.
    ImGuiID rightRest = right;
    const ImGuiID rInspect = ImGui::DockBuilderSplitNode(rightRest, ImGuiDir_Up, 0.40f, nullptr, &rightRest);
    const ImGuiID rData    = rightRest;

    // Bottom strip: Watch | SH-2 Assembly | Breakpoints, side by side. Breakpoints gets a
    // column of its own because a halt brings it and the Call Stack up together: tabbed with
    // Call Stack, the breakpoint list would cover the BREAKPOINT HIT banner and the run
    // control that live there. Narrow, since it is a short list.
    ImGuiID bottomRest = bottom;
    const ImGuiID bWatch = ImGui::DockBuilderSplitNode(bottomRest, ImGuiDir_Left, 0.40f, nullptr, &bottomRest);
    const ImGuiID bBreak = ImGui::DockBuilderSplitNode(bottomRest, ImGuiDir_Right, 0.30f, nullptr, &bottomRest);
    const ImGuiID bAsm   = bottomRest;

    // Left inspector. Texture + Palette viewers tab together (Archive/Search/References
    // are hidden by default and tab there too).
    ImGui::DockBuilderDockWindow("VRAM Map (VDP1)", lVram);
    ImGui::DockBuilderDockWindow("Texture Viewer", lTexPal);
    ImGui::DockBuilderDockWindow("Palette Viewer", lTexPal);
    ImGui::DockBuilderDockWindow("Archive Explorer", lTexPal);      // hidden default
    ImGui::DockBuilderDockWindow("Search ROM / Files", lTexPal);    // hidden default
    ImGui::DockBuilderDockWindow("References", lTexPal);            // hidden default
    ImGui::DockBuilderDockWindow("Disc Explorer", lTexPal);         // disc image ISO browser

    // Center: image stage — only the visual views tab here.
    ImGui::DockBuilderDockWindow("VDP Output", cViews);
    ImGui::DockBuilderDockWindow("3D View", cViews);
    for (const LayerPanelDesc& layer : LayerPanelList())
        ImGui::DockBuilderDockWindow(layer.title, cViews);   // one tab per graphics layer

    // Right column, top: the select-and-inspect pair. Command List drives Selected Object
    // (and the left Texture/Palette viewers), so they sit together.
    ImGui::DockBuilderDockWindow("VDP1 Command List", rInspect);
    ImGui::DockBuilderDockWindow("Selected Object", rInspect);

    // Right column, bottom: structured-data tables, tabbed.
    ImGui::DockBuilderDockWindow("VDP1 Table", rData);
    ImGui::DockBuilderDockWindow("VDP2 Table", rData);
    ImGui::DockBuilderDockWindow("Color RAM", rData);
    ImGui::DockBuilderDockWindow("Registers", rData);

    // Bottom debugger strip. Watch / Controller / Log tab together on the left; the
    // SH-2 Assembly gets the right half.
    ImGui::DockBuilderDockWindow("Watch", bWatch);
    ImGui::DockBuilderDockWindow("Structs", bWatch);       // beside Watch
    ImGui::DockBuilderDockWindow(kControllerPanel, bWatch);
    ImGui::DockBuilderDockWindow("Log", bWatch);
    ImGui::DockBuilderDockWindow("Tracepoints", bWatch);   // tabs with Watch/Log/Controller
    ImGui::DockBuilderDockWindow("Call Stack", bWatch);    // beside Assembly; auto-focus on stop
    ImGui::DockBuilderDockWindow("Breakpoints", bBreak);   // its own column (see the split above)
    ImGui::DockBuilderDockWindow("RAM Search", bWatch);    // debugger tools tab here too
    ImGui::DockBuilderDockWindow("Access Log", bWatch);
    ImGui::DockBuilderDockWindow("Profiler", bWatch);
    ImGui::DockBuilderDockWindow("Current Input", bWatch);
    ImGui::DockBuilderDockWindow("Input Queue", bWatch);
    ImGui::DockBuilderDockWindow("Input Recording", bWatch);
    ImGui::DockBuilderDockWindow("Macros", bWatch);
    ImGui::DockBuilderDockWindow("Statistics", bWatch);
    ImGui::DockBuilderDockWindow("SH-2 Assembly", bAsm);
#if SE_ENABLE_DECOMPILER
    ImGui::DockBuilderDockWindow(DecompilerPanel::kTitle, bAsm);   // beside SH-2 Assembly
#endif
    ImGui::DockBuilderDockWindow("Memory", bAsm);          // tabs beside SH-2 Assembly
    ImGui::DockBuilderDockWindow("Memory Compare", bAsm);  // hidden until a comparison is opened
    ImGui::DockBuilderDockWindow("Sound CPU (68K)", bAsm); // disassembly views tab together
    ImGui::DockBuilderDockWindow("Sound (SCSP)", bAsm);    // the two sound panels sit side by side
    ImGui::DockBuilderDockWindow("Input Timeline", bAsm);

    ImGui::DockBuilderFinish(dockspaceId);
}

void App::DrawStatusBar()
{
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_MenuBar;
    if (ImGui::BeginViewportSideBar("##StatusBar", vp, ImGuiDir_Down, ImGui::GetFrameHeight(), flags))
    {
        if (ImGui::BeginMenuBar())
        {
            if (mSource.type == SourceType::Live)
            {
                ImGui::TextColored(ui::Color(ImVec4(0.31f, 0.78f, 0.47f, 1.0f), ImVec4(0.086f,0.459f,0.235f,1.0f)), "Connected to %s", mSource.label.c_str());
                ImGui::SetItemTooltip("Endpoint: %s", mSource.endpoint.c_str());
            }
            else if (mSource.type == SourceType::Dump)
            {
                ImGui::Text("Dump: %s", mSource.label.c_str());
                if (!mSource.path.empty()) ImGui::SetItemTooltip("%s", mSource.path.c_str());
            }
            else
            {
                ImGui::TextDisabled("No source loaded - use Session > Source to load a dump or connect live.");
            }
            ImGui::Separator();
            if (mDataDir.empty()) ImGui::TextDisabled("Data Dir: (not set)");
            else ImGui::Text("Data Dir: %s", mDataDir.c_str());
            if (ImGui::IsItemClicked()) mOpenDataDirModal = true;
            ImGui::SetItemTooltip("%s\n(click to change)",
                                  mDataDir.empty() ? "No game data directory set" : mDataDir.c_str());

            char right[160] = {};
            if (mbLiveSource && mContext)
                std::snprintf(right, sizeof(right), "Frame %llu | %s",
                              static_cast<unsigned long long>(se_frame_number(mContext)),
                              mbPaused ? "Paused" : "Running");
            else if (!mOperationStatus.empty())
                std::snprintf(right, sizeof(right), "%s", mOperationStatus.c_str());
            const float width = ImGui::CalcTextSize(right).x;
            const float rightX = ImGui::GetWindowWidth() - width - 12.0f;
            if (right[0] && ImGui::GetCursorPosX() + 20.0f < rightX)
            {
                ImGui::SameLine(rightX);
                if (mOperationError && !mbLiveSource)
                    ImGui::TextColored(ui::Color(ImVec4(0.90f, 0.36f, 0.36f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)), "%s", right);
                else
                    ImGui::TextDisabled("%s", right);
            }
            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
}

// Transport bar at the bottom of the main view (VDP Output): previous frame, play/pause,
// the rewind scrub bar, and next frame. Frame control targets the live emulator (mLiveCtx)
// even while the panels render from a scrubbed past frame. Native (SE_ENABLE_LIVE) only.
void App::DrawTransportBar()
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource) { return; }
    se_context* const ctl = ControlContext();   // real emulator, not the scrub view
    const bool canControl = mbHasData && se_supports_frame_control(ctl);
    const int n = static_cast<int>(mRecorder.Count());

    // Scrubbing only makes sense while paused with recorded frames.
    if (!mbPaused || n == 0) { ScrubBarLeave(mbScrubbing, mScrubIndex); }

    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::BeginDisabled(!canControl);

    // [ previous frame ] — pause (if running) and step one recorded frame back.
    if (IconButton("##tp_prev", Ico::Prev, "Previous frame") && n > 0)
    {
        if (!mbPaused) { se_frame_pause(ctl); mbPaused = true; }
        // Step from what the bar shows: a resting bar is on the newest entry, not on an old selection.
        mScrubIndex = ScrubBarStepBackIndex(mbScrubbing, mScrubIndex, n);
        mbScrubbing = true;
        VoidEditTarget();
    }
    ImGui::SameLine();

    // [ play / pause ]
    if (mbPaused)
    {
        // Plain Play continues from the present frame and leaves the recorded timeline alone;
        // going back to a scrubbed frame is the separate "Play from here" button beside it.
        if (IconButton("##tp_play", Ico::Play, "Play"))
        {
            se_frame_resume(ctl);
            LeaveScrubForRun();
            mbPaused = false;
            mStepHalt.Resumed();
        }
    }
    else if (IconButton("##tp_pause", Ico::Pause,
                        LiveHas(SE_LIVE_CAP_FRAME_GATE)
                            ? "Pause"
                            : "This emulator build has no frame gate (apply.py --with-pause), so it cannot pause.",
                        !LiveHas(SE_LIVE_CAP_FRAME_GATE)))
    {
        se_frame_pause(ctl);
        mbPaused = true;
    }
    ImGui::SameLine();

    // [ play from here ] — only offered when rewind is on, since without it there are no saved
    // states to go back to. It acts on the frame the scrub bar shows selected: the one being
    // scrubbed, or the newest when nothing has been scrubbed yet (which is where the bar rests).
    if (mSeekSupported)
    {
        const int target = PlayFromHereTarget();
        const bool canPlayHere = target >= 0 && EmulatorStampsStates() && se_supports_state_rewind(ctl) &&
                                 mRecorder.CanReconstruct(static_cast<size_t>(target));

        if (IconButton("##tp_playhere", Ico::PlayHere, nullptr, !canPlayHere))
            PlayFromScrubbedFrame(ctl);
        // Built only while the pointer is on it: this runs every UI frame, and the unavailable
        // case reads the recorder's stats under its lock.
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", PlayFromHereTooltip(ctl, target, canPlayHere).c_str());
        ImGui::SameLine();
    }

    // [ scrub bar ] — fills the middle, leaving room for the next-frame button.
    const float nextW  = ImGui::GetFrameHeight() + style.ItemSpacing.x * 2.0f;
    const float scrubW = std::max(80.0f, ImGui::GetContentRegionAvail().x - nextW);
    ImGui::SetNextItemWidth(scrubW);
    if (mbPaused && n > 0)
    {
        // Only a scrub in progress has a selection; otherwise the bar rests on the newest entry.
        int idx = ScrubBarIndex(mbScrubbing, mScrubIndex, n);
        // The label says when the frame the bar names holds edits (they stay with it, across moves).
        const FrameKey barKey{ mRecorder.FrameTimeline(static_cast<size_t>(idx)),
                               mRecorder.FrameNumber(static_cast<size_t>(idx)) };
        const std::string ov = ScrubBarLabel(barKey.frame, idx, n, mEdits.Has(barKey));
        if (ImGui::SliderInt("##tp_scrub", &idx, 0, n - 1, ov.c_str()))
        {
            mbScrubbing = true;
            mScrubIndex = idx;
            VoidEditTarget();
        }
        // The rect is read before the popup: it belongs to the slider, which the menu is attached to.
        const ImVec2 sliderMin = ImGui::GetItemRectMin(), sliderMax = ImGui::GetItemRectMax();
        if (ImGui::BeginPopupContextItem("##tp_scrub_ctx"))
        {
            // The frame on screen, which is the one a Memory-panel Revert acts on too.
            if (ImGui::MenuItem("Revert This Frame's Edits", nullptr, false,
                                mbScrubbing && mEdits.Has(ShownFrameKey())))
                RevertShownFrameEdits();
            ImGui::Separator();
            if (ImGui::MenuItem("Set as Compare Frame A")) MarkCompareFrame(CompareMarkers::A);
            if (ImGui::MenuItem("Set as Compare Frame B")) MarkCompareFrame(CompareMarkers::B);
            ImGui::Separator();
            if (ImGui::MenuItem("Compare A <-> B", nullptr, false, mCompare.HasBoth())) OpenCompare();
            if (ImGui::MenuItem("Clear Compare Markers", nullptr, false, mCompare.Any())) ClearCompare();
            ImGui::EndPopup();
        }
        DrawEditedFrameMarks(sliderMin, sliderMax, n);
        DrawCompareMarkers(sliderMin, sliderMax, n);
    }
    else
    {
        int z = 0;
        ImGui::BeginDisabled();
        // "buffering" only while frames are being recorded: after Stop Recording or a state load nothing is coming.
        ImGui::SliderInt("##tp_scrub", &z, 0, 0, n != 0 ? "pause to scrub"
                                                 : mbRecording ? "buffering rewind..." : "nothing recorded");
        ImGui::EndDisabled();
    }
    ImGui::SameLine();

    // [ next frame ] — advance one recorded frame while scrubbing, else step the emulator.
    if (IconButton("##tp_next", Ico::Next, "Next frame",
                   !(mbScrubbing && mScrubIndex < n - 1) && !LiveHas(SE_LIVE_CAP_FRAME_GATE)))
    {
        StepFrameForward(ctl);
    }
    ImGui::EndDisabled();
    if (CompareRowVisible()) DrawCompareRow();
#endif
}

// The context every command acts on. While the scrub view is the displayed context mContext is that
// read-only view, which no command reaches, so the live emulator (mLiveCtx, captured at the top of
// BuildUI before the swap) is used; otherwise mContext already is the live one. Guarded by the view
// being up because mLiveCtx is not cleared when a source closes.
se_context* App::ControlContext() const
{
#ifdef SE_ENABLE_LIVE
    if (ScrubViewUp() && mLiveCtx) return mLiveCtx;
#endif
    return mContext;
}

// What the transport's Play does on leaving the scrub view; every run / step command comes through here
// (DebuggerControl.h says which), so how a scrub ends is decided in one place.
void App::LeaveScrubForRun()
{
#ifdef SE_ENABLE_LIVE
    // Edits stay with the recorded frames they were made on: leaving the scrub neither applies nor
    // discards them (Play carries on from the live game; Play From Here is what applies a frame's).
    ScrubBarLeave(mbScrubbing, mScrubIndex);
    VoidEditTarget();
#endif
}

// Whether the connected emulator stamps its savestate blocks with the timeline they belong to
// (protocol v22). Without it a block of a timeline a load abandoned cannot be told from one of the
// new, so Play From Here -- which rewinds, and reuses frame numbers -- must not be offered: it
// could resume into a state of the old history. Older emulators still record and scrub as before.
bool App::EmulatorStampsStates() const
{
#ifdef SE_ENABLE_LIVE
    return se_live_server_version(&mDataSource) >= SE_LIVE_STATE_EPOCH_MINVER;
#else
    return false;
#endif
}

// One frame forward, shared by the transport's Next button and the Step Frame command (F10, the
// Session menu, the "step" command): through the recorded entries while scrubbed, and at the newest
// one (or when not scrubbing) the emulator itself steps. The command used to step the emulator and
// leave the scrub view up, so the old recorded frame stayed on screen after a step.
void App::StepFrameForward(se_context* ctl)
{
#ifdef SE_ENABLE_LIVE
    const int n = static_cast<int>(mRecorder.Count());
    if (mbScrubbing && mScrubIndex < n - 1)
    {
        ++mScrubIndex;
        VoidEditTarget();
        return;
    }
    LeaveScrubForRun();   // the one place a scrub ends
    se_frame_step(ctl, 1);   // advance one frame; leaves the emulator paused
    mbPaused = true;
    mStepHalt.BeginSettle();   // re-capture briefly so the stepped frame shows
#else
    (void)ctl;
#endif
}

// What hovering Play From Here says: what it will do, or why it cannot and how to turn it on.
std::string App::PlayFromHereTooltip(se_context* ctl, int target, bool canPlayHere) const
{
#ifdef SE_ENABLE_LIVE
    const int n = static_cast<int>(mRecorder.Count());
    char buf[768];
    if (canPlayHere)
    {
        std::snprintf(buf, sizeof(buf),
                      "Play From Here\nRestore the game to frame #%llu and resume from it.\n"
                      "The %d recorded frame%s after it %s discarded.",
                      static_cast<unsigned long long>(mRecorder.FrameNumber(static_cast<size_t>(target))),
                      n - 1 - target, n - 1 - target == 1 ? "" : "s", n - 1 - target == 1 ? "is" : "are");
        std::string tip = buf;
        // Only when edits are involved: what this frame sends, and (the one thing here that throws edits
        // away) the later frames' edits that go with their frames. Counted by the store's own rule.
        const uint64_t frameNo = mRecorder.FrameNumber(static_cast<size_t>(target));
        const FrameEdits* own = mEdits.Find(FrameKey{ mRecorder.FrameTimeline(static_cast<size_t>(target)), frameNo });
        if (own)
        {
            const size_t bytes = own->ByteCount();
            tip += "\nApplies this frame's " + std::to_string(bytes) + " edited byte" + (bytes == 1 ? "" : "s") + ".";
        }
        const size_t later = mEdits.CountAfter(frameNo);
        if (later)
            tip += "\nEdits on " + std::to_string(later) + " later frame" + (later == 1 ? "" : "s") +
                   " are discarded with them.";
        return tip;
    }
    if (!EmulatorStampsStates())
        return "Play From Here (unavailable)\nThis emulator build is too old to tell the frames of a "
               "rewound game from the ones it replaced, so a restore could resume into the wrong "
               "history.\nRebuild the emulator (" SE_UPDATE_SCRIPT ").";
    if (!mbPaused)
        return "Play From Here (unavailable)\nPause the game first, then pick a recorded frame "
               "with the scrub bar.\nThis restores the game to that frame and resumes from it, "
               "discarding the recorded frames after it.";
    if (n == 0)
        return "Play From Here (unavailable)\nNothing has been recorded yet. Let the game run "
               "with Rewind enabled, then pause and pick a frame.\nThis restores the game to "
               "that frame and resumes from it, discarding the recorded frames after it.";
    if (!se_supports_state_rewind(ctl))
        return "Play From Here (unavailable)\nThe connected emulator can't load savestates.";

    // The numbers say where the stream is stuck: none received means the emulator is not sending
    // them; received but "never recorded" means they miss the recorded frames; received and
    // attached but not resumable means the keyframes they hang off are gone.
    const FrameRecorder::StateStats st = mRecorder.GetStateStats();
    std::snprintf(buf, sizeof(buf),
                  "Play From Here (unavailable)\nThis frame has no savestate to restore. States "
                  "arrive a moment after each frame, and the oldest are dropped as the buffer "
                  "fills.\nPick another frame with the scrub bar.\n\n"
                  "Savestates: %zu of %zu recorded frames can be resumed (%zu have a block).\n"
                  "Blocks received %llu: %llu invalid, %llu for frames that were never recorded; "
                  "newest for frame #%llu.",
                  st.resumable, st.frames, st.withState,
                  static_cast<unsigned long long>(st.received),
                  static_cast<unsigned long long>(st.invalid),
                  static_cast<unsigned long long>(st.noFrame),
                  static_cast<unsigned long long>(st.newestBlock));
    return buf;
#else
    (void)ctl; (void)target; (void)canPlayHere;
    return std::string();   // no live source, so the button is never drawn
#endif
}

// The recorded frame "Play from here" acts on: the one being scrubbed, else the newest, which is
// where the scrub bar rests. -1 when not paused on recorded frames. Panels draw the live frame
// until the user scrubs, so a stale mScrubIndex from an earlier scrub is deliberately ignored.
int App::PlayFromHereTarget() const
{
#ifdef SE_ENABLE_LIVE
    const int n = static_cast<int>(mRecorder.Count());
    if (!mbPaused || n == 0) return -1;
    if (!mbScrubbing) return n - 1;
    return (mScrubIndex >= 0 && mScrubIndex < n) ? mScrubIndex : -1;
#else
    return -1;   // no live source, so no recorded history to resume from
#endif
}

// "Play from here": load the selected frame's full savestate into the emulator, replay the
// edits made while scrubbed on top of it, and resume -- a Load State whose source is the rewind
// buffer. The frames after it are discarded because they describe a future that is no longer
// going to happen; keeping them would let the scrubber show a timeline the game left.
void App::PlayFromScrubbedFrame(se_context* ctl)
{
#ifdef SE_ENABLE_LIVE
    const int target = PlayFromHereTarget();
    if (!mSeekSupported || target < 0 || !EmulatorStampsStates() || !se_supports_state_rewind(ctl) ||
        !mRecorder.CanReconstruct(static_cast<size_t>(target)))
        return;

    const size_t index = static_cast<size_t>(target);
    const uint64_t frameNo = mRecorder.FrameNumber(index);
    std::vector<uint8_t> state;
    if (!mRecorder.ReconstructState(index, state))
    {
        mStateStatus = "Could not rebuild the savestate for that frame.";
        mLog.Error("Play from here failed: " + mStateStatus, static_cast<uint32_t>(frameNo));
        return;
    }

    // Only THIS frame's edits replay onto it. Edits on earlier frames stay attached to those frames
    // (still shown there) and are not applied; later frames' edits go with the frames discarded below.
    const FrameKey targetKey{ mRecorder.FrameTimeline(index), frameNo };
    const FrameEdits* stored = mEdits.Find(targetKey);
    const std::vector<uint8_t> edits = sfe::EncodeEditBlob(stored ? *stored : FrameEdits());
    // Sampled before the request goes out: the emulator can finish it before the call returns.
    const RestoreBaseline before = SampleRestoreBaseline();
    if (se_load_state(ctl, frameNo, state.data(), state.size(),
                      edits.data(), edits.size()) != SE_OK)
    {
        // Stay paused on the scrubbed frame so the user can retry instead of losing their place.
        mStateStatus = "The emulator refused the save state.";
        mLog.Error("Play from here failed: the emulator refused it.", static_cast<uint32_t>(frameNo));
        return;
    }

    mRecorder.TruncateAfter(index);
    mCompare.TruncateAfter(frameNo);   // frames after this one will be re-simulated and reuse their numbers
#if SE_ENABLE_DECOMPILER
    ++mScrubTimeline;                  // ...so a cached result for one of those numbers is not theirs
#endif
    mEdits.DropAfter(frameNo);         // ...and so are those frames' edits; this frame's stay with it
    ScrubBarLeave(mbScrubbing, mScrubIndex);   // the ring was truncated: the old index names nothing real
    mbPaused = false;
    VoidEditTarget();
    BeginRestoreWait(before);   // the emulator applies it asynchronously

    char msg[96];
    std::snprintf(msg, sizeof(msg), "Playing from frame %llu.",
                  static_cast<unsigned long long>(frameNo));
    mStateStatus = msg;
    mLog.Info(mStateStatus, static_cast<uint32_t>(frameNo));
#else
    (void)ctl;
#endif
}

// ---- Frame Memory Compare (Docs/MemoryCompare) --------------------------------------------------

// A different emulator run or loaded source: nothing marked on the old one is comparable with the new.
void App::ResetCompareSession()
{
    CancelCompareExport();
    mCompare.NewSession();
    ClearCompare();
}

void App::ClearCompare()
{
    mCompare.Clear();
    mCompareDiff = DiffResult();
    mCompareStatus.clear();
}

// Where marker 'slot' sits on the rewind timeline, or -1 (detached, or its frame has left the ring).
int App::CompareMarkerIndex(CompareMarkers::Slot slot) const
{
#ifdef SE_ENABLE_LIVE
    const uint64_t frame = mCompare.AttachedFrame(slot);
    return frame ? mRecorder.IndexOfFrame(frame) : -1;
#else
    (void)slot;
    return -1;
#endif
}

// The frame number of a side of the comparison on screen when it is on the timeline, else 0.
// A marked comparison also requires the marker to still hold the snapshot the panel shows.
// A frame number, not an index: navigation must name the frame, since the ring can shift under an index.
uint64_t App::CompareDiffSideFrame(CompareMarkers::Slot slot) const
{
    if (!mCompareDiff.a) return 0;
    const std::shared_ptr<const MemSnapshot>& shown = slot == CompareMarkers::A ? mCompareDiff.a : mCompareDiff.b;
#ifdef SE_ENABLE_LIVE
    if (mCompareDiff.IsBlock())
    {
        const uint64_t frame = shown->origin.frameNo;
        return shown->origin.timelineEpoch == mCompare.Origin(frame, false).timelineEpoch &&
               mRecorder.IndexOfFrame(frame) >= 0 ? frame : 0;
    }
#endif
    return mCompare.Snapshot(slot) == shown && CompareMarkerIndex(slot) >= 0 ? shown->origin.frameNo : 0;
}

// Snapshot the frame the display is showing as marker A or B. False, with the reason in
// mCompareStatus, when it cannot be done: a marker is only ever backed by a complete capture.
#ifdef SE_ENABLE_LIVE
bool App::MarkCompareFrame(CompareMarkers::Slot slot)
{
    auto fail = [this](const std::string& why) { mCompareStatus = why; return false; };
    if (!mbHasData || !mMemBackend.Connected()) return fail("No memory source is loaded.");
    if (mRestoreOutstanding > 0 || mRestoreUnconfirmable) return fail("A restore is still in progress.");

    // The frame the displayed context holds, not where the slider points: a transport action earlier
    // in this UI frame can already have moved the slider while the panels still draw the old frame.
    const bool showingScrub = mScrubContext != nullptr && mContext == mScrubContext;
    if (showingScrub)
    {
        if (mScrubShownIndex < 0) return fail("That recorded frame could not be loaded.");
        // Pending edits change what the context serves without being part of the recorded frame.
        if (mEdits.Has(ShownFrameKey()))
            return fail("This frame has edits, and a comparison is of recorded memory. Mark a frame "
                        "without edits.");
    }
    // The frame the context holds: the recorder's frame when scrubbing (not an index, which the ring's
    // eviction makes stale), else the frame this capture came from rather than the newest.
    const uint64_t frameNo = showingScrub ? mScrubShownFrame : se_frame_number(mContext);

    std::string error;
    auto guard = [this]
    {
        CaptureGuard g;
        g.derivedSerial = se_derive_serial(mContext);
        g.sourceId = mMemBackend.SourceId();
        return g;
    };
    std::shared_ptr<const MemSnapshot> snap =
        CaptureSnapshot(mMemBackend, mCompare.Origin(frameNo, !showingScrub), guard, &error);
    if (!snap) return fail("Could not capture the frame: " + error + ".");
    if (!mCompare.Set(slot, std::move(snap))) return fail("The memory source changed while capturing.");
    mCompareStatus.clear();
    return true;
}
#endif

// Diff the two markers and bring the panel forward. Synchronous: it is a few MB of compare.
void App::OpenCompare()
{
    DiffResult diff;
    const DiffStatus st = Diff(mCompare.Snapshot(CompareMarkers::A), mCompare.Snapshot(CompareMarkers::B),
                               DiffOptions(), &diff);
    if (st != DiffStatus::Ok)
    {
        mCompareStatus = st == DiffStatus::SessionMismatch ? "Those frames are from different sessions."
                                                           : "Mark both frames first.";
        return;
    }
    mCompareDiff = std::move(diff);
    mCompareStatus.clear();
    mPanels.memoryCompare = true;
    mMemoryCompare.RequestFocus();
    // A configured diff tool gets the same two frames as well. It needs the platform to start, which
    // the draw code that raises this does not have, so the launch waits for the frame's pump. After
    // the status is cleared above, so a tool that fails to start is what the row ends up saying.
    if (!mDiffExe.empty()) mLaunchDiffRequested = true;
}

#ifdef SE_ENABLE_LIVE
// Diff Prev Frame is Compare Memory with the two markers chosen for the user: A the frame recorded just
// before the shown one, B the shown one. Only on a recorded frame, since the live view has no "frame
// before" the recorder holds.
std::string App::DiffPrevFrameRefusal() const
{
    if (!ScrubViewUp() || mScrubShownFrame == 0) return "Scrub to a recorded frame first.";
    if (mRecorder.PreviousFrameOf(mScrubShownFrame) == 0)
        return "This is the oldest recorded frame; there is no frame before it.";
    return std::string();
}

// A snapshot of recorded frame 'frameNo' as recorded -- without any edits staged on it, which is what a
// frame comparison is of (MarkCompareFrame refuses an edited frame for the same reason) -- read through a
// context of its own over a copy the recorder decodes, so the frame on screen, the Memory panel's edit in
// progress and the decompiler's view are not touched. Null with the reason in 'error'.
std::shared_ptr<const MemSnapshot> App::SnapshotRecordedFrame(uint64_t frameNo, std::string* error,
                                                              const RegionRef* block, uint32_t blockSize)
{
    FrameRecorder::DecodedFrame frame;
    if (!mRecorder.DecodeFrame(frameNo, frame))
    {
        *error = "frame " + std::to_string(frameNo) + " has left the rewind history or could not be decoded";
        return nullptr;
    }
    se_data_source ds;
    FrameRecorder::ReadOnlySource(frame, &ds);
    se_config cfg{};
    cfg.abi_version = SE_ABI_VERSION;
    se_context* ctx = se_create(&ds, &cfg);
    if (!ctx)
    {
        *error = "no context could be made over frame " + std::to_string(frameNo);
        return nullptr;
    }
    se_begin_frame(ctx);
    ContextBackend backend(&ctx);
    const SnapshotOrigin origin = mCompare.Origin(frameNo, false);
    std::shared_ptr<const MemSnapshot> snap;
    if (block)
    {
        auto image = std::make_shared<MemSnapshot>();
        image->origin = origin;
        image->regions.resize(kRegionCount);
        MemRegionImage& region = image->regions[static_cast<size_t>(block->id)];
        region.id = block->id;
        if (ReadRegionBytes(backend, BusAddress(*block), blockSize, region.bytes))
            snap = std::move(image);
        else
            *error = "the block could not be read from frame " + std::to_string(frameNo);
    }
    else
        snap = CaptureSnapshot(backend, origin, nullptr, error);
    se_destroy(ctx);
    return snap;
}

void App::DiffPrevFrame(uint32_t address, uint32_t blockSize)
{
    std::string error = DiffPrevFrameRefusal();
    RegionRef ref;
    const bool resolved = Resolve(address, &ref);
    const RegionRef* block = blockSize ? &ref : nullptr;
    if (error.empty() && block && (!resolved || blockSize > Traits(ref.id).size - ref.offset))
        error = "the block is outside captured memory";
    const uint64_t shown = mScrubShownFrame;
    const uint64_t before = error.empty() ? mRecorder.PreviousFrameOf(shown) : 0;
    std::shared_ptr<const MemSnapshot> a, b;
    if (error.empty()) a = SnapshotRecordedFrame(before, &error, block, blockSize);
    if (a) b = SnapshotRecordedFrame(shown, &error, block, blockSize);
    if (block)
    {
        if (!error.empty())
        {
            mLog.Error("Diff Block from Prev Frame: " + error + ".");
            return;
        }
        mCompareDiff = DiffResult();
        mCompareDiff.a = std::move(a);
        mCompareDiff.b = std::move(b);
        mCompareDiff.blockStart = ref;
        mPanels.memoryCompare = true;
        mMemoryCompare.RequestFocus();
        return;
    }

    // Both were stamped in this session and epoch just now, so Set takes both or neither.
    if (b && (!mCompare.Set(CompareMarkers::A, std::move(a)) || !mCompare.Set(CompareMarkers::B, std::move(b))))
        error = "the memory source changed while capturing";
    if (!error.empty())
    {
        mCompareStatus = "Diff Prev Frame: " + error + ".";
        mLog.Error(mCompareStatus);
        return;
    }
    OpenCompare();
    if (mCompareStatus.empty() && resolved) mMemoryCompare.GoTo(ref);
    mLog.Info("Compared frame " + std::to_string(before) + " (A) with frame " + std::to_string(shown) + " (B)");
}
#endif

bool App::CompareRowVisible() const
{
    return mbLiveSource && (mCompare.Any() || !mCompareStatus.empty());
}

// Pause if needed and show recorded frame 'frameNo', as the transport bar's own buttons do. The frame
// is named rather than indexed: RefreshScrubContext resolves it by number, under the recorder's lock,
// on the next frame, because the ring can shift between now and then. Refused (with the reason in the
// compare row) when it has already left the ring.
bool App::ScrubToFrame(uint64_t frameNo)
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource || frameNo == 0) return false;
    if (mRecorder.IndexOfFrame(frameNo) < 0)
    {
        mCompareStatus = "That frame has left the rewind history.";
        return false;
    }
    se_context* const ctl = ControlContext();
    if (!mbPaused) { se_frame_pause(ctl); mbPaused = true; }
    mbScrubbing = true;
    mScrubTargetFrame = frameNo;
    VoidEditTarget();
    return true;
#else
    (void)frameNo;
    return false;
#endif
}

// A short tick on the bottom edge of the scrub bar at every recorded frame that holds edits, so they can
// be found without visiting each one. Below the slider where the Compare carets sit above it, and an
// orange apart from their A/B colours; a frame no longer in the ring has no tick (its edits are gone).
#ifdef SE_ENABLE_LIVE
void App::DrawEditedFrameMarks(const ImVec2& sliderMin, const ImVec2& sliderMax, int frameCount)
{
    if (!mEdits.Any()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = ImGui::GetColorU32(ui::Color(ImVec4(0.95f, 0.60f, 0.20f, 1.0f), ImVec4(0.75f, 0.38f, 0.0f, 1.0f)));
    for (const FrameKey& k : mEdits.Frames())
    {
        const int idx = mRecorder.IndexOfFrame(k.frame);
        if (idx < 0) continue;
        const float x = SliderGrabCenterX(sliderMin.x, sliderMax.x, ImGui::GetStyle().GrabMinSize, frameCount, idx);
        dl->AddRectFilled(ImVec2(x - 1.5f, sliderMax.y - 5.0f), ImVec2(x + 1.5f, sliderMax.y - 1.0f), col);
    }
}
#endif

// A caret above the scrub bar at each marked frame: filled and on its frame while the frame is on
// the timeline, hollow and pinned to the left edge once it has left (the snapshot is kept).
#ifdef SE_ENABLE_LIVE
void App::DrawCompareMarkers(const ImVec2& sliderMin, const ImVec2& sliderMax, int frameCount)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int s = 0; s < 2; ++s)
    {
        const CompareMarkers::Slot slot = static_cast<CompareMarkers::Slot>(s);
        if (!mCompare.Has(slot)) continue;
        const int idx = CompareMarkerIndex(slot);
        const bool attached = idx >= 0;
        const float x = attached ? SliderGrabCenterX(sliderMin.x, sliderMax.x, ImGui::GetStyle().GrabMinSize, frameCount, idx)
                                 : sliderMin.x + 8.0f;
        const ImU32 col = CompareSideColor(s);   // A and B read as one thing across markers, row and panel
        const ImVec2 left(x - 5.0f, sliderMin.y - 2.0f), right(x + 5.0f, sliderMin.y - 2.0f), tip(x, sliderMin.y + 6.0f);
        if (attached)
        {
            dl->AddTriangleFilled(left, right, tip, col);
            dl->AddLine(tip, ImVec2(x, sliderMax.y), col, 1.0f);
        }
        else
        {
            dl->AddTriangle(left, right, tip, col, 1.5f);
        }
    }
}
#endif

// The row under the transport bar while any marker is set: which frames are marked, the Compare
// button, and why the last mark or compare did not happen. Its items wrap to the window width, and
// CompareRowHeight runs the same LineFlow over the same widths so the strip reserved for it matches.
void App::CompareRowMetrics(char (&text)[2][64], float (&width)[3]) const
{
    for (int s = 0; s < 2; ++s)
    {
        const CompareMarkers::Slot slot = static_cast<CompareMarkers::Slot>(s);
        if (mCompare.Has(slot))
            std::snprintf(text[s], sizeof(text[s]), "Frame %c: %llu%s", 'A' + s,
                          static_cast<unsigned long long>(mCompare.Snapshot(slot)->origin.frameNo),
                          CompareMarkerIndex(slot) >= 0 ? "" : " (detached)");
        else
            std::snprintf(text[s], sizeof(text[s]), "Frame %c: not set", 'A' + s);
        width[s] = ImGui::CalcTextSize(text[s]).x;
    }
    width[2] = ImGui::CalcTextSize("Compare Memory...").x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

float App::CompareRowHeight(float availWidth) const
{
    if (!CompareRowVisible()) return 0.0f;
    const ImGuiStyle& style = ImGui::GetStyle();
    char text[2][64];
    float width[3];
    CompareRowMetrics(text, width);
    const float itemH[3] = { ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight(), ImGui::GetFrameHeight() };
    LineFlow flow(availWidth, style.ItemSpacing.x);
    float height = 0.0f, line = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        if (flow.BreaksBefore(width[i])) { height += line + style.ItemSpacing.y; line = 0.0f; }
        line = std::max(line, itemH[i]);
    }
    height += line + style.ItemSpacing.y;
    if (!mCompareStatus.empty())   // wrapped, on a line of its own
        height += ImGui::CalcTextSize(mCompareStatus.c_str(), nullptr, false, availWidth).y + style.ItemSpacing.y;
    return height;
}

void App::DrawCompareRow()
{
#ifdef SE_ENABLE_LIVE
    char text[2][64];
    float width[3];
    CompareRowMetrics(text, width);
    LineFlow flow(ImGui::GetContentRegionAvail().x, ImGui::GetStyle().ItemSpacing.x);
    auto place = [&](int i)
    {
        if (!flow.BreaksBefore(width[i]) && i > 0) ImGui::SameLine();
    };
    for (int s = 0; s < 2; ++s)
    {
        const CompareMarkers::Slot slot = static_cast<CompareMarkers::Slot>(s);
        place(s);
        if (mCompare.Has(slot))
        {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(CompareSideColor(s)), "%s", text[s]);
            if (CompareMarkerIndex(slot) < 0 && ImGui::IsItemHovered())
                ImGui::SetTooltip("This frame is not on the rewind timeline (it has left the history, or was\n"
                                  "never recorded). The snapshot is kept and still compares, but the\n"
                                  "timeline cannot go to it.");
        }
        else
        {
            ImGui::TextDisabled("%s", text[s]);
        }
    }
    place(2);
    ImGui::BeginDisabled(!mCompare.HasBoth());
    if (ImGui::Button("Compare Memory...")) OpenCompare();
    if (!mDiffExe.empty()) ImGui::SetItemTooltip("Shows the comparison here and opens frames A and B in %s (Settings > Diff...)", PathBasename(mDiffExe).c_str());
    ImGui::EndDisabled();
    if (!mCompareStatus.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.7f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "%s", mCompareStatus.c_str());
        ImGui::PopTextWrapPos();
    }
#endif
}

void App::DrawMemoryCompare(IPlatform& platform)
{
    mMemoryCompare.Draw(mCompareDiff.a ? &mCompareDiff : nullptr,
                        CompareDiffSideFrame(CompareMarkers::A) != 0,
                        CompareDiffSideFrame(CompareMarkers::B) != 0);
    MemoryComparePanel::Request req;
    if (mMemoryCompare.TakeRequest(req)) HandleCompareRequest(req, platform);
}

// Start writing the shown comparison as CSV: the selected region, or every region. A worst case of
// every byte differing is millions of lines (~150 MiB), so the text is produced a slice per UI frame
// by PumpCompareExport behind a progress popup the user can cancel, into a buffer reserved at its exact
// final size (IPlatform::SaveFile takes one buffer, and the web build needs one for the download).
void App::ExportCompareDiff(const MemoryComparePanel::Request& req)
{
    if (!mCompareDiff.a) return;
    const RegionId region = req.exportRegion;
    mCompareExport.reset(new CsvExport(mCompareDiff, req.allRegions ? nullptr : &region));
    mCompareExportSink.text = std::string();
    try
    {
        mCompareExportSink.text.reserve(static_cast<size_t>(mCompareExport->TotalBytes()));
    }
    catch (const std::bad_alloc&)
    {
        mCompareExport.reset();
        mOperationStatus = "Not enough memory to export the memory diff.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return;
    }
    mCompareExportName = CsvFileName(mCompareDiff, req.allRegions ? nullptr : &region);
    mOpenCompareExport = true;
}

void App::CancelCompareExport()
{
    mCompareExport.reset();
    mCompareExportSink.text = std::string();
}

// Advance the export for a few milliseconds, draw its progress, and save the file once it is done.
// Runs every frame (not only while the panel is open) so closing the panel cannot strand a job.
void App::PumpCompareExport(IPlatform& platform)
{
    static const char* kTitle = "Exporting Memory Diff";
    if (mOpenCompareExport)
    {
        mOpenCompareExport = false;
        ImGui::OpenPopup(kTitle);
    }
    if (mCompareExport)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(8);
        bool done = false;
        do { done = mCompareExport->Step(mCompareExportSink, 8192); }
        while (!done && std::chrono::steady_clock::now() < until);
        if (done)
        {
            const CsvResult result = mCompareExport->Result();
            mCompareExport.reset();
            if (result == CsvResult::Ok)
                ReportSave(platform.SaveFile(mCompareExportName.c_str(), mCompareExportSink.text.data(),
                                             mCompareExportSink.text.size()), mCompareExportName, &platform);
            else
            {
                mOperationStatus = "Could not export the memory diff.";
                mOperationError = true;
                mLog.Error(mOperationStatus + " The written line count did not match the diff.");
            }
            mCompareExportSink.text = std::string();
        }
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        // Draw-only: the job finishing (or being dropped by a session reset) is what closes this.
        if (!mCompareExport)
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            ImGui::Text("Writing %s", mCompareExportName.c_str());
            ImGui::ProgressBar(mCompareExport->Progress(), ImVec2(360, 0));
            if (ImGui::Button("Cancel", ImVec2(90, 0)))
            {
                CancelCompareExport();
                ImGui::CloseCurrentPopup();
                mOperationStatus = "Memory diff export cancelled; nothing was written.";
                mOperationError = false;
                mLog.Info(mOperationStatus);
            }
        }
        ImGui::EndPopup();
    }
}

// Carry out what a context-menu choice in the Memory Compare panel asked for, through the same
// components the rest of the app uses.
void App::HandleCompareRequest(const MemoryComparePanel::Request& req, IPlatform& platform)
{
    using Action = MemoryComparePanel::Action;
    const CompareMarkers::Slot slot = req.side == MemoryComparePanel::Side::A ? CompareMarkers::A : CompareMarkers::B;
    switch (req.action)
    {
    case Action::GoToFrame:
        ScrubToFrame(CompareDiffSideFrame(slot));
        break;
    case Action::GoToMemory:
        // A detached side has no frame to go to: the Memory tab then shows the current frame.
        ScrubToFrame(CompareDiffSideFrame(slot));
        mHexEditor.GoTo(BusAddress(req.ref));
        mPanels.hexEditor = true;
        break;
    case Action::AddWatch:
        AddAddressWatch("diff", BusAddress(req.ref),
                        req.size >= 4 ? WatchType::U32 : req.size >= 2 ? WatchType::U16 : WatchType::U8);
        break;
    case Action::BreakOnWrite:
        mBreakpoints.AddMemory(BusAddress(req.ref), req.size, BpKind::MemWrite);
        mPanels.breakpoints = true;
        break;
    case Action::ViewInAssembly:
        mAssemblyPanel.GoTo(mAssemblyPanel.Cpu(), BusAddress(req.ref));
        mPanels.assembly = true;
        break;
    case Action::ExportDiff:
        ExportCompareDiff(req);
        break;
    }
}

bool App::RefreshScrubContext()
{
#ifdef SE_ENABLE_LIVE
    // What is shown is a FRAME, not an index (see ScrubState.h): the ring evicts from the front, so
    // the same frame moves to a lower index while the view is up, and the worker may still be
    // publishing frames just after a pause. The plan follows the frame; staged edits go by frame number.
    const uint64_t wantFrame = mScrubTargetFrame;
    mScrubTargetFrame = 0;
    const ScrubPlan plan = PlanScrub(mRecorder, mScrubContext != nullptr, mScrubIndex, mScrubShownIndex,
                                     mScrubShownFrame, wantFrame, mScrubEdited);
    if (plan.kind == ScrubPlan::Nothing)
    {
        return false;
    }
    if (plan.kind == ScrubPlan::Keep)
    {
        mScrubIndex = mScrubShownIndex = plan.index;   // same frame, wherever the ring put it now
        return true;
    }

    se_data_source ds;
    bool selected = false;
    if (plan.kind == ScrubPlan::SelectFrame)
    {
        // A navigation (Go to A/B, Go to Memory) names its frame by number: found and decompressed
        // under one recorder lock, and refused if it has left. The view then falls back to live,
        // like any other refused Select.
        size_t found = 0;
        selected = mRecorder.SelectFrame(plan.frame, &found, &ds);
        if (!selected)
        {
            mCompareStatus = "That frame has left the rewind history, so it could not be shown.";
            mScrubShownIndex = -1;
            mScrubShownFrame = 0;
            return false;
        }
        mScrubIndex = static_cast<int>(found);
    }
    else
    {
        mScrubIndex = plan.index;
    }

    // Select decompresses the frame into the recorder's scratch. The scrub context
    // is created once; its copied data source keeps the recorder's callbacks + user
    // pointer, so a later Select + se_begin_frame re-renders any frame exactly.
    if (!selected && !mRecorder.Select(static_cast<size_t>(mScrubIndex), &ds))
    {
        // Select refused the frame. Name it in the Log and fall back to live, rather than
        // leaving the user to wonder why scrubbing stopped.
        const uint64_t bad = mRecorder.FrameNumber(static_cast<size_t>(mScrubIndex));
        mLog.Error("Rewind: recorded frame " + std::to_string(bad) +
                       " could not be decompressed; returning to the live view",
                   static_cast<uint32_t>(bad));
        // The scratch now holds a half-decoded frame, so the "already showing this frame"
        // shortcut must not believe it is showing anything: without this, scrubbing back
        // to the last good index would take that shortcut and skip the Select that reloads it.
        mScrubShownIndex = -1;
        mScrubShownFrame = 0;
        mScrubShownTimeline = 0;
        return false;
    }
    // The context is being rebuilt from the recording: lay this frame's own edits (and only its own)
    // back over it, so it shows them however the user got here. A frame with none shows the recording.
    // The edits stay in the store whatever happens to the context. (A frame kept as it is never gets
    // here: PlanScrub says Keep.)
    const FrameKey builtKey{ mRecorder.SelectedFrameTimeline(), mRecorder.SelectedFrameNumber() };
    const FrameEdits* builtEdits = mEdits.Find(builtKey);
    if (builtEdits) mRecorder.OverlaySelected(*builtEdits);
    mScrubEdited = false;
    if (!mScrubContext)
    {
        se_config cfg;
        cfg.abi_version = SE_ABI_VERSION;
        cfg.reserved = 0;
        mScrubContext = se_create(&ds, &cfg);
        if (!mScrubContext)
        {
            return false;
        }
    }
    se_begin_frame(mScrubContext);
#if SE_ENABLE_DECOMPILER
    // The frame as recorded: what the decompiler's view of it is keyed as, until it is edited.
    mScrubBaseSerial = mScrubSeenSerial = se_derive_serial(mScrubContext);
    mScrubViewSerial = builtEdits ? ++mScrubEditCounter : 0;   // an edited frame is not "as recorded"
#endif
    mScrubShownIndex = mScrubIndex;
    mScrubShownFrame = builtKey.frame;
    mScrubShownTimeline = builtKey.timeline;
    mMemBackend.NoteSourceChanged();   // same context, different frame: in-flight edits are void
    return true;
#else
    return false;
#endif
}

#ifdef SE_ENABLE_LIVE
// The emulator handed us a savestate block for a frame. It goes to the ring for rewind, and
// to the slot tracker for Save State -- the ring only keeps blocks for frames it captured
// (so, only while recording), which is not a precondition the save-state slots should have.
void App::OnStateBlock(void* user, uint8_t kind, uint32_t frame, uint32_t base,
                       uint32_t fullLen, uint32_t epoch, const uint8_t* payload, uint32_t len)
{
    App* app = static_cast<App*>(user);
    // A state load makes the emulator carry on from an earlier frame number, so the frames it
    // goes on to emulate reuse the numbers of the ones just discarded. A block sent before the
    // load (in flight, or waiting in the driver) would match by number and attach the abandoned
    // timeline's state to the new one's frames. The emulator stamped it with how many loads it had
    // settled when it captured the state, which is below the count this load will make.
    if (epoch < app->mBlockEpochFloor) return;
    app->mRecorder.AttachStateBlock(frame, kind, base, fullLen, payload, len);
    app->mStateSlots.OnBlock(frame, kind, base, fullLen, payload, len);
}

// Recorder's scrub write-sink: an edit was made against the scrubbed frame.
size_t App::OnScrubEdit(void* user, int isSound, uint32_t addr, const uint8_t* bytes, size_t len)
{
    return static_cast<App*>(user)->RecordPendingEdit(isSound, addr, bytes, len);
}

size_t App::RecordPendingEdit(int isSound, uint32_t addr, const uint8_t* bytes, size_t len)
{
    // Tag with the frame the written-to context actually displays, not where the slider points:
    // a transport action earlier in this same frame may already have moved mScrubIndex while the
    // panels still draw (and commit to) the old frame. Tagged with the new frame, that edit
    // would pass the "belongs to this frame" test and replay onto the wrong rewind target.
    // Each frame has its own set, so an edit here can never join, replace or clear another frame's.
    // 0 (refused: the store is full) keeps the edit off the screen too, so the view never shows
    // what Play From Here would not replay.
    //
    // What the frame shows at these bytes right now is what the recording holds, except where the frame
    // already has an edit (which remembers its own original): the sink runs before the context takes
    // the write, so the scrub context still holds the old bytes. That is how a write of the recorded
    // value is recognised as no edit at all (FrameEdits::Add). Read from the context, not the
    // recorder's scratch: the scratch has this frame's edits laid over it.
    std::vector<uint8_t> shown(len);
    size_t got = 0;
    if (mScrubContext)
    {
        if (isSound)
            got = se_read_vram(mScrubContext, SE_VRAM_KIND_SOUND_RAM, addr, shown.data(), len);
        else
        {
            ContextBackend reader(&mScrubContext);
            for (size_t off = 0; off < len;)
            {
                const uint32_t n = static_cast<uint32_t>((std::min)(len - off, size_t(0x10000)));
                const MemoryReadResult r = reader.ReadOne(addr + static_cast<uint32_t>(off), n);
                if (!r.success || r.bytes.size() != n) break;
                std::copy(r.bytes.begin(), r.bytes.end(), shown.begin() + static_cast<std::ptrdiff_t>(off));
                off += n;
                got = off;
            }
        }
    }
    if (got != len)
    {
        // Cannot happen for a range the context accepted; refused rather than kept with a guessed original.
        mLog.Warn("Could not read the recorded bytes this edit replaces; it was not kept.");
        return 0;
    }
    const size_t taken = mEdits.Record(ShownFrameKey(), isSound != 0, addr, bytes, len, shown.data());
    if (taken == 0)
        mLog.Warn("Edits on recorded frames are at their size limit; this edit was not kept.");
    return taken;
}

// The user discarded this frame's edits (Memory panel's Revert, the scrub bar's menu). The context still
// shows them, so it is rebuilt from the recording, exactly as when the frame's edits are dropped by
// eviction; the rebuild also moves the source id, which every open view reads as "my data changed".
bool App::RevertShownFrameEdits()
{
    if (!mbScrubbing || !mEdits.Drop(ShownFrameKey())) return false;
    mScrubEdited = true;
    mCallStackDirty = true;   // a stack scanned from the edited memory is not the recorded frame's
    mAssemblyPanel.ClearNotice();   // its "Wrote ... Kept on recorded frame" is no longer true
    return true;
}

// Edits live exactly as long as their frame is in the recording. Eviction happens on the recorder's
// worker thread, so a callback from it would race this thread's store; instead the store is checked
// against the ring here, once per UI frame, which also backstops any path that discards frames
// without saying so. A frame is matched by number AND timeline, so a number the ring reuses after a
// rewind is a different frame and finds none of the old one's edits.
void App::ReconcileFrameEdits()
{
    if (!mEdits.Any()) return;
    const bool shownHad = mEdits.Has(ShownFrameKey());
    mEdits.Retain([this](const FrameKey& k) { return mRecorder.HasFrame(k.frame, k.timeline); });
    // The context may still show edits the store no longer holds: rebuild it from the recording.
    if (shownHad && !mEdits.Has(ShownFrameKey())) mScrubEdited = true;
}

void App::ClearAllEdits()
{
    if (mEdits.Has(ShownFrameKey())) mScrubEdited = true;
    mEdits.Clear();
}

double App::RecorderCapacityMB() const
{
    // Estimated capacity at the current history length: the per-frame average (falling back to
    // kEstBytesPerFrame before any frame is captured) times the configured frame budget. Shared
    // by the transport footprint readout and the Recording Settings "Estimated maximum".
    const size_t frames = mRecorder.Count();
    const double perFrame = frames ? static_cast<double>(mRecorder.BytesUsed()) / frames
                                   : kEstBytesPerFrame;
    return perFrame * mRecordSeconds * kFramesPerSecond / (1024.0 * 1024.0);
}
#endif

// Toolbar "Layers" dropdown — the VDP1/VDP2 visibility toggles that used to live in the
// docked Layer Controls panel. Drawn inline in the toolbar; opens a popup of checkboxes.
void App::DrawLayersMenu()
{
    if (ImGui::Button("Layers")) ImGui::OpenPopup("##layers_menu");
    ImGui::SetItemTooltip("Show/hide VDP1 sprite overlays and VDP2 background layers");
    if (ImGui::BeginPopup("##layers_menu"))
    {
        ImGui::SeparatorText("VDP1 (Sprites)");
        CheckboxU8("Sprites", &mRenderOpts.show_vdp1_sprites);
        CheckboxU8("Wireframe", &mRenderOpts.show_wireframe);
        CheckboxU8("Bounding Boxes", &mRenderOpts.show_bounding_boxes);
        CheckboxU8("Object Numbers", &mRenderOpts.show_object_numbers);

        ImGui::SeparatorText("VDP2 (Background)");
        CheckboxU8("NBG0 (Scroll A)", &mRenderOpts.show_layer[SE_LAYER_NBG0]);
        CheckboxU8("NBG1 (Scroll B)", &mRenderOpts.show_layer[SE_LAYER_NBG1]);
        CheckboxU8("NBG2 (Scroll C)", &mRenderOpts.show_layer[SE_LAYER_NBG2]);
        CheckboxU8("NBG3 (Scroll D)", &mRenderOpts.show_layer[SE_LAYER_NBG3]);
        CheckboxU8("RBG0 (Rotation)", &mRenderOpts.show_layer[SE_LAYER_RBG0]);
        CheckboxU8("Window", &mRenderOpts.show_window);
        CheckboxU8("Color Calculation", &mRenderOpts.show_color_calculation);
        CheckboxU8("Shadow / Highlight", &mRenderOpts.show_shadow_highlight);
        ImGui::EndPopup();
    }
}

// Debugger Watch Window — the panel owns its list/refresh; App just supplies the
// memory backend (served from the current context) and the expression resolver.
void App::DrawWatch(IPlatform& platform)
{
    uint32_t hexJump = 0;
    WatchPanel::ViewAsStructRequest viewAsStruct;
    mWatchPanel.Draw(mMemBackend, mExprResolver, platform, mBreakpoints,
                     ImGui::GetIO().DeltaTime, &hexJump, &viewAsStruct);
    // "View in Memory": go there AND show the panel, as every other "View in Memory" does -- a closed Memory panel
    // used to stay closed, so the item seemed to do nothing.
    if (hexJump != 0) { mHexEditor.GoTo(hexJump); mPanels.hexEditor = true; }
    if (viewAsStruct.pending)
    {
        mStructPanel.RequestViewAt(viewAsStruct.address, viewAsStruct.label);
        mPanels.structs = true;   // it draws from the next frame and takes focus then
    }
}

// Structs window — persisted struct views over memory. Same arguments as Watch: the memory backend, the
// expression resolver, the platform's file dialogs and the breakpoint manager (for "Break on ...").
void App::DrawStructs(IPlatform& platform)
{
    uint32_t hexJump = 0;
    StructPanel::WatchRequest watchReq;
    mStructPanel.Draw(mMemBackend, mExprResolver, platform, mBreakpoints,
                      ImGui::GetIO().DeltaTime, &hexJump, &watchReq);
    if (hexJump != 0) { mHexEditor.GoTo(hexJump); mPanels.hexEditor = true; }   // "View in Memory", as Watch's
    if (watchReq.pending) mWatchPanel.AddWatch(watchReq.name, watchReq.expression, watchReq.type);

    // Autosave: the file is the user's only copy of their struct definitions, so a crash must not lose a session's
    // work. At most every 5 s; a refusal (a file that failed to load, a lock, a full disk) is logged once per message
    // and retried only at the same pace, and it clears when a save works again.
    if (mStructPanel.NeedsSave() && std::chrono::steady_clock::now() >= mStructSaveAt)
    {
        std::string err;
        if (mStructPanel.SaveSession(&err))
            mStructSaveLogged.clear();
        else if (err != mStructSaveLogged)
        {
            mStructSaveLogged = err;
            mLog.Error(err);
        }
        mStructSaveAt = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
}

// SH-2 Assembly — live disassembly around the master/slave PC. Reads CPU state +
// code from the current context (savestate or live) and renders via AssemblyPanel.
void App::DrawAssembly()
{
    AssemblyPanel::Request req;
#if SE_ENABLE_DECOMPILER
    mAssemblyPanel.SetOfferDecompile(true);
#endif
    mAssemblyPanel.SetBreakpointStop(mStepHalt.HaltActive(), mStepHalt.HaltCpu(), mStepHalt.HaltPc());
    // The same classification as the Call Stack strip's heading (StopBannerLabel), so the red row and
    // "BREAKPOINT HIT" / "STEPPED" always agree.
    mAssemblyPanel.SetHaltIsBreakpointHit(sfe::StopIsBreakpointHit(mStepHalt.HaltActive(), mHaltFromStep, mHaltDmaWatch,
                                                                   mHaltUserBp, mHaltWatchArmed));
    if (mStepHalt.HaltActive())
    {
        const StepOutDecision& out = StepOutOffer();   // the same decision as the Call Stack strip's
        mStepOutWhyTip = out.Ok() ? std::string() : out.WhyAsSentence();
        mAssemblyPanel.SetStepOutOffer(out.Ok(), out.Ok() ? nullptr : mStepOutWhyTip.c_str(), out.Ok() ? out.target.returnAddress : 0u);
    }
    mAssemblyPanel.SetRecordedFrame(sfe::RecordedFrameShown(ScrubViewUp() && Scrubbing(), ScrubShownFrame()));
    mAssemblyPanel.Draw(mContext, mMemBackend, mBreakpoints, mActions, mWatchPanel, mbLiveSource, req);
    // An in-place edit was written: the Log keeps the outcome (destination, old and new value, any warning) after the
    // panel's own one-line notice has faded.
    if (req.assembled)
    {
        if (req.asmNote.find("Warning:") != std::string::npos) mLog.Warn(req.asmNote);
        else                                                   mLog.Info(req.asmNote);
    }

    if (req.editTracepoint) OpenTracepointEditor(req.tpCpu, req.tpAddr);

    // "Run to Here" runs to the target through the step machinery's transient breakpoint, as Step
    // Over and Step Out do: it is retired when the CPU arrives and the halt reads STEPPED. It used
    // to add a user breakpoint, which then stayed on the row and labelled the arrival a breakpoint
    // hit (macOS run, Step 4). No-op without frame control.
    if (req.runTo && mbHasData && se_supports_frame_control(ControlContext()))
        RunToTransient(req.runToAddr, mAssemblyPanel.Cpu());
    // Run control mirrored into the panel header, resolved against the panel's CPU.
    if (req.continueRun) Continue();
    if (req.stepInto) StepInto(mAssemblyPanel.Cpu());
    if (req.stepOver) StepOver(mAssemblyPanel.Cpu());
    if (req.stepOut)  StepOut(mAssemblyPanel.Cpu());

    if (req.viewHex) { mHexEditor.GoTo(req.hexAddr); mPanels.hexEditor = true; }   // "View Address in Memory"
    if (req.findInData) BeginByteSearch(std::move(req.findBytes), req.findLabel);
#if SE_ENABLE_DECOMPILER
    if (req.decompile)
    {
        mDecompilerPanel.ShowFunctionContaining(mAssemblyPanel.Cpu(), req.decompileAddr);
        mPanels.decompiler = true;
    }
    if (req.showPseudocode)
    {
        mDecompilerPanel.ShowInstruction(mAssemblyPanel.Cpu(), req.pseudoAddr);
        mPanels.decompiler = true;
    }
    if (req.exportKind != FunctionExportKind::None) BeginFunctionExport(req.exportKind, mAssemblyPanel.Cpu(), req.exportAddr);
#endif
}

#if SE_ENABLE_DECOMPILER
// The context on screen, for the SH-2 Pseudocode panel. Called after ScopedContextSwap, so on a
// scrubbed frame mContext IS that frame: its bytes, registers and frame number, never the live
// emulator's behind it.
DecompilerView App::BuildDecompilerView()
{
    DecompilerView v;
    if (!mbHasData || !mContext) return v;
    v.backend = &mMemBackend;
    v.bios = mBiosImage;
    v.biosPathHeld = !mBiosPath.empty();
    v.deriveSerial = se_derive_serial(mContext);
    v.frameNumber = se_frame_number(mContext);
    v.sourceId = mMemBackend.SourceId();
    for (int cpu = 0; cpu < 2; ++cpu) v.haveRegs[cpu] = se_get_sh2_regs(mContext, cpu, &v.regs[cpu]) == SE_OK;
#ifdef SE_ENABLE_LIVE
    if (mbScrubbing && mScrubContext && mContext == mScrubContext)
    {
        v.kind = DecompViewKind::Scrub;
        v.sourceLabel = "recorded frame";
        v.frameNumber = mScrubShownFrame;
        // Stable per recording, so returning to a frame finds its cached result (see App.h).
        v.sourceId = 0x5343525542000000ull ^ mScrubTimeline;
        if (v.deriveSerial != mScrubSeenSerial)
        {
            mScrubSeenSerial = v.deriveSerial;
            mScrubViewSerial = v.deriveSerial == mScrubBaseSerial ? 0 : ++mScrubEditCounter;
        }
        v.deriveSerial = mScrubViewSerial;
        return v;
    }
#endif
    if (mbLiveSource)
    {
        // The serial moves on every capture, a paused emulator's included, over the same bytes: the
        // panel would take each for a new question (A1-7). Only an edit or new content moves this one.
        v.deriveSerial = mLiveCaptures.Apply(mContext, v.deriveSerial);
        const bool still = mbPaused || mStepHalt.HaltActive();
        v.kind = still ? DecompViewKind::LivePaused : DecompViewKind::LiveRunning;
        v.sourceLabel = still ? "live, paused" : "live, running";
#ifdef SE_ENABLE_LIVE
        // A timed-out or unconfirmable restore still leaves the captured state unresolved.
        // Independently selected scrub captures returned above remain inspectable.
        const InspectionReadiness readiness = InspectionReadinessFor(true, mRestoreOutstanding, mRestoreUnconfirmable);
        v.inspectionReady = readiness.ready;
        v.inspectionReason = readiness.reason;
#endif
    }
    else
    {
        v.kind = DecompViewKind::Static;
        v.sourceLabel = "dump / savestate";
    }
    return v;
}

void App::UpdateDecompiler(IPlatform& platform)
{
    if (!mDecompilerRunner)
    {
        if (mPanels.decompiler) mDecompilerPanel.DrawUnavailable(&mPanels.decompiler, mDecompilerUnavailable);
        return;
    }
    const DecompilerView view = BuildDecompilerView();
    DecompilerInputs in;
    in.names = &mFunctionNames.All();
    in.namesGeneration = mFunctionNames.Generation();
    in.bounds = &mFunctionBounds;
    in.comments = &mAssemblyPanel.UserComments();
    in.callSites = [this](const decomp::SnapshotKey& snap, std::set<uint32_t>& out) {
        for (int cpu = 0; cpu < 2; ++cpu)
        {
            const CallStackOrigin& o = mCallStackOrigin[cpu];
            if (!o.valid || o.sourceId != snap.sourceId || o.deriveSerial != snap.deriveSerial ||
                o.frameNumber != snap.frameNumber)
                continue;
            for (const CallStackFrame& fr : mCallStack.Frames(cpu))
                if (fr.functionKnown) out.insert(fr.functionAddress);
        }
    };
    in.callSitesRevision = mCallStackRevision;
    mDecompilerPanel.Update(view, *mDecompilerRunner, in, mPanels.decompiler);
    PumpFunctionExport(platform);
    if (!mPanels.decompiler) return;

    DecompilerPanel::Request req;
    mDecompilerPanel.Draw(&mPanels.decompiler, view, *mDecompilerRunner, in, req);
    if (req.jumpAssembly) { mAssemblyPanel.GoTo(req.cpu, req.addr); mPanels.assembly = true; }
    if (req.viewHex) { mHexEditor.GoTo(req.hexAddr); mPanels.hexEditor = true; }
    if (req.showRegisters)
    {
        mRegSh2Cpu = RegistersWindowCpu(req.cpu);
        mPanels.registers = true;
        mSelectSh2RegTab = true;
        mFocusRegisters = true;
    }
    if (req.addWatch)
    {
        // The panel has validated a complete captured WRAM location and canonicalized it.
        // This is a fixed-address Watch under its ordinary current-view refresh semantics.
        mWatchPanel.AddWatch(req.watchLabel, WatchExpressionFor(req.watchAddress), req.watchType);
        mPanels.watch = true;
    }
    if (req.rename)
    {
        mRenameAddr = req.renameAddr;
        std::snprintf(mRenameBuf, sizeof(mRenameBuf), "%s", mFunctionNames.UserName(req.renameAddr).c_str());
        mRenameOpen = true;
    }
    if (req.boundsChanged)
    {
        std::string why;
        if (!mFunctionBounds.Save(WorkFilePath(decomp::FunctionBounds::kDefaultFile), &why))
            mLog.Error(why);   // begins with its subject (A9-51)
    }
    if (req.settingsChanged) mSettingsDirty = true;
    if (req.chooseBios)
    {
        std::string path;
        if (platform.OpenFileDialogFiltered(path, "Saturn BIOS image", "bin,rom") && LoadBiosImage(path))
        {
            mBiosPath = path;
            mSettingsDirty = true;
        }
    }
    // Same path, possibly other bytes: hashed again. A file that no longer loads leaves no image: the one held was read from
    // bytes the file no longer has, and the panel went on labelling it with the path (A9-9). The path stays, so the next
    // Reload (or start) tries it again.
    if (req.reloadBios && !LoadBiosImage(mBiosPath)) mBiosImage.reset();
    if (req.clearBios)
    {
        mBiosImage.reset();
        mBiosPath.clear();
        mSettingsDirty = true;
    }
}

void App::FailFunctionExport(FunctionExportKind kind, uint32_t addr, const std::string& why)
{
    char b[64];
    std::snprintf(b, sizeof b, "%s (function containing %08X): ", FunctionExportLabel(kind), addr);
    mOperationStatus = b + why;
    mOperationError = true;
    mLog.Error(mOperationStatus);
}

void App::BeginFunctionExport(FunctionExportKind kind, int cpu, uint32_t addr)
{
    if (!mDecompilerRunner)
    {
        FailFunctionExport(kind, addr, "the decompiler is not available" + (mDecompilerUnavailable.empty() ? std::string() : ": " + mDecompilerUnavailable));
        return;
    }
    mPendingExport.kind = kind;
    mPendingExport.cpu = cpu;
    mPendingExport.addr = addr;
    mDecompilerPanel.RequestExport(cpu, addr);
    mPanels.decompiler = true;
    char b[96];
    std::snprintf(b, sizeof b, "Exporting the function containing %08X: waiting for the decompiler...", addr);
    mOperationStatus = b;
    mOperationError = false;
}

void App::PumpFunctionExport(IPlatform& platform)
{
    DecompilerPanel::ExportOutcome outcome;
    if (!mDecompilerPanel.TakeExportOutcome(outcome)) return;
    const PendingFunctionExport job = mPendingExport;
    mPendingExport = PendingFunctionExport();
    if (job.kind == FunctionExportKind::None) return;
    if (!outcome.ok) return FailFunctionExport(job.kind, job.addr, outcome.error);

    // The outcome owns what it settled on: the panel may have captured or navigated since.
    const decomp::DecompileResult& shown = outcome.result;
    FunctionExportInfo info;
    info.name = shown.name;
    info.entry = shown.entry;
    info.cpu = job.cpu;
    info.source = outcome.source;
    info.frame = shown.key.frameNumber;
    std::string text, why;
    if (job.kind == FunctionExportKind::Pseudocode)
        text = FormatDecompiledExport(info, outcome.text);
    else
    {
        // The bytes come from the snapshot the decompiler ran on, so the listing is the code its flow ranges describe, at the
        // frame the header names -- not the live memory, which may have moved on since.
        const decomp::MemorySnapshot* snap = outcome.snapshot.get();
        const ExportMemoryReader read = [snap](uint32_t a, uint32_t n, std::vector<uint8_t>& out, std::string& err) {
            out.resize(n);
            return snap->Read(a, out.data(), n, &err);
        };
        if (!snap) why = "the memory it was decompiled from is no longer held";
        if (!snap || !FormatSh2FunctionListing(info, shown.flowBlockRanges, read, &mAssemblyPanel.UserComments(), text, why))
            return FailFunctionExport(job.kind, job.addr, why);
    }
    const std::string file = FunctionExportFileName(info, job.kind);
    ReportSave(platform.SaveFile(file.c_str(), text.data(), text.size()), file, &platform);
}

// Read and hash a BIOS image once, here; the panel's per-frame key uses the stored hash (A1).
bool App::LoadBiosImage(const std::string& path)
{
    decomp::BiosLoadResult loaded = decomp::LoadBiosImageFile(path);
    if (!loaded.image)
    {
        mLog.Error("Decompiler: " + loaded.error);
        return false;
    }
    mBiosImage = std::move(loaded.image);
    mLog.Info("Decompiler: BIOS image " + path + " mapped at 0x00000000");
    return true;
}
#endif

// --- Tracepoints / structured Log (Execution Actions, Phase 1) -------------------

namespace
{
// IFormatContext over the current core context: registers via se_get_sh2_regs, memory
// via the debugger backend (big-endian). Used for the editor's live preview + Test Fire
// (and, later, for formatting values the emulator captures at a tracepoint hit).
struct ContextFormat : sfe::IFormatContext
{
    se_context*         ctx = nullptr;
    sfe::IMemoryBackend* backend = nullptr;
    int                 cpu = 0;
    uint32_t            frame = 0;
    se_sh2_regs         regs{};
    bool                haveRegs = false;

    bool GetValue(const std::string& n, uint32_t& o) const override
    {
        if (n == "frame") { o = frame; return true; }
        if (n == "cycle") { o = 0; return true; }         // not exposed yet
        if (!haveRegs) return false;
        // Sh2RegInfo owns the register vocabulary, so a register added there is recognised
        // here too. It also matches whole names only: the std::atoi this replaced accepted
        // "r1x" as r1, which made the preview resolve a template FormatValidate rejects.
        const int i = sfe::Sh2RegIndexFromName(n);
        if (i >= 0) { o = sfe::Sh2RegValue(regs, i); return true; }
        return false;
    }
    bool ReadMem(uint32_t a, uint32_t sz, uint32_t& o) const override
    {
        if (!backend) return false;
        std::vector<sfe::MemoryReadRequest> reqs{{a, sz}};
        auto res = backend->ReadMemoryBatch(reqs);
        if (res.empty() || !res[0].success || res[0].bytes.size() < sz) return false;
        uint32_t v = 0;
        for (uint32_t i = 0; i < sz; ++i) v = (v << 8) | res[0].bytes[i];   // big-endian
        o = v;
        return true;
    }
    bool ReadString(uint32_t a, std::string& o, size_t maxLen) const override
    {
        for (size_t i = 0; i < maxLen; ++i)
        {
            uint32_t b = 0;
            if (!ReadMem(a + static_cast<uint32_t>(i), 1, b) || b == 0) break;
            o.push_back((b >= 0x20 && b < 0x7F) ? static_cast<char>(b) : '.');
        }
        return !o.empty();
    }
};

// Snapshot 'cpu's live registers + memory into a ContextFormat (the one place this wiring
// lives, shared by FormatAgainstContext and EvalCondition).
ContextFormat MakeLiveContext(se_context* ctx, sfe::IMemoryBackend* backend, int cpu)
{
    ContextFormat fc;
    fc.ctx = ctx;
    fc.backend = backend;
    fc.cpu = cpu;
    fc.frame = static_cast<uint32_t>(se_frame_number(ctx));
    fc.haveRegs = se_get_sh2_regs(ctx, cpu, &fc.regs) == SE_OK;
    return fc;
}
}  // namespace

std::string App::FormatAgainstContext(const std::string& tmpl, int cpu)
{
    if (!mbHasData || !mContext) return std::string();
    ContextFormat fc = MakeLiveContext(mContext, &mMemBackend, cpu);
    return FormatEvaluate(tmpl, fc);
}

// Evaluate a breakpoint/tracepoint guard against 'cpu's current registers + memory.
// Empty guard, or no live data, is treated as true (never blocks a stop / drops a log).
bool App::EvalCondition(const std::string& cond, int cpu)
{
    if (cond.empty()) return true;
    if (!mbHasData || !mContext) return true;
    ContextFormat fc = MakeLiveContext(mContext, &mMemBackend, cpu);
    return ConditionEval(cond, fc);
}

// Read and decode the instruction at 'pc' (false when memory is unreadable).
bool App::FetchSh2Instruction(uint32_t pc, DisassembledInstruction& ins)
{
    auto res = mMemBackend.ReadMemoryBatch({{pc, 2}});
    if (res.empty() || !res[0].success || res[0].bytes.size() != 2) return false;
    ins = Sh2DecodeAt(pc, res[0].bytes.data(), 2);
    return true;
}

// Which memory watchpoints could be behind a halt at 'pc' on 'cpu': those whose range the stopping
// instruction may touch. When the instruction cannot be read, every enabled watchpoint counts. The
// registers and instruction are fetched on the first watchpoint asked about, so a halt with no
// memory watchpoint armed (the common case) does neither.
BreakpointManager::WatchCauses App::WatchCausesAtHalt(int cpu, uint32_t pc)
{
    se_sh2_regs regs{};
    DisassembledInstruction ins;
    enum { Unfetched, Fetched, Failed } state = Unfetched;
    return mBreakpoints.WatchCausesFor([&](uint32_t addr, uint32_t size, bool rd, bool wr) {
        if (state == Unfetched)
            state = (mbHasData && mContext && se_get_sh2_regs(mContext, cpu, &regs) == SE_OK &&
                     FetchSh2Instruction(pc, ins)) ? Fetched : Failed;
        return state == Failed || Sh2MayAccessRange(ins, regs, addr, size, rd, wr);
    });
}

// Record a data-watchpoint hit: the instruction at 'pc' on 'cpu' just touched a watched
// address. Reconstruct that CPU's call stack from the halted registers (exact at this PC)
// and file it into the access log, which dedups by instruction and keeps a hit count.
void App::RecordAccess(int cpu, uint32_t pc)
{
    std::vector<CallStackFrame> frames;
    se_sh2_regs regs{};
    if (mbHasData && mContext && se_get_sh2_regs(mContext, cpu, &regs) == SE_OK)
    {
        CallStack cs;
        BuildCallStack(cpu, regs, cs);   // prefers the ● Confirmed shadow stack, like the panel
        frames = cs.Frames(cpu);
    }
    // Decode the accessing instruction once, here, so the panel doesn't re-read + re-decode
    // it every frame.
    std::string insn;
    DisassembledInstruction ins;
    if (FetchSh2Instruction(pc, ins))
        insn = ins.Mnemonic + (ins.Operands.empty() ? "" : " " + ins.Operands);
    const uint32_t frame = (mbHasData && mContext)
                               ? static_cast<uint32_t>(se_frame_number(mContext)) : 0;
    mAccessLog.Record(pc, cpu, frame, std::move(insn), std::move(frames));
}

// Push the Log-type tracepoints to the emulator when the set changes (v8). Serializes
// each as a 16-byte descriptor {id,cpu,address,flags}; the emulator traps those PCs.
void App::SyncTracepointsToLive()
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource) { return; }
    if (mActions.Generation() == mLastTpGeneration) { return; }
    mLastTpGeneration = mActions.Generation();
    std::vector<uint8_t> descs;
    auto w32 = [&](uint32_t v) {
        descs.push_back(v & 0xFF); descs.push_back((v >> 8) & 0xFF);
        descs.push_back((v >> 16) & 0xFF); descs.push_back((v >> 24) & 0xFF);
    };
    // The emulator holds at most SE_LIVE_MAX_TRACE_DESCS descriptors, and a disabled one takes a
    // place like any other. Past that the rest would be dropped without a word, so send the enabled
    // ones first (they are the ones that must fire) and say how many did not fit.
    std::vector<const ExecutionAction*> logs;
    for (const ExecutionAction& a : mActions.All())
        if (a.type == ActionType::Log) logs.push_back(&a);
    std::stable_partition(logs.begin(), logs.end(),
                          [](const ExecutionAction* a) { return a->enabled; });
    const uint32_t dropped =
        logs.size() > SE_LIVE_MAX_TRACE_DESCS
            ? static_cast<uint32_t>(logs.size()) - SE_LIVE_MAX_TRACE_DESCS : 0u;
    if (dropped) logs.resize(SE_LIVE_MAX_TRACE_DESCS);
    uint32_t count = 0;
    for (const ExecutionAction* ap : logs)
    {
        const ExecutionAction& a = *ap;
        w32(static_cast<uint32_t>(a.id));
        w32(static_cast<uint32_t>(a.cpu));
        w32(a.address);
        // The repeat policy rides in the flags word (SE_LIVE_TP_* in SeLiveProtocol.h): the
        // emulator applies it where the instruction runs, unless there is a condition -- which only
        // we can evaluate -- in which case it forwards every execution and we count the ones whose
        // condition held. An emulator older than v21 ignores these bits, and AcceptHit counts for it.
        uint32_t flags = a.enabled ? SE_LIVE_TP_ENABLED : 0u;
        flags |= (static_cast<uint32_t>(a.rearm) << SE_LIVE_TP_REARM_SHIFT) & SE_LIVE_TP_REARM_MASK;
        if (!a.condition.empty())                                  flags |= SE_LIVE_TP_GUARDED;
        else if (a.repeat == RepeatMode::Once)                     flags |= SE_LIVE_TP_ONCE;
        else if (a.repeat == RepeatMode::EveryN && a.repeatN > 1)
            flags |= static_cast<uint32_t>(a.repeatN) << SE_LIVE_TP_EVERY_SHIFT;
        w32(flags);
        ++count;
    }
    se_live_set_tracepoints(&mDataSource, descs.data(), count);
    if (dropped > 0)
    {
        char msg[160];
        std::snprintf(msg, sizeof msg,
                      "Tracepoints: the emulator holds at most %u; %u not installed "
                      "(enabled ones are installed first). Remove some to free places.",
                      SE_LIVE_MAX_TRACE_DESCS, dropped);
        mLog.Warn(msg);
    }
#endif
}

// Categorize a diagnostic line the emulator glue sent us. The controller trace (what the
// glue received, how the SMPC translated it, what the pad ended up with, and the host's
// own keypresses) is high-volume and only interesting when chasing an input problem, so
// it goes to LogCategory::Input, which the Log panel hides until the INPUT chip is on.
// Matching on the line's prefix keeps the wire protocol a plain string — the emulator
// side stays free of category plumbing.
static LogCategory EmulatorLogCategory(const char* line)
{
    static const char* const kInputPrefixes[] = {
        "host input:", "glue recv:", "SMPC inject:", "pad merge:", "port 1:", "port 2:",
    };
    for (const char* p : kInputPrefixes)
        if (std::strncmp(line, p, std::strlen(p)) == 0) return LogCategory::Input;
    return LogCategory::Info;
}

// Pull fired tracepoint events from the driver and format each into a Log entry. The
// message is formatted here from the event's CAPTURED registers (memory derefs read
// the latest snapshot — up to ~1 frame stale, fine for RE logging).
void App::DrainTraceEvents()
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource) { return; }
    se_live_event evs[64];
    const uint32_t serverVersion = se_live_server_version(&mDataSource);
    for (;;)
    {
        const uint32_t n = se_live_poll_events(&mDataSource, evs, 64);
        for (uint32_t i = 0; i < n; ++i)
        {
            const se_live_event& e = evs[i];
            const ExecutionAction* a = mActions.Get(e.id);
            // Gone, or switched off -- including a fire-once one that has already fired, whose later
            // events were in flight before the emulator heard it had been disabled.
            if (!a || !a->enabled) continue;

            ContextFormat fc;
            fc.ctx = mContext;
            fc.backend = &mMemBackend;
            fc.cpu = static_cast<int>(e.cpu);
            fc.frame = e.frame;
            fc.haveRegs = true;
            for (int j = 0; j < 16; ++j) fc.regs.r[j] = e.regs[j];
            fc.regs.pc = e.regs[16]; fc.regs.pr = e.regs[17]; fc.regs.sr = e.regs[18];
            fc.regs.gbr = e.regs[19]; fc.regs.vbr = e.regs[20];
            fc.regs.mach = e.regs[21]; fc.regs.macl = e.regs[22];

            // Guard (Phase 3): a tracepoint with a condition only logs when it holds. The
            // registers are exact for this hit; memory derefs read the current snapshot.
            if (!a->condition.empty() && !ConditionEval(a->condition, fc)) continue;

            // The repeat policy (Once / Every N), over the executions that got this far. Applied by
            // the emulator for an unconditional tracepoint on a v21+ server, here otherwise.
            if (!mActions.AcceptHit(e.id, EmulatorAppliesRepeat(*a, serverVersion))) continue;
            if (!a->effects.writeToLog) continue;

            const std::string msg = FormatEvaluate(a->format, fc);
            std::vector<std::pair<std::string, std::string>> detail;
            char b[16];
            for (int j = 0; j < 16; ++j)
            { std::snprintf(b, sizeof(b), "%08X", e.regs[j]); detail.emplace_back("r" + std::to_string(j), b); }
            mLog.Tracepoint(e.frame, static_cast<int>(e.cpu), fc.regs.pc, msg, std::move(detail));
        }
        if (n < 64) break;   // drained
    }

    // Diagnostic log lines the emulator glue sent (v11+) -> Log window.
    char lines[16][SE_LIVE_LOG_LINE_LEN];
    for (;;)
    {
        const uint32_t n = se_live_poll_log(&mDataSource, &lines[0][0],
                                            SE_LIVE_LOG_LINE_LEN, 16);
        for (uint32_t i = 0; i < n; ++i)
            mLog.Push(EmulatorLogCategory(lines[i]), lines[i],
                      mContext ? static_cast<uint32_t>(se_frame_number(mContext)) : 0);
        if (n < 16) break;   // drained
    }
#endif
}

// Hardware events (SeHwEvents.h). The wanted mask is restated every frame -- the driver sends only a
// change and re-sends it after a reconnect -- and is 0 unless the source is live AND the server has the
// capability, so a session that never arms a chip never makes the emulator do any extra work.
// Events are live-only: nothing is stored in the recorded frames, so scrubbing history shows none.
void App::DrainHwEvents()
{
    HwChipStatus cs;
#ifdef SE_ENABLE_LIVE
    if (mbLiveSource)
    {
        cs.live = true;
        cs.capable = se_live_server_version(&mDataSource) >= SE_LIVE_MINVER_CAPS &&
                     (mLiveCaps & SE_LIVE_CAP_HW_EVENTS) != 0;
        se_live_set_hw_events(&mDataSource, cs.capable ? mLog.HwRequestMask() : 0u);
        if (cs.capable)
        {
            se_live_hw_status st;
            if (se_live_hw_status_get(&mDataSource, &st))
            {
                cs.statusValid = true;
                cs.applied = st.applied_mask;
                cs.supported = st.supported_mask;
            }
            se_live_hw_event evs[256];
            std::vector<LogEvent> batch;
            for (;;)
            {
                const uint32_t n = se_live_drain_hw_events(&mDataSource, evs, 256);
                batch.reserve(n * 2);
                for (uint32_t i = 0; i < n; ++i)
                {
                    const se_live_hw_event& e = evs[i];
                    if (e.lost_before) batch.push_back(FormatHwLost(e.lost_before, e.frame));
                    SeHwEvent rec;
                    rec.kind = e.kind; rec.source = e.source; rec.cpu = e.cpu; rec.flags = e.flags;
                    rec.frame = e.frame; rec.ts = e.ts; rec.pc = e.pc;
                    for (int k = 0; k < 4; ++k) rec.arg[k] = e.arg[k];
                    batch.push_back(FormatHwEvent(rec));
                }
                mLog.PushBatch(batch);   // one timestamp per drained batch
                if (n < 256) break;
            }
        }
    }
#endif
    mLog.SetHwStatus(cs);
}

void App::OpenTracepointEditor(int cpu, uint32_t addr)
{
    if (const ExecutionAction* existing = mActions.LogAt(cpu, addr))
    {
        mTpEdit = *existing;
        mTpEditNew = false;
    }
    else
    {
        mTpEdit = ExecutionAction{};
        mTpEdit.type = ActionType::Log;
        mTpEdit.cpu = cpu;
        mTpEdit.address = addr;
        mTpEdit.format = "PC={pc}";
        mTpEditNew = true;   // no existing action here -> OK must Add, not Update
    }
    mTpEditorOpen = true;   // one-shot: DrawTracepointEditor opens the popup next frame
}

void App::DrawTracepointEditor()
{
    if (mTpEditorOpen) { ImGui::OpenPopup("Tracepoint"); mTpEditorOpen = false; }
    ImGui::SetNextWindowSize(ImVec2(460.0f, 0.0f), ImGuiCond_Appearing);
    bool keepOpen = true;
    if (!ImGui::BeginPopupModal("Tracepoint", &keepOpen, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::Text("Instruction:  %s SH-2   %08X", mTpEdit.cpu ? "Slave" : "Master", mTpEdit.address);
    ImGui::Checkbox("Enabled", &mTpEdit.enabled);

    ImGui::SeparatorText("Output");
    char fbuf[256];
    std::snprintf(fbuf, sizeof(fbuf), "%s", mTpEdit.format.c_str());
    if (mTpFmtRefocus) { ImGui::SetKeyboardFocusHere(); mTpFmtRefocus = false; }
    ImGui::SetNextItemWidth(-FLT_MIN);
    // CallbackAlways lets us track the caret (for autocomplete) and re-seed the buffer
    // after a suggestion is chosen while the field wasn't focused.
    ImGui::InputTextWithHint("##fmt", "e.g. Dialogue ID = {r4}", fbuf, sizeof(fbuf),
        ImGuiInputTextFlags_CallbackAlways,
        [](ImGuiInputTextCallbackData* d) -> int {
            App* self = static_cast<App*>(d->UserData);
            if (self->mTpFmtForce)
            {
                d->DeleteChars(0, d->BufTextLen);
                d->InsertChars(0, self->mTpEdit.format.c_str());
                if (self->mTpFmtCursor > d->BufTextLen) self->mTpFmtCursor = d->BufTextLen;
                d->CursorPos = d->SelectionStart = d->SelectionEnd = self->mTpFmtCursor;
                self->mTpFmtForce = false;
            }
            self->mTpFmtCursor = d->CursorPos;
            return 0;
        }, this);
    mTpEdit.format = fbuf;
    // Context-filtered suggestion chips: shown while the caret sits inside a {token}.
    {
        FormatCompletion comp = FormatCompletions(mTpEdit.format, static_cast<size_t>(mTpFmtCursor));
        if (!comp.candidates.empty())
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 3));
            int shown = 0;
            for (const std::string& cand : comp.candidates)
            {
                if (shown >= 14) { ImGui::TextDisabled("..."); break; }
                if (shown) ImGui::SameLine();
                if (ImGui::SmallButton(cand.c_str()))
                {
                    // Replace the partial [start, start+length) with the full candidate.
                    std::string& f = mTpEdit.format;
                    size_t s = comp.start, l = comp.length;
                    if (s <= f.size())
                    {
                        if (s + l > f.size()) l = f.size() - s;
                        f = f.substr(0, s) + cand + f.substr(s + l);
                        mTpFmtCursor = static_cast<int>(s + cand.size());
                        mTpFmtForce = true;      // re-seed the InputText buffer + caret
                        mTpFmtRefocus = true;    // keep editing after the click
                    }
                }
                ++shown;
            }
            ImGui::PopStyleVar();
        }
    }
    const std::string err = FormatValidate(mTpEdit.format);
    if (!err.empty())
        ImGui::TextColored(ui::Color(ImVec4(0.95f, 0.5f, 0.4f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)), "! %s", err.c_str());
    else
    {
        const std::string prev = FormatAgainstContext(mTpEdit.format, mTpEdit.cpu);
        ImGui::TextDisabled("Preview: %s", (mbHasData ? prev : std::string("(no data loaded)")).c_str());
    }
    ImGui::TextDisabled("{r0-r15,pc,frame,...}  {r5:X8}  {*0x6034F20:u16}  {*r4:string}");

    ImGui::SeparatorText("Repeat");
    int rm = static_cast<int>(mTpEdit.repeat);
    ImGui::RadioButton("Every time", &rm, 0); ImGui::SameLine();
    ImGui::RadioButton("Once", &rm, 1);       ImGui::SameLine();
    ImGui::RadioButton("Every N", &rm, 2);
    mTpEdit.repeat = static_cast<RepeatMode>(rm);
    if (mTpEdit.repeat == RepeatMode::EveryN)
    {
        ImGui::SameLine(); ImGui::SetNextItemWidth(90.0f);
        ImGui::InputInt("N", &mTpEdit.repeatN);
        if (mTpEdit.repeatN < 1) mTpEdit.repeatN = 1;
    }

    ImGui::SeparatorText("Condition");
    char cbuf[128];
    std::snprintf(cbuf, sizeof(cbuf), "%s", mTpEdit.condition.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##cond", "optional, e.g. r0 == 5", cbuf, sizeof(cbuf)))
        mTpEdit.condition = cbuf;
    // Said here, as the Breakpoints panel says a guard's: a condition that does not parse, or names a value that does
    // not exist, fails open when the tracepoint fires (it logs every time), and nothing else would say so.
    {
        const std::string condErr = ConditionValidate(mTpEdit.condition);
        if (!condErr.empty())
            ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)), "! %s", condErr.c_str());
    }

    ImGui::SeparatorText("Actions");
    ImGui::Checkbox("Write to Log", &mTpEdit.effects.writeToLog);
    // Offered, greyed out, rather than hidden: the list is the roadmap. Nothing acts on these yet --
    // a tracepoint never pauses the emulator, takes a screenshot or runs a script -- so they cannot
    // be ticked, and the store drops them (ExecutionActions::Add/Update) in case an old file did.
    {
        bool unavailable = false;
        ImGui::BeginDisabled();
        ImGui::Checkbox("Pause Emulator", &unavailable);
        ImGui::Checkbox("Capture Screenshot", &unavailable);
        ImGui::Checkbox("Save Memory Snapshot", &unavailable);
        ImGui::Checkbox("Play Sound", &unavailable);
        ImGui::Checkbox("Run Script", &unavailable);
        ImGui::EndDisabled();
        ImGui::TextDisabled("Only logging is implemented; the other actions are not available yet.");
    }

    ImGui::Separator();
    // Test Fire: format against the current state and push a Log entry now, so the whole
    // tracepoint->format->log->jump path is exercisable without the emulator firing it.
    ImGui::BeginDisabled(!mbHasData || !err.empty());
    if (ImGui::Button("Test Fire"))
    {
        const std::string msg = FormatAgainstContext(mTpEdit.format, mTpEdit.cpu);
        std::vector<std::pair<std::string, std::string>> detail;
        se_sh2_regs r{};
        if (se_get_sh2_regs(mContext, mTpEdit.cpu, &r) == SE_OK)
        {
            char b[16];
            for (int i = 0; i < 16; ++i)
            { std::snprintf(b, sizeof(b), "%08X", r.r[i]); detail.emplace_back("r" + std::to_string(i), b); }
        }
        mLog.Tracepoint(static_cast<uint32_t>(se_frame_number(mContext)), mTpEdit.cpu,
                        mTpEdit.address, msg, std::move(detail));
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("OK", ImVec2(90, 0)))
    {
        if (mTpEditNew) mActions.Add(mTpEdit); else mActions.Update(mTpEdit);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::DrawLog()
{
    if (ImGui::Begin("Log"))
    {
        LogPanel::Request req;
        mLog.Draw(req);
        if (req.jumpAssembly) { mAssemblyPanel.GoTo(req.jumpCpu, req.jumpAddr); mPanels.assembly = true; }
        if (req.jumpHex)      { mHexEditor.GoTo(req.hexAddr); mPanels.hexEditor = true; }
    }
    ImGui::End();
}

// Human label for an action type (one entry today; grows as types are wired).
static const char* ActionTypeName(ActionType t)
{
    switch (t)
    {
        case ActionType::Log: return "Log";
    }
    return "?";
}

// Tracepoints / Execution Actions management table: every action attached to an
// instruction, with its location, type, output summary, and hit count, plus per-row
// enable / edit / jump-to-assembly / delete. Mirrors the "Assembly Actions" table in
// the mockup. The store is the same mActions the Assembly gutter + editor mutate, so
// this view stays in sync automatically; a live driver re-syncs on the next poll.
void App::DrawActions()
{
    if (ImGui::Begin("Tracepoints"))
    {
        const size_t n = mActions.Count();
        ImGui::Text("%zu tracepoint%s", n, n == 1 ? "" : "s");
        ImGui::SameLine();
        ImGui::BeginDisabled(n == 0);
        if (ImGui::SmallButton("Clear All")) ImGui::OpenPopup("ClearAllTps");
        ImGui::EndDisabled();
        if (ImGui::BeginPopup("ClearAllTps"))
        {
            ImGui::TextUnformatted("Remove all tracepoints?");
            if (ImGui::Button("Yes, clear")) { mActions.Clear(); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        if (n == 0)
        {
            ImGui::TextDisabled("No tracepoints. Right-click an instruction in SH-2");
            ImGui::TextDisabled("Assembly and choose \"Create Tracepoint...\".");
        }
        else
        {
            // Deferred mutations so we never edit the vector mid-iteration.
            uint64_t toRemove = 0, toEdit = 0;
            const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                       ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
            if (ImGui::BeginTable("tps", 6, tf))
            {
                ImGui::TableSetupColumn("On",      ImGuiTableColumnFlags_WidthFixed, 26.0f);
                ImGui::TableSetupColumn("CPU",     ImGuiTableColumnFlags_WidthFixed, 34.0f);
                ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 74.0f);
                ImGui::TableSetupColumn("Output",  ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Hits",    ImGuiTableColumnFlags_WidthFixed, 52.0f);
                ImGui::TableSetupColumn("",        ImGuiTableColumnFlags_WidthFixed, 118.0f);
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableHeadersRow();

                for (const ExecutionAction& a : mActions.All())
                {
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(a.id));

                    ImGui::TableNextColumn();
                    bool en = a.enabled;
                    if (ImGui::Checkbox("##en", &en)) mActions.SetEnabled(a.id, en);

                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(a.cpu ? "S" : "M");

                    ImGui::TableNextColumn();
                    ImGui::Text("%08X", a.address);

                    ImGui::TableNextColumn();
                    // Type badge + the output template (or a placeholder if empty).
                    ImGui::TextDisabled("%s", ActionTypeName(a.type));
                    ImGui::SameLine();
                    if (a.format.empty()) ImGui::TextDisabled("(no output)");
                    else                  ImGui::TextUnformatted(a.format.c_str());

                    ImGui::TableNextColumn();
                    ImGui::Text("%llu", static_cast<unsigned long long>(a.hits));

                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("Edit")) toEdit = a.id;
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Go"))
                    { mAssemblyPanel.GoTo(a.cpu, a.address); mPanels.assembly = true; }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("X")) toRemove = a.id;

                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            if (toEdit)
            {
                if (const ExecutionAction* a = mActions.Get(toEdit))
                {
                    mTpEdit = *a;
                    mTpEditNew = false;
                    mTpEditorOpen = true;
                }
            }
            if (toRemove) mActions.Remove(toRemove);
        }
    }
    ImGui::End();
}

static const char* BpKindName(BpKind k)
{
    switch (k)
    {
        case BpKind::Execution:    return "Execution";
        case BpKind::MemRead:      return "Read";
        case BpKind::MemWrite:     return "Write";
        case BpKind::MemReadWrite: return "Read or Write";
    }
    return "?";
}
// Data-breakpoint access width -> the Saturn's operand-size name.
static const char* BpSizeName(uint32_t sz)
{
    return sz == 1 ? "Byte" : sz == 2 ? "Short" : sz == 4 ? "Long" : "Bytes";
}

namespace
{
// Add/Edit popup state for the Breakpoints panel. One App owns one panel, and the popup is modal, so
// a single instance is enough; it is reseeded every time "Add Breakpoint..." or "Edit..." opens it.
struct BpEditState
{
    uint64_t id = 0;            // the breakpoint being edited; 0 while adding a new one
    int      kind = 0;          // index into kBpEditKinds
    char     addr[16] = "";
    char     size[16] = "";
    std::string error;
    bool     focusAddr = false;
};
BpEditState gBpEdit;
const BpKind kBpEditKinds[] = { BpKind::Execution, BpKind::MemRead, BpKind::MemWrite, BpKind::MemReadWrite };
const char*  kBpEditKindNames[] = { "Execution", "Read", "Write", "Read or Write" };
// One modal for both: the title says which, the ID after ### is the same.
const char*  kBpDialogId = "###bpdialog";
}  // namespace

// Visual Studio-style Breakpoints window: every breakpoint (execution + data
// watchpoints), the exact condition each breaks on, plus enable/disable and delete.
// Its own column beside Call Stack and SH-2 Assembly. Mutating through the BreakpointManager
// bumps its generation, so the live driver re-syncs the emulator with no extra plumbing.
void App::DrawBreakpoints()
{
    // Same one-shot as the Call Stack's: a halt raised this panel, so bring it forward once
    // (it matters only where the user has docked it into a tab group).
    if (mFocusBreakpoints) ImGui::SetNextWindowFocus();
    mFocusBreakpoints = false;
    if (!ImGui::Begin("Breakpoints")) { ImGui::End(); return; }

    const std::vector<Breakpoint>& all = mBreakpoints.All();
    const size_t n = all.size();

    ImGui::Text("%zu breakpoint%s", n, n == 1 ? "" : "s");

    // Enable/Disable All are enabled only when at least one is in the opposite state.
    // SetEnabled only flips a bool (no resize), so looping over 'all' stays valid.
    bool anyEnabled = false, anyDisabled = false;
    for (const Breakpoint& b : all) { anyEnabled |= b.enabled; anyDisabled |= !b.enabled; }
    ImGui::SameLine();
    ImGui::BeginDisabled(!anyDisabled);
    if (ImGui::SmallButton("Enable All"))
        for (const Breakpoint& b : all) mBreakpoints.SetEnabled(b.id, true);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!anyEnabled);
    if (ImGui::SmallButton("Disable All"))
        for (const Breakpoint& b : all) mBreakpoints.SetEnabled(b.id, false);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(n == 0);
    if (ImGui::SmallButton("Clear All")) ImGui::OpenPopup("ClearAllBps");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("ClearAllBps"))
    {
        ImGui::TextUnformatted("Remove all breakpoints?");
        if (ImGui::Button("Yes, clear")) { mBreakpoints.Clear(); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // The Add/Edit popup. Drawn from here (not inside the table) so it also copes with the list
    // emptying while it is open. Fields are seeded when "Add Breakpoint..." or "Edit..." opens it.
    auto openDialog = [&](uint64_t id, BpKind kind, uint32_t address, uint32_t size)
    {
        gBpEdit.id = id;
        gBpEdit.kind = 0;
        for (int i = 0; i < 4; ++i) if (kBpEditKinds[i] == kind) gBpEdit.kind = i;
        if (id) std::snprintf(gBpEdit.addr, sizeof(gBpEdit.addr), "%08X", address);
        else    gBpEdit.addr[0] = '\0';   // a new one: the user types the address
        std::snprintf(gBpEdit.size, sizeof(gBpEdit.size), "%u", size);
        gBpEdit.error.clear();
        gBpEdit.focusAddr = true;
        ImGui::OpenPopup(kBpDialogId);
    };
    // What the menus asked for. Acted on after the table and the menus have ended: opened from inside
    // a menu the modal would be the menu's child and close with it, and inside a row it would live in
    // the row's ID scope.
    bool addRequest = false;
    uint64_t editRequest = 0;
    auto openRequestedDialog = [&]()
    {
        if (addRequest)
            openDialog(0, BpKind::MemReadWrite, 0, 4);   // Read or Write, a long: the common data breakpoint
        else if (editRequest)
            for (const Breakpoint& b : mBreakpoints.All())
                if (b.id == editRequest) { openDialog(b.id, b.kind, b.address, b.size); break; }
    };
    // Right-click anywhere in the panel that is not a breakpoint's row (rows have their own menu,
    // which carries the same item): the empty list, the space under the rows, the header line.
    // Not BeginPopupContextWindow(NoOpenOverItems): it only looks at the current window, and the
    // space under the rows belongs to the table's scrolling child window.
    auto drawPanelContextMenu = [&]()
    {
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsAnyItemHovered() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            ImGui::OpenPopup("bppanelctx");
        if (ImGui::BeginPopup("bppanelctx"))
        {
            if (ImGui::MenuItem("Add Breakpoint...")) addRequest = true;
            ImGui::EndPopup();
        }
    };
    auto drawEditPopup = [&]()
    {
        const bool adding = gBpEdit.id == 0;
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        // Both titles end in kBpDialogId, so they are one popup to ImGui.
        if (!ImGui::BeginPopupModal(adding ? "Add Breakpoint###bpdialog" : "Edit Breakpoint###bpdialog", nullptr,
                                    ImGuiWindowFlags_AlwaysAutoResize))
            return;
        // The edited breakpoint was removed elsewhere (Delete, Clear All, the Access panel's Stop) while open: close.
        if (!adding)
        {
            bool exists = false;
            for (const Breakpoint& b : mBreakpoints.All()) exists |= (b.id == gBpEdit.id);
            if (!exists) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
        }

        bool submit = false;
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::BeginCombo("Type", kBpEditKindNames[gBpEdit.kind]))
        {
            for (int i = 0; i < 4; ++i)
                if (ImGui::Selectable(kBpEditKindNames[i], gBpEdit.kind == i)) gBpEdit.kind = i;
            ImGui::EndCombo();
        }
        const bool isExec = kBpEditKinds[gBpEdit.kind] == BpKind::Execution;

        if (gBpEdit.focusAddr) { ImGui::SetKeyboardFocusHere(); gBpEdit.focusAddr = false; }
        ImGui::SetNextItemWidth(160.0f);
        submit |= ImGui::InputText("Address (hex)", gBpEdit.addr, sizeof(gBpEdit.addr),
                                   ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank);
        ImGui::BeginDisabled(isExec);   // an execution breakpoint is always one instruction
        ImGui::SetNextItemWidth(160.0f);
        submit |= ImGui::InputText("Byte Count", gBpEdit.size, sizeof(gBpEdit.size),
                                   ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank);
        ImGui::EndDisabled();
        if (isExec) ImGui::SetItemTooltip("An execution breakpoint always covers one instruction.");

        if (!gBpEdit.error.empty())
            ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)),
                               "%s", gBpEdit.error.c_str());

        submit |= ImGui::Button("OK", ImVec2(80, 0));
        ImGui::SameLine();
        bool cancel = ImGui::Button("Cancel", ImVec2(80, 0));
        cancel |= ImGui::IsKeyPressed(ImGuiKey_Escape);

        if (submit)
        {
            const BpKind kind = kBpEditKinds[gBpEdit.kind];
            uint32_t addr = 0, size = 2;
            std::string err = ParseBpFields(kind == BpKind::Execution, gBpEdit.addr, gBpEdit.size, addr, size);
            if (err.empty())
            {
                const EditResult r = adding ? mBreakpoints.Add(kind, addr, size)
                                            : mBreakpoints.Edit(gBpEdit.id, kind, addr, size);
                switch (r)
                {
                    case EditResult::Ok:
                        // An edited memory breakpoint carries no guard, so its cached validation message is stale.
                        if (!adding && kind != BpKind::Execution) mBpCondErrors.erase(gBpEdit.id);
                        ImGui::CloseCurrentPopup();
                        break;
                    case EditResult::Duplicate:
                        err = "Another breakpoint already has this type, address and size."; break;
                    case EditResult::NotFound:   // the edited one went away meanwhile (Add never says this)
                        ImGui::CloseCurrentPopup(); break;
                    case EditResult::Invalid:
                        err = "That type, address and byte count is not valid."; break;
                }
            }
            gBpEdit.error = err;
        }
        else if (cancel) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    };

    if (n == 0)
    {
        ImGui::Separator();
        ImGui::TextDisabled("No breakpoints.");
        ImGui::TextDisabled("Right-click here and choose \"Add Breakpoint...\", set one from the");
        ImGui::TextDisabled("SH-2 Assembly gutter, or right-click a byte in the Memory panel.");
        drawPanelContextMenu();
        openRequestedDialog();
        drawEditPopup();
        ImGui::End();
        return;
    }

    uint64_t toRemove = 0;   // deferred so we never erase mid-iteration
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("bps", 4, tf))
    {
        ImGui::TableSetupColumn("On",   ImGuiTableColumnFlags_WidthFixed, 26.0f);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("Breaks when\xe2\x80\xa6", ImGuiTableColumnFlags_WidthStretch);
        // Sized from the two buttons it holds: a fixed 58px clipped the X at larger fonts.
        const ImGuiStyle& bst = ImGui::GetStyle();
        const float actionsW = ImGui::CalcTextSize("Go").x + ImGui::CalcTextSize("X").x +
                               4.0f * bst.FramePadding.x + bst.ItemSpacing.x + 2.0f;
        ImGui::TableSetupColumn("",     ImGuiTableColumnFlags_WidthFixed, actionsW);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        for (const Breakpoint& b : all)
        {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(b.id));

            ImGui::TableNextColumn();
            // Whole-row Selectable (through the shared helper: AllowOverlap keeps the checkbox,
            // guard box and buttons clickable) purely as the right-click target, so the plain
            // text cells open the menu too. It covers the first frame-height band of the row;
            // the guard InputText beneath keeps its own right-click (Cut/Copy/Paste).
            const ImVec2 rowStart = ImGui::GetCursorScreenPos();
            RowSelectable("##row", false, true);
            if (ImGui::BeginPopupContextItem("bprowctx"))
            {
                ImGui::BeginDisabled(b.logAccess);
                if (ImGui::MenuItem("Edit...")) editRequest = b.id;
                ImGui::EndDisabled();
                if (b.logAccess && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("This watchpoint belongs to the Access Log panel; stop it there.");
                if (ImGui::MenuItem("Delete")) toRemove = b.id;
                ImGui::Separator();
                if (ImGui::MenuItem("Add Breakpoint...")) addRequest = true;   // opened after the table
                ImGui::EndPopup();
            }
            ImGui::SetCursorScreenPos(rowStart);   // the checkbox sits on top of the row target
            bool en = b.enabled;
            if (ImGui::Checkbox("##en", &en)) mBreakpoints.SetEnabled(b.id, en);

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(BpKindName(b.kind));

            ImGui::TableNextColumn();
            // The exact break condition, so the row reads like a sentence.
            if (b.kind == BpKind::Execution)
            {
                // No "Master"/"Slave" qualifier: execution BPs are shared across both SH-2s,
                // so this fires no matter which one reaches the address (b.cpu is unused).
                ImGui::Text("PC reaches %08X", b.address);
                // Optional guard: the emulator halts here every time, but the client only
                // stays stopped when this evaluates true (else it resumes transparently).
                char cbuf[128];
                std::snprintf(cbuf, sizeof(cbuf), "%s", b.condition.c_str());
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::InputTextWithHint("##cond", "and\xe2\x80\xa6 (optional guard, e.g. r4 == 0x1234)",
                                             cbuf, sizeof(cbuf)))
                {
                    mBreakpoints.SetCondition(b.id, cbuf);
                    mBpCondErrors[b.id] = ConditionValidate(cbuf);   // revalidate only on edit
                }
                auto ce = mBpCondErrors.find(b.id);
                if (ce != mBpCondErrors.end() && !ce->second.empty())
                    ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)), "  %s", ce->second.c_str());
            }
            else
            {
                const char* acc = b.kind == BpKind::MemRead  ? "read"
                                : b.kind == BpKind::MemWrite ? "written"
                                                             : "read or written";
                if (b.size == 1)
                    ImGui::Text("Byte at %08X is %s", b.address, acc);
                else if (b.size == 2 || b.size == 4)
                    ImGui::Text("%s at %08X-%08X is %s",
                                BpSizeName(b.size), b.address, b.address + b.size - 1, acc);
                else
                    ImGui::Text("%u bytes at %08X-%08X are %s",
                                b.size, b.address, b.address + b.size - 1, acc);
            }

            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Go"))
            {
                if (b.kind == BpKind::Execution)
                // b.cpu is unused for a shared execution BP; jump in whichever Assembly
                // view is already open rather than forcing a switch to an arbitrary one.
                { mAssemblyPanel.GoTo(mAssemblyPanel.Cpu(), b.address); mPanels.assembly = true; }
                else
                { mHexEditor.GoTo(b.address); mPanels.hexEditor = true; }
            }
            ImGui::SetItemTooltip("%s", b.kind == BpKind::Execution ? "Show in SH-2 Assembly"
                                                                    : "Show in Memory");
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) toRemove = b.id;
            ImGui::SetItemTooltip("Delete this breakpoint");

            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    drawPanelContextMenu();
    openRequestedDialog();
    if (toRemove) { mBreakpoints.Remove(toRemove); mBpCondErrors.erase(toRemove); }
    drawEditPopup();

    ImGui::End();
}

// Cheat-Engine-style live RAM value scanner. First Scan reads work RAM and keeps every
// value matching the chosen predicate; Next Scan narrows the survivors by how they changed
// (increased / decreased / unchanged / changed) or by a new value — so you find a stat by
// searching for its value, nudging it in-game, and rescanning. Values shown are captured at
// the last scan (no per-frame memory reads); rescan to refresh them.
void App::DrawRamSearch()
{
    if (!ImGui::Begin("RAM Search")) { ImGui::End(); return; }

    if (!mbHasData)
    {
        ImGui::TextDisabled("No data loaded.");
        ImGui::End();
        return;
    }

    struct TypeOpt { const char* label; WatchType wt; };
    static const TypeOpt kTypes[] = {
        {"8-bit unsigned",  WatchType::U8},
        {"8-bit signed",    WatchType::S8},
        {"16-bit unsigned", WatchType::U16},
        {"16-bit signed",   WatchType::S16},
        {"32-bit unsigned", WatchType::U32},
        {"32-bit signed",   WatchType::S32},
    };
    struct CmpOpt { const char* label; SearchCompare cmp; bool operand; };
    static const CmpOpt kCmps[] = {
        {"equal to",      SearchCompare::Equal,     true},
        {"not equal to",  SearchCompare::NotEqual,  true},
        {"greater than",  SearchCompare::Greater,   true},
        {"less than",     SearchCompare::Less,      true},
        {"increased",     SearchCompare::Increased, false},
        {"decreased",     SearchCompare::Decreased, false},
        {"unchanged",     SearchCompare::Unchanged, false},
        {"changed",       SearchCompare::Changed,   false},
        {"unknown / any", SearchCompare::Unknown,   false},
    };
    const int nType = (int)(sizeof(kTypes) / sizeof(kTypes[0]));
    const int nCmp  = (int)(sizeof(kCmps)  / sizeof(kCmps[0]));
    mRamSearchType = std::max(0, std::min(mRamSearchType, nType - 1));
    mRamSearchCmp  = std::max(0, std::min(mRamSearchCmp,  nCmp  - 1));

    const bool active = mRamSearch.Active();

    // Value type is locked once a scan is running (the surviving set is width-specific).
    ImGui::BeginDisabled(active);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::BeginCombo("Value type", kTypes[mRamSearchType].label))
    {
        for (int i = 0; i < nType; ++i)
            if (ImGui::Selectable(kTypes[i].label, i == mRamSearchType)) mRamSearchType = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Low WRAM", &mRamSearchLow);
    ImGui::SameLine();
    ImGui::Checkbox("High WRAM", &mRamSearchHigh);
    ImGui::EndDisabled();

    ImGui::SetNextItemWidth(160.0f);
    // Tall enough for all nine choices: the default eight-row list hid "unknown / any", the one a first
    // scan for a value you cannot see needs, below a scrollbar.
    if (ImGui::BeginCombo("Compare", kCmps[mRamSearchCmp].label, ImGuiComboFlags_HeightLargest))
    {
        for (int i = 0; i < nCmp; ++i)
        {
            // On a first scan, only absolute compares make sense (no previous value yet).
            const bool ok = active || !MemorySearch::IsRelative(kCmps[i].cmp) ||
                            kCmps[i].cmp == SearchCompare::Unknown;
            ImGui::BeginDisabled(!ok);
            if (ImGui::Selectable(kCmps[i].label, i == mRamSearchCmp)) mRamSearchCmp = i;
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    const bool usesOperand = kCmps[mRamSearchCmp].operand;
    ImGui::SameLine();
    ImGui::BeginDisabled(!usesOperand);
    // As wide as its hint: a fixed 140px cut it off at "0x6", hiding the one thing it says (hex needs 0x).
    static const char* const kValueHint = "value (e.g. 100 or 0x64)";
    ImGui::SetNextItemWidth(ImGui::CalcTextSize(kValueHint).x + ImGui::GetStyle().FramePadding.x * 2.0f);
    ImGui::InputTextWithHint("##val", kValueHint, mRamSearchValue, sizeof(mRamSearchValue));
    ImGui::EndDisabled();

    // Parse the operand at scan time: decimal by default, or hex with a 0x prefix. We pick the
    // base explicitly (10 or 16) rather than strtoll's base 0, because base 0 treats a leading
    // zero as OCTAL — so "0299" would silently become octal 2, not 299. strtoll spans the u32
    // range, so 0xFFFFFFFF parses without overflow; it still handles a leading sign and 0x.
    auto operand = [&]() -> int64_t {
        if (!usesOperand) return 0;
        const char* p = mRamSearchValue;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '+' || *p == '-') ++p;
        const int base = (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) ? 16 : 10;
        return std::strtoll(mRamSearchValue, nullptr, base);
    };
    // A compare that takes a value needs one: an empty or non-numeric box used to search for 0 without a word.
    const bool valueOk = [&]() {
        if (!usesOperand) return true;
        const char* p = mRamSearchValue;
        while (*p == ' ' || *p == '\t') ++p;
        const char* digits = (*p == '+' || *p == '-') ? p + 1 : p;
        const bool hex = digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X');
        char* end = nullptr;
        std::strtoll(p, &end, hex ? 16 : 10);
        if (end == p || (hex && end == digits + 2)) return false;   // no digits at all, or a bare "0x"
        while (*end == ' ' || *end == '\t') ++end;
        return *end == '\0';
    }();
    auto buildRegions = [&]() {
        std::vector<SearchRegion> regions;
        if (mRamSearchLow)  regions.push_back({0x00200000u, kWramSize});
        if (mRamSearchHigh) regions.push_back({0x06000000u, kWramSize});
        return regions;
    };
    // A match count on its own is a number the search cannot stand behind when part of the
    // range did not read: a region a live emulator dropped, or one this savestate never carried.
    // Say so in the same breath as the count -- and say how many of the hits are only carried
    // over from an earlier scan rather than confirmed by this one.
    auto report = [&](std::size_t n) {
        char buf[160];
        const std::size_t unread = mRamSearch.UnreadRegions().size();
        const std::size_t stale = mRamSearch.UnverifiedCount();
        if (unread == 0)
            std::snprintf(buf, sizeof(buf), "%zu match%s", n, n == 1 ? "" : "es");
        else if (stale == 0)
            std::snprintf(buf, sizeof(buf), "%zu match%s (partial: %zu region%s unreadable)",
                          n, n == 1 ? "" : "es", unread, unread == 1 ? "" : "s");
        else
            std::snprintf(buf, sizeof(buf),
                          "%zu match%s (partial: %zu region%s unreadable, %zu unverified)",
                          n, n == 1 ? "" : "es", unread, unread == 1 ? "" : "s", stale);
        mRamSearchStatus = buf;
    };

    // The scan runs on a worker (it decodes up to two million candidates); a finished one is
    // installed here, once, before anything below reads the hits.
    if (mRamSearchRunner.Poll(mRamSearch)) report(mRamSearch.Count());
    const bool scanning = mRamSearchRunner.Running();

    ImGui::Separator();
    ImGui::BeginDisabled(scanning);
    if (!active)
    {
        const bool canScan = (mRamSearchLow || mRamSearchHigh) && valueOk;
        ImGui::BeginDisabled(!canScan);
        if (ImGui::Button("First Scan"))
            mRamSearchRunner.StartFirst(mRamSearch, mMemBackend, buildRegions(),
                                        kTypes[mRamSearchType].wt, kCmps[mRamSearchCmp].cmp,
                                        operand());
        ImGui::EndDisabled();
        if (!(mRamSearchLow || mRamSearchHigh)) { ImGui::SameLine(); ImGui::TextDisabled("(pick a region)"); }
        else if (!valueOk) { ImGui::SameLine(); ImGui::TextDisabled("(enter a value)"); }
    }
    else
    {
        ImGui::BeginDisabled(!valueOk);
        if (ImGui::Button("Next Scan"))
            mRamSearchRunner.StartNext(mRamSearch, mMemBackend, kCmps[mRamSearchCmp].cmp,
                                       operand());
        ImGui::EndDisabled();
        if (!valueOk) { ImGui::SameLine(); ImGui::TextDisabled("(enter a value)"); }
        ImGui::SameLine();
        if (ImGui::Button("New Search"))
        {
            mRamSearch.Reset();
            mRamSearchStatus.clear();
            // "increased" and the other relative compares mean nothing on a first scan (they are greyed out
            // there); left selected, the next First Scan ran with one and quietly kept every address.
            const SearchCompare c = kCmps[mRamSearchCmp].cmp;
            if (MemorySearch::IsRelative(c) && c != SearchCompare::Unknown) mRamSearchCmp = 0;
        }
    }
    ImGui::EndDisabled();
    if (scanning) { ImGui::SameLine(); ImGui::TextDisabled("Scanning..."); }
    if (!mRamSearchStatus.empty())
    {
        ImGui::SameLine();
        if (mRamSearch.LastScanPartial())
        {
            ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.7f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "%s", mRamSearchStatus.c_str());
            if (ImGui::IsItemHovered())
            {
                std::string tip = "These regions could not be read on the last scan:\n";
                for (const SearchRegion& r : mRamSearch.UnreadRegions())
                {
                    char line[64];
                    std::snprintf(line, sizeof(line), "  %08X - %08X\n", r.base,
                                  r.base + r.size - 1);
                    tip += line;
                }
                tip += "Hits inside them were kept but not tested, and are marked \"?\".";
                ImGui::SetTooltip("%s", tip.c_str());
            }
        }
        else
        {
            ImGui::TextUnformatted(mRamSearchStatus.c_str());
        }
    }

    // Results. Values are the last-scan snapshot; the table caps how many rows it draws so a
    // broad first scan (millions of candidates) never tries to lay out every one.
    const auto& hits = mRamSearch.Hits();
    if (!hits.empty())
    {
        constexpr int kMaxRows = 5000;
        const int shown = (int)(hits.size() < kMaxRows ? hits.size() : kMaxRows);
        if ((int)hits.size() > kMaxRows)
            ImGui::TextDisabled("Showing first %d of %zu — narrow further to see them all.",
                                kMaxRows, hits.size());
        const bool sgn = MemorySearch::IsSigned(kTypes[mRamSearchType].wt);
        if (ImGui::BeginTable("ramhits", 3,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 90.0f);
            ImGui::TableSetupColumn("Value",   ImGuiTableColumnFlags_WidthStretch);
            // Sized from the two buttons it holds, as the Breakpoints panel's: a fixed 90px cut "Watch" to "Watc".
            const ImGuiStyle& st = ImGui::GetStyle();
            const float buttonsW = ImGui::CalcTextSize("Hex").x + ImGui::CalcTextSize("Watch").x +
                                   4.0f * st.FramePadding.x + st.ItemSpacing.x + 2.0f;
            ImGui::TableSetupColumn("",        ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, buttonsW);
            // The table is resizable, so imgui.ini keeps each column's width and that saved width wins over the one
            // given above: a layout saved with the old 90px would go on cutting "Watch". Never narrower than the buttons.
            if (ImGuiTable* t = ImGui::GetCurrentTable())
                if (t->Columns[2].WidthRequest < buttonsW) t->Columns[2].WidthRequest = buttonsW;
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin(shown);
            while (clip.Step())
            {
                for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row)
                {
                    const SearchHit& h = hits[row];
                    ImGui::TableNextRow();
                    ImGui::PushID(row);
                    ImGui::TableNextColumn();
                    ImGui::Text("%08X", h.addr);
                    ImGui::TableNextColumn();
                    if (sgn) ImGui::Text("%lld", (long long)h.value);
                    else     ImGui::Text("%llu  (0x%llX)", (unsigned long long)h.value,
                                         (unsigned long long)h.value);
                    // An unverified hit's value is from an earlier scan: this pass could not
                    // read it, so it was neither confirmed nor filtered out.
                    if (!h.verified)
                    {
                        ImGui::SameLine();
                        ImGui::TextDisabled("?");
                        ImGui::SetItemTooltip("Not read on the last scan — this value is from "
                                              "an earlier one and was not tested.");
                    }
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("Hex"))
                    { mHexEditor.GoTo(h.addr); mPanels.hexEditor = true; }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Watch"))
                    {
                        AddAddressWatch("ram", h.addr, kTypes[mRamSearchType].wt);
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
    }

    ImGui::End();
}

// "Find out what accesses this address" — install a data watchpoint in log mode over the
// address, then let the running game hit it: each accessing instruction is captured with its
// call stack and collapsed into one row with a hit count. Needs live frame control and (on
// Mednafen) a --enable-debugger build for the watchpoint to actually fire.
void App::DrawAccessLog()
{
    if (!ImGui::Begin("Access Log")) { ImGui::End(); return; }

    // The watchpoint lives in the shared breakpoint list, where Clear All or Delete can remove
    // it; when it is gone this panel is no longer watching.
    if (mAccessWatchId != 0)
    {
        bool present = false;
        for (const Breakpoint& bp : mBreakpoints.All()) present |= (bp.id == mAccessWatchId);
        if (!present) mAccessWatchId = 0;
    }
    const bool watching = mAccessWatchId != 0;

    // Controls: pick an address + access + span, then start watching. While a watch is
    // active the address is locked and the buttons become Stop / Clear.
    ImGui::BeginDisabled(watching);
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputTextWithHint("##accaddr", "address (hex)", mAccessAddr, sizeof(mAccessAddr));
    ImGui::SameLine();
    // Size both combos from their entries: 70px clipped the "s" of "2 bytes" against the
    // dropdown arrow, and a hand-picked number breaks again with another font.
    const char* kinds[] = { "read+write", "read", "write" };
    ImGui::SetNextItemWidth(ComboWidth(kinds, 3));
    ImGui::Combo("##acckind", &mAccessKind, kinds, 3);
    ImGui::SameLine();
    const char* sizes[] = { "1 byte", "2 bytes", "4 bytes" };
    ImGui::SetNextItemWidth(ComboWidth(sizes, 3));
    ImGui::Combo("##accsize", &mAccessSizeIdx, sizes, 3);
    const uint32_t watchSize = 1u << mAccessSizeIdx;   // 1/2/4
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (!watching)
    {
        if (ImGui::Button("Find what accesses this"))
        {
            // Said, not ignored: an address that does not parse used to do nothing at all, and 0 (the BIOS) was
            // taken for "no address".
            uint32_t addr = 0;
            mAccessError.clear();
            if (!ParseBpAddress(mAccessAddr, addr))
                mAccessError = "Enter a hex address.";
            else
            {
                const BpKind kind = mAccessKind == 1 ? BpKind::MemRead
                                  : mAccessKind == 2 ? BpKind::MemWrite
                                                     : BpKind::MemReadWrite;
                const uint64_t id = mBreakpoints.StartAccessWatch(addr, watchSize, kind, &mAccessError);
                if (id != 0)
                {
                    mAccessLog.Clear();
                    mAccessSelected = -1;
                    mAccessWatchId = id;
                    mAccessWatchAddr = addr;
                }
            }
        }
    }
    else
    {
        if (ImGui::Button("Stop"))
        {
            mBreakpoints.Remove(mAccessWatchId);
            mAccessWatchId = 0;
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) { mAccessLog.Clear(); mAccessSelected = -1; }
        ImGui::SameLine();
        ImGui::Text("watching %08X (%s)", mAccessWatchAddr, kinds[mAccessKind]);
    }

    if (!watching && !mAccessError.empty())
        ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), ImVec4(0.647f,0.114f,0.141f,1)), "%s", mAccessError.c_str());
    if (!se_supports_frame_control(ControlContext()))
        ImGui::TextDisabled("Connect to a running emulator to capture accesses.");
    ImGui::Separator();

    const auto& records = mAccessLog.Records();
    if (records.empty())
    {
        ImGui::TextDisabled(watching ? "No accesses yet \xe2\x80\x94 let the game run."
                                     : "Enter an address and press \"Find what accesses this\".");
        ImGui::End();
        return;
    }

    if (mAccessLog.Dropped() > 0)
        ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.7f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)),
                           "Log full (%zu rows): %zu hit%s from further instructions not recorded. "
                           "Clear to start over.",
                           mAccessLog.Size(), mAccessLog.Dropped(),
                           mAccessLog.Dropped() == 1 ? "" : "s");

    // One row per accessing instruction, each a fixed-height line so only the visible ones are
    // formatted and submitted (the list can hold thousands). The captured call stack of the
    // selected row is shown below it rather than as an in-place expansion, which would make the
    // rows variable height and force every one to be laid out to find the scroll extent.
    if (mAccessSelected >= static_cast<int>(records.size())) mAccessSelected = -1;
    const float detailH = ImGui::GetTextLineHeightWithSpacing() * 9.0f;
    const float listH = std::max(ImGui::GetTextLineHeightWithSpacing() * 4.0f,
                                 ImGui::GetContentRegionAvail().y - detailH);
    if (ImGui::BeginChild("accessrows", ImVec2(0, listH), true))
    {
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(records.size()));
        while (clip.Step())
        {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
            {
                const AccessRecord& r = records[static_cast<size_t>(i)];
                ImGui::PushID(i);
                char header[128];
                std::snprintf(header, sizeof(header), "%08X  %-24s  x%llu  (%s)",
                              r.pc, r.insn.c_str(), (unsigned long long)r.count,
                              r.cpu ? "Slave" : "Master");
                if (ImGui::Selectable(header, mAccessSelected == i)) mAccessSelected = i;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                { mAssemblyPanel.GoTo(r.cpu, r.pc); mPanels.assembly = true; }
                ImGui::SetItemTooltip("Right-click to show in SH-2 Assembly");
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();

    if (mAccessSelected >= 0)
    {
        const AccessRecord& r = records[static_cast<size_t>(mAccessSelected)];
        ImGui::Text("Call stack at %08X", r.pc);
        if (r.stack.empty())
            ImGui::TextDisabled("  (no call stack)");
        for (size_t f = 0; f < r.stack.size(); ++f)
        {
            const CallStackFrame& fr = r.stack[f];
            ImGui::Text("  #%zu  %s", f, FrameLabel(fr).c_str());
            if (fr.returnAddress)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("\xe2\x86\x92 %08X", fr.returnAddress);
            }
        }
    }
    else
    {
        ImGui::TextDisabled("Select a row to see its call stack.");
    }

    ImGui::End();
}

// SCSP 68000 sound-CPU disassembly. The sound driver's program lives in Sound RAM (which the
// 68K sees from offset 0), so this decodes the captured Sound RAM with the 68000 disassembler
// starting at a chosen 68K address, following branches. Read-only: 68K register state would
// need dedicated emulator glue and isn't exposed yet.
// ---- Profiler -------------------------------------------------------------------------------
// The emulator counts where each emulated frame's time went and what crossed its buses (see
// Integration/Common/SePerfCounters.h); the live driver queues one record per frame. This drains
// them into the model every UI frame whether or not the panel is open -- the queue is bounded,
// but history that is already there when the panel opens is the useful kind -- and tells the
// emulator whether to attribute time to functions, which it must only do while someone is
// looking: that mode runs its per-instruction loop.
void App::UpdateProfiler()
{
#ifdef SE_ENABLE_LIVE
    if (mbLiveSource && mContext)
    {
        se_live_perf_frame batch[32];
        uint32_t n;
        // One stamp per drain: records of a batch arrive together, so this is the best the front end knows.
        const double arrival = ProfilerClockSeconds();
        while ((n = se_live_drain_perf(&mDataSource, batch, 32)) != 0)
        {
            for (uint32_t i = 0; i < n; ++i)
            {
                const se_live_perf_frame& in = batch[i];
                PerfFrame f;
                f.seq = in.seq;
                f.frame = in.frame;
                f.wireVersion = in.wire_version;
                f.valid = in.valid;
                f.sampleSeq = in.sample_seq;
                f.timelineId = in.timeline_id;
                f.frameNo = in.frame_no;
                f.mode = in.mode;
                f.cacheMode = in.cache_mode;
                f.satFlags = in.sat_flags;
                for (int k = 0; k < 2; ++k) { f.otherNotAdmitted[k] = in.other_not_admitted[k]; f.otherEvicted[k] = in.other_evicted[k]; }
                f.gapFirst = in.gap_first;
                f.gapLast = in.gap_last;
                f.evictFirst = in.evict_first;
                f.evictLast = in.evict_last;
                f.gapCount = in.gap_count;
                f.evictCount = in.evict_count;
                f.gapOnly = in.gap_only != 0;
                f.newestSeq = in.newest_seq;
                f.functions = (in.flags & SE_LIVE_PROF_FUNCTIONS) != 0;
                const uint32_t counters = std::min<uint32_t>(in.counter_count, SE_PERF_COUNT);
                f.counterCount = counters;
                f.arrivalSec = arrival;   // when the front end got it: Emulation Speed's host clock
                for (uint32_t k = 0; k < counters; ++k) f.c[k] = in.counters[k];
                const uint32_t fns = std::min<uint32_t>(in.fn_count, SE_LIVE_PERF_FUNCTIONS);
                f.fns.reserve(fns);
                for (uint32_t k = 0; k < fns; ++k) f.fns.push_back({ in.fn_key[k], in.fn_cycles[k] });
                f.fnOther = in.fn_other_cycles;
                mProfiler.Push(std::move(f));
            }
            if (n < 32) break;
        }
        // Restated every frame, like the rewind setting: the driver sends only a change, and a
        // reconnect cannot leave the emulator in the slow mode with the panel closed.
        const bool wantFunctions = mPanels.profiler && mProfilerPanel.WantsFunctions() &&
                                   LiveHas(SE_LIVE_CAP_PROF_FUNCTIONS);
        se_live_set_profiler(&mDataSource, wantFunctions ? SE_LIVE_PROF_FUNCTIONS : 0u);
    }
#endif

    // Memory pools: only while the Memory tab is showing, and a few times a second -- each sample
    // reads and hashes every captured RAM. They come from the displayed context, so a scrubbed
    // frame or a savestate shows its own occupancy.
    if (!mbHasData || !mPanels.profiler || !mProfilerPanel.WantsPools()) return;
    // "Changed since sample" compares a sample with the previous one, which means something only when
    // both are of the same capture. The tracker therefore re-primes (the first sample after reports
    // nothing changed) when the displayed source moves -- another file, a savestate, a scrubbed frame
    // (SourceId moves on every scrub step), or a new emulator process -- when the machine-state
    // timeline changes (rewind, slot or native load), and when a scrubbed frame goes BACKWARDS.
    // The timeline must be the CAPTURE's own: the bytes sampled below come from the snapshot this
    // thread last captured, while the profiler frames (mProfiler) are a separate stream that can
    // already be on a newer timeline than a lagging capture. A server that stamps its snapshots says
    // which timeline they are (se_live_captured_identity); one that does not leaves the tracker to
    // wait out the server's snapshot ring after a change seen on the stream rather than guess.
    {
        const bool scrubbed = ScrubViewUp();
        uint32_t streamTimeline = 0;
        uint64_t streamFrame = 0;
        mProfiler.LatestIdentity(&streamTimeline, &streamFrame);
        PoolCaptureSource src;
#ifdef SE_ENABLE_LIVE
        if (mbLiveSource && !scrubbed)
            src = LivePoolSource(&mDataSource, mMemBackend.SourceId(), mLiveConnGeneration, streamTimeline);
        else
#endif
        {
            src.sourceId = mMemBackend.SourceId();
            src.instance = LiveInstance();
            src.streamTimeline = streamTimeline;
        }
        // A live view has no displayed frame number of its own, only a scrub supplies one.
        src.frame = scrubbed ? ScrubShownFrame() : 0;
        const bool mayAccept = mPoolTracker.BeginSample(src);
        if (mPoolTracker.Count() == 0) mPoolSampleCountdown = 0;   // re-primed: sample now, don't show an empty tab
        if (!mayAccept) return;   // waiting out a timeline change this capture cannot confirm
    }
    if (mPoolSampledSource != mMemBackend.SourceId())
    {
        mPoolSampledSource = mMemBackend.SourceId();
        mPoolSampleCountdown = 0;
    }
    if (mPoolSampleCountdown-- > 0) return;
    mPoolSampleCountdown = 9;
    static const struct { const char* name; uint32_t base; uint32_t size; } kPools[] = {
        { "High work RAM", 0x06000000u, kWramSize },
        { "Low work RAM",  0x00200000u, kWramSize },
        { "VDP1 VRAM",     kVdp1VramBase, kVdp1VramSize },
        { "VDP2 VRAM",     0x05E00000u, kVdp2VramSize },
        { "Colour RAM",    kCramBase, kCramSize },
        { "Sound RAM",     0x05A00000u, kSoundRamSize },
    };
    // A scrubbed frame compares with the frame recorded just before it, not with the previous sample:
    // stepping back and forth then shows what each frame wrote, the same whichever way the user came,
    // and the marks hold (nothing fades) while the frame is shown.
    mPoolTracker.SetChangeBasis(MemoryPoolTracker::ChangeBasis::Sample);
    std::function<const uint8_t*(uint32_t base, uint32_t size)> before;   // set while comparing
#ifdef SE_ENABLE_LIVE
    if (!ScrubViewUp() && mPoolPrevOf != 0)
    {
        mPoolPrev = FrameRecorder::Scratch();   // several MB held for nothing once the scrub view is down
        mPoolPrevOf = 0;
    }
    if (ScrubViewUp() && mScrubShownFrame != 0)
    {
        if (mPoolPrevOf != mScrubShownFrame || mPoolPrevTimeline != mScrubShownTimeline ||
            mPoolPrevGeneration != mRecorder.Generation())
        {
            // Decoded once per shown frame; the resample every few frames reuses it.
            mPoolPrevOf = mScrubShownFrame;
            mPoolPrevTimeline = mScrubShownTimeline;
            mPoolPrevGeneration = mRecorder.Generation();
            mPoolPrevFrame = 0;
            if (!mRecorder.DecompressPrevious(mScrubShownFrame, mPoolPrev, &mPoolPrevFrame))
                mPoolPrevFrame = 0;
        }
        mPoolTracker.SetChangeBasis(mPoolPrevFrame != 0 ? MemoryPoolTracker::ChangeBasis::PreviousFrame
                                                        : MemoryPoolTracker::ChangeBasis::NoPreviousFrame,
                                    mPoolPrevFrame);
        // The recorder's region for a pool, by its bus address. Null when the frame before did not
        // hold it (an older recording), or there is no frame before: then nothing is marked.
        before = [this](uint32_t base, uint32_t size) -> const uint8_t*
        {
            if (mPoolPrevFrame == 0) return nullptr;
            const std::vector<uint8_t>* v = base == 0x06000000u    ? &mPoolPrev.wramHigh
                                          : base == 0x00200000u    ? &mPoolPrev.wramLow
                                          : base == kVdp1VramBase  ? &mPoolPrev.vdp1
                                          : base == 0x05E00000u    ? &mPoolPrev.vdp2
                                          : base == kCramBase      ? &mPoolPrev.cram
                                          : base == 0x05A00000u    ? &mPoolPrev.soundRam : nullptr;
            return v && v->size() == size ? v->data() : nullptr;
        };
    }
#endif
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i < sizeof(kPools) / sizeof(kPools[0]); ++i)
    {
        if (!ReadRegionBytes(mMemBackend, kPools[i].base, kPools[i].size, bytes))
            mPoolTracker.MarkMissing(i, kPools[i].name, kPools[i].base, kPools[i].size);
        else if (before)
            mPoolTracker.Compare(i, kPools[i].name, kPools[i].base, bytes.data(),
                                 before(kPools[i].base, kPools[i].size), kPools[i].size);
        else
            mPoolTracker.Sample(i, kPools[i].name, kPools[i].base, bytes.data(), kPools[i].size);
    }
}

void App::DrawProfiler()
{
    ProfilerPanel::Host host;
    host.live = mbLiveSource && mContext;
    host.nowSec = ProfilerClockSeconds();
#ifdef SE_ENABLE_LIVE
    host.hasCounters = host.live && LiveHas(SE_LIVE_CAP_PROFILER);
    host.canFunctions = host.live && LiveHas(SE_LIVE_CAP_PROF_FUNCTIONS);
#endif
    // The profiler's addresses are the 27 bus bits. NameOf looks a name up across the function's
    // mirrors, so one stored under the cache-through spelling (0x2.......) names the cached address.
    host.functionName = [this](uint32_t address) { return mFunctionNames.NameOf(address); };
    host.goToCode = [this](int cpu, uint32_t address)
    {
        mAssemblyPanel.GoTo(cpu, address);
        mPanels.assembly = true;
    };
    host.goToMemory = [this](uint32_t address)
    {
        mHexEditor.GoTo(address);
        mPanels.hexEditor = true;
    };
#ifdef SE_ENABLE_LIVE
    host.diffPrevFrameRefusal = [this] { return DiffPrevFrameRefusal(); };
    host.diffPrevFrame = [this](uint32_t address) { DiffPrevFrame(address); };
    host.diffBlockPrevFrame = [this](uint32_t address, uint32_t size) { DiffPrevFrame(address, size); };
#endif
    // Scrubbed back: the Profiler shows that frame's record, found by identity. The timeline comes
    // from the recorded frame (0 = unknown, which can never match).
#ifdef SE_ENABLE_LIVE   // no recorder, so no scrubbed frame, without live support
    if (mScrubContext && mContext == mScrubContext && mScrubShownFrame != 0)
    {
        host.scrubbed = true;
        host.scrubFrame = mScrubShownFrame;
        const int at = mRecorder.IndexOfFrame(mScrubShownFrame);
        host.scrubTimeline = at >= 0 ? mRecorder.FrameTimeline(static_cast<size_t>(at)) : 0u;
        host.scrubIdentityKnown = host.scrubTimeline != 0;
    }
#endif
    // Raw-PC ranges (code that was running before profiling began) fold into a declared function
    // only when its flow is proven to run through the whole range (Debug/RawPcFolder.h). The bytes
    // are the ones the panels show, which follow a scrubbed frame: the record shown is that frame's.
    {
        RawPcFolder::Inputs in;
        in.namesGeneration = mFunctionNames.Generation();
#if SE_ENABLE_DECOMPILER
        in.boundsGeneration = mFunctionBounds.Generation();
#endif
        in.sourceId = mMemBackend.SourceId();
        in.connected = mMemBackend.Connected();
        in.scrubFrame = host.scrubbed ? host.scrubFrame : 0;
        in.live = host.live && !host.scrubbed;
        in.nowSec = host.nowSec;
        in.nearestEntry = [this](uint32_t address, uint32_t* entry)
        {
            // A name, or a start the user set ("Set Function Start Here"): both are deliberate entries.
            uint32_t best = 0;
            bool found = mFunctionNames.FunctionContaining(address, best);
#if SE_ENABLE_DECOMPILER
            uint32_t canon = 0;
            if (CanonicalAddress(address, canon))
            {
                const std::set<uint32_t>& starts = mFunctionBounds.Entries();
                auto it = starts.upper_bound(canon);
                if (it != starts.begin())
                {
                    --it;
                    const uint32_t s = *it;
                    if (canon - s <= decomp::kMaxFunctionSpan &&
                        (!found || s > best))   // both canonical: FunctionContaining returns a family
                    {
                        best = s;
                        found = true;
                    }
                }
            }
#endif
            if (found) *entry = best;
            return found;
        };
        in.read = [this](uint32_t address, uint32_t size, std::vector<uint8_t>* out)
        { return ReadRegionBytes(mMemBackend, address, size, *out); };
        mRawPcFolder.BeginFrame(std::move(in));
    }
    host.functionContaining = [this](int cpu, uint32_t range, uint32_t* entry)
    { return mRawPcFolder.Resolve(cpu, range, entry); };
    if (mProfilerPanel.Draw(mProfiler, mPoolTracker, host))
    {
        mProfiler.Clear();
        mRawPcFolder.Clear();
        mPoolTracker.Reset();
        mPoolSampleCountdown = 0;
    }
}

void App::DrawSoundCpu()
{
    if (!ImGui::Begin("Sound CPU (68K)")) { ImGui::End(); return; }

    if (!mbHasData)
    {
        ImGui::TextDisabled("No data loaded.");
        ImGui::End();
        return;
    }

    constexpr uint32_t kSoundRamBase = 0x05A00000u;   // cached mirror (see MemoryBackend kRegions)

    // Address entry (68K address = Sound RAM offset). Enter commits; buttons nudge.
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::InputText("Address", mSoundCpuAddrBuf, sizeof(mSoundCpuAddrBuf),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsHexadecimal))
        mSoundCpuAddr = static_cast<uint32_t>(std::strtoul(mSoundCpuAddrBuf, nullptr, 16)) & 0x07FFFEu;
    ImGui::SameLine();
    if (ImGui::SmallButton("Top")) { mSoundCpuAddr = 0; std::snprintf(mSoundCpuAddrBuf, sizeof(mSoundCpuAddrBuf), "0"); }

    ImGui::Separator();
    if (ImGui::BeginChild("sndcpuasm"))
    {
        // Decode a windowful of instructions from the current address. One batched read feeds
        // the whole page (instructions are 2-10 bytes each); clamp it to the end of Sound RAM
        // so a read near the top still succeeds. The window read's own success flag doubles as
        // the source-availability check.
        const uint32_t start = mSoundCpuAddr & ~1u;    // 68K instructions are word-aligned
        const uint32_t window = start < kSoundRamSize
                                    ? std::min<uint32_t>(0x200, kSoundRamSize - start) : 0;
        auto res = window ? mMemBackend.ReadMemoryBatch({{kSoundRamBase + start, window}})
                          : std::vector<MemoryReadResult>();
        if (res.empty() || !res[0].success)
        {
            ImGui::TextDisabled("Sound RAM not available (connect to a live emulator or load a full dump).");
        }
        else
        {
            const std::vector<uint8_t>& buf = res[0].bytes;   // reference, not a per-frame copy
            uint32_t off = 0, nextTarget = 0;
            bool     doJump = false;
            while (off + 2 <= buf.size())
            {
                const uint32_t addr = start + off;
                M68kInstruction ins = M68kDecodeAt(addr, buf.data() + off, buf.size() - off);

                char bytesCol[24] = "";
                int  p = 0;
                for (int i = 0; i < ins.Length && i < 5; ++i)
                    p += std::snprintf(bytesCol + p, sizeof(bytesCol) - p, "%02X", buf[off + i]);

                ImGui::Text("%06X  %-12s", addr, bytesCol);
                ImGui::SameLine();
                if (!ins.IsValid) ImGui::TextDisabled("%s %s", ins.Mnemonic.c_str(), ins.Operands.c_str());
                else              ImGui::Text("%-8s %s", ins.Mnemonic.c_str(), ins.Operands.c_str());

                if (ins.HasBranchTarget)   // click a resolved target to follow it
                {
                    ImGui::SameLine();
                    ImGui::PushID(static_cast<int>(off));
                    if (ImGui::SmallButton("->")) { nextTarget = ins.BranchTarget; doJump = true; }
                    ImGui::SetItemTooltip("Go to %06X", ins.BranchTarget & 0x07FFFEu);
                    ImGui::PopID();
                }
                off += static_cast<uint32_t>(ins.Length);
            }
            if (doJump)
            {
                mSoundCpuAddr = nextTarget & 0x07FFFEu;
                std::snprintf(mSoundCpuAddrBuf, sizeof(mSoundCpuAddrBuf), "%X", mSoundCpuAddr);
            }
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// Disc Explorer — open the game's disc image and browse its ISO 9660 filesystem, so a CD read
// address (sector / FAD) maps to a filename + a byte offset in the image. This is the last hop
// of the streaming-audio hunt: the Access Log shows the code + sound-RAM buffer, and this shows
// which file on the disc that audio comes from.
void App::DrawDiscExplorer(IPlatform& platform)
{
    if (!ImGui::Begin("Disc Explorer")) { ImGui::End(); return; }

    if (ImGui::Button("Open Disc Image\xe2\x80\xa6"))
    {
        std::string path;
        if (platform.OpenFileDialogFiltered(path, "Saturn disc images", "cue,iso,bin,img"))
        {
            if (mDisc.Open(path))
            {
                mDiscFs = IsoParse(mDisc.Reader());
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s  \xc2\xb7  %u-byte sectors  \xc2\xb7  %s",
                              mDiscFs.ok ? ("\"" + mDiscFs.volumeId + "\"").c_str() : "(no ISO volume)",
                              mDisc.SectorSize(),
                              mDiscFs.ok ? (std::to_string(mDiscFs.entries.size()) + " entries").c_str()
                                         : mDiscFs.error.c_str());
                mDiscStatus = buf;
                // A damaged tree still browses, but the list is short: say so rather than let a
                // missing file look like one the disc does not have.
                if (mDiscFs.ok && !mDiscFs.complete)
                    mDiscStatus += "  \xc2\xb7  incomplete (" + mDiscFs.incomplete + ")";
            }
            else
            {
                mDiscFs = IsoFs();
                mDiscStatus = "Could not open as a disc image: " + path;
            }
        }
    }
    if (!mDiscStatus.empty()) { ImGui::SameLine(); ImGui::TextUnformatted(mDiscStatus.c_str()); }

    if (!mDisc.IsOpen() || !mDiscFs.ok)
    {
        ImGui::TextDisabled("Open the game's disc image (.cue / .iso / .bin) to browse its files "
                            "and map a CD sector to a filename.");
        ImGui::End();
        return;
    }

    // Resolve an LBA to the file that contains it and print "<addr> -> path (+offset)", or a
    // disabled "no file" note. Shared by the manual resolver and the live-drive readout below.
    auto printResolved = [&](const char* label, uint32_t addr, uint32_t lba, const char* noFile) {
        if (const IsoEntry* e = mDiscFs.FileAt(lba))
            ImGui::Text("%s %u \xe2\x86\x92 %s  (+%llu)", label, addr, e->path.c_str(),
                        (unsigned long long)(uint64_t(lba - e->lba) * 2048));
        else
            ImGui::TextDisabled("%s %u \xe2\x86\x92 %s", label, addr, noFile);
    };

    // Resolve a CD read address to the file that contains it. Saturn CD addresses are FADs
    // (Frame Address = LBA + 150); toggle to enter one directly.
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputTextWithHint("##resolve", "sector / FAD (hex)", mDiscResolve, sizeof(mDiscResolve),
                             ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::Checkbox("as FAD (LBA+150)", &mDiscResolveIsFad);
    if (mDiscResolve[0])
    {
        uint32_t v = (uint32_t)std::strtoul(mDiscResolve, nullptr, 16);
        const uint32_t lba = mDiscResolveIsFad ? (v >= 150 ? v - 150 : 0) : v;
        ImGui::SameLine();
        printResolved("LBA", lba, lba, "(no file; system area or gap)");
    }

    // Live drive position: when attached to an emulator that supplies the CD tap, show the FAD
    // the drive is reading right now and resolve it to a file automatically — the hop from
    // "audio is streaming" to "\xe2\x80\xa6from THIS file on the disc".
    se_cd_status cd;
    if (mbHasData && se_get_cd_status(mContext, &cd))
    {
        ImGui::Text("Live drive: %s", CdStatusName(cd.status));
        if (cd.status != SE_CD_IDLE && cd.current_fad >= 150)
        {
            ImGui::SameLine();
            printResolved("\xc2\xb7  FAD", cd.current_fad, cd.current_fad - 150,
                          "(no file; audio track or gap)");
        }
    }

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "filter by name\xe2\x80\xa6", mDiscFilter, sizeof(mDiscFilter));
    ImGui::Separator();

    // File table. "Image offset" is where the file's data starts in the image file, so you can
    // pull it out of the disc directly. Sorted biggest-first is handy — streamed audio is
    // usually one of the largest files.
    if (ImGui::BeginTable("discfiles", 4,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Sortable))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
        ImGui::TableSetupColumn("LBA", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Image offset", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableHeadersRow();

        // Build the filtered, sorted index into mDiscFs.entries.
        std::vector<const IsoEntry*> rows;
        for (const IsoEntry& e : mDiscFs.entries)
        {
            if (e.isDir) continue;
            if (mDiscFilter[0] && e.path.find(mDiscFilter) == std::string::npos) continue;
            rows.push_back(&e);
        }
        if (ImGuiTableSortSpecs* ss = ImGui::TableGetSortSpecs())
        {
            if (ss->SpecsCount > 0)
            {
                const ImGuiTableColumnSortSpecs& c = ss->Specs[0];
                const bool asc = c.SortDirection == ImGuiSortDirection_Ascending;
                std::sort(rows.begin(), rows.end(), [&](const IsoEntry* a, const IsoEntry* b) {
                    switch (c.ColumnIndex)
                    {
                        case 1: return asc ? a->lba < b->lba : a->lba > b->lba;
                        case 2: return asc ? a->size < b->size : a->size > b->size;
                        case 3: return asc ? a->lba < b->lba : a->lba > b->lba;   // offset ~ lba
                        default: return asc ? a->path < b->path : a->path > b->path;
                    }
                });
            }
        }

        ImGuiListClipper clip;
        clip.Begin((int)rows.size());
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
            {
                const IsoEntry* e = rows[i];
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(e->path.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%u", e->lba);
                ImGui::TableNextColumn();
                if (e->size >= 1024) ImGui::Text("%u KB", e->size / 1024);
                else                 ImGui::Text("%u B", e->size);
                ImGui::TableNextColumn(); ImGui::Text("0x%llX", (unsigned long long)mDisc.UserOffset(e->lba));
            }
        ImGui::EndTable();
    }

    ImGui::End();
}

// Reconstruct the shown CPU's call stack from its current registers + memory. Cheap
// enough to run on demand (a stop, a CPU switch, or the Reconstruct button); not per
// frame.
void App::RebuildCallStack()
{
    mCallStackDirty = false;
    ++mCallStackRevision;
    CallStackOrigin& origin = mCallStackOrigin[mCallStackCpu ? 1 : 0];
    origin = CallStackOrigin();
    se_sh2_regs regs{};
    if (!mbHasData || se_get_sh2_regs(mContext, mCallStackCpu, &regs) != SE_OK)
    {
        mCallStack.Clear(mCallStackCpu);
        return;
    }
    BuildCallStack(mCallStackCpu, regs, mCallStack);
#if SE_ENABLE_DECOMPILER
    // The identity the decompiler would give the memory on screen now -- the memory just read.
    const DecompilerView view = BuildDecompilerView();
    origin.valid = view.kind != DecompViewKind::None;
    origin.sourceId = view.sourceId;
    origin.deriveSerial = view.deriveSerial;
    origin.frameNumber = view.frameNumber;
#endif
}

void App::CallStackCleared()
{
    ++mCallStackRevision;
    mCallStackOrigin[0] = mCallStackOrigin[1] = CallStackOrigin();
}

void App::BuildCallStack(int cpu, const se_sh2_regs& regs, CallStack& out)
{
#ifdef SE_ENABLE_LIVE
    // Prefer the emulator's recorded shadow stack (● Confirmed) when the live source
    // supplies one (v9+); fall back to the heuristic reconstruction otherwise.
    // Not while the panels show a scrubbed frame: the emulator's stack is the present one, and
    // pairing it with that frame's registers and memory would label it Confirmed for the wrong time.
    const bool viewingScrub = mScrubContext && mContext == mScrubContext;
    if (mbLiveSource && !viewingScrub)
    {
        se_live_call_frame wire[SE_LIVE_CALLSTACK_MAX];
        const uint32_t n = se_live_poll_callstack(&mDataSource, cpu, wire, SE_LIVE_CALLSTACK_MAX);
        if (n > 0)
        {
            std::vector<CallStackFrame> frames;
            frames.reserve(n);
            for (uint32_t i = 0; i < n; ++i)
            {
                CallStackFrame f;
                f.cpu             = cpu;
                f.callSite        = wire[i].call_site;
                f.functionAddress = wire[i].func;
                f.functionKnown   = (wire[i].func != 0);   // the emulator recorded the call
                f.currentAddress  = wire[i].func ? wire[i].func : wire[i].ret;
                f.returnAddress   = wire[i].ret;
                f.returnRecorded  = true;                  // pushed by the call the emulator saw
                f.stackPointer    = wire[i].sp;
                f.cycle           = wire[i].cycle;
                f.frameNumber     = wire[i].frame_no;
                f.confidence      = FrameConfidence::Confirmed;
                frames.push_back(f);
            }
            out.SetConfirmed(cpu, std::move(frames));
            // Graft a heuristic tail below the deepest recorded frame (recording may
            // have started mid-run), composing the reliable head with a best-effort tail.
            out.ReconcileHeuristicTail(cpu, regs, mMemBackend);
            out.ResolveCurrentFrame(cpu, mFunctionNames, mMemBackend);
            return;
        }
    }
#endif
    out.Reconstruct(cpu, regs, mMemBackend);
    out.ResolveCurrentFrame(cpu, mFunctionNames, mMemBackend);
}

// Double-clicking a frame navigates the SH-2 Assembly panel to that frame's code — the
// natural target for "where is this function". (Inspecting the frame's stack bytes is a
// separate, opt-in action: the "View Stack Memory" / "View in Memory" context items.)
void App::GoToFrame(const CallStackFrame& fr)
{
    mAssemblyPanel.GoTo(fr.cpu, FrameCodeAddress(fr));
    mPanels.assembly = true;
}

// Name a frame after its function only when there is a function to name. A stack walk recovers
// return addresses, which sit inside the caller rather than at its entry, so calling one
// "func_0x06xxxxxx" invents a function that starts mid-body -- and, worse, invites a rename that
// files a user's label under an address that is not an entry point. Where the entry is unknown
// the label says where the frame is instead.
std::string App::FrameLabel(const CallStackFrame& fr) const
{
    if (fr.functionKnown) return mFunctionNames.NameOf(fr.functionAddress);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "at %08X", fr.currentAddress);
    return buf;
}

// The address to navigate to, break on, or inspect for a frame: its entry point when known,
// otherwise the address inside it that is.
uint32_t App::FrameCodeAddress(const CallStackFrame& fr)
{
    return fr.functionKnown ? fr.functionAddress : fr.currentAddress;
}

// Call Stack — the per-CPU call chain that led to the halted instruction (see
// CALL_STACK.md). On a stop it auto-focuses and rebuilds; double-click / right-click a
// frame to drive the rest of the workspace. This phase reconstructs heuristically from
// the stack image (works on a savestate); the shadow stack (Phase 2/3) will supply
// ● Confirmed frames over the wire.
void App::DrawCallStack(IPlatform& platform)
{
    // Auto-surface when execution stops or a savestate loads (the rising edge of an
    // inspectable state), matching "the Call Stack should appear automatically".
    const bool showable = mbHasData && (!mbLiveSource || mbPaused);
    if (mFocusCallStack || (showable && !mCallStackWasShowable)) ImGui::SetNextWindowFocus();
    mFocusCallStack = false;
    mCallStackWasShowable = showable;
    if (!ImGui::Begin("Call Stack")) { ImGui::End(); return; }

    // Paused strip: a prominent banner naming why the CPU stopped, + run control.
    if (mbPaused)
    {
        se_sh2_regs r{};
        const bool haveR = mbHasData && se_get_sh2_regs(mContext, mCallStackCpu, &r) == SE_OK;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::Color(ImVec4(0.42f, 0.12f, 0.12f, 1.0f), ImVec4(0.988f, 0.886f, 0.886f, 1.0f)));
        ImGui::BeginChild("bphit", ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 2.0f + 6.0f),
                          ImGuiChildFlags_None);
        ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), ImVec4(0.647f, 0.114f, 0.141f, 1.0f)), "%s",
                           sfe::StopBannerLabel(mStepHalt.HaltActive(), mHaltFromStep, mHaltDmaWatch, mHaltUserBp,
                                                mHaltWatchArmed));
        ImGui::SameLine();
        ImGui::Text("%s SH-2", mCallStackCpu ? "Slave" : "Master");
        // While a recorded frame is shown, the banner still describes the HALT: its reason and its live
        // PC, as the Assembly header does, not the PC the recorded frame's registers hold.
        const unsigned long long recorded = sfe::RecordedFrameShown(ScrubViewUp() && Scrubbing(), ScrubShownFrame());
        if (haveR)
        {
            const bool haltedHere = mStepHalt.HaltActive() && mCallStackCpu == mStepHalt.HaltCpu();
            ImGui::SameLine();
            ImGui::Text("\xc2\xb7 PC %08X", sfe::HeaderPc(recorded != 0, haltedHere, mStepHalt.HaltPc(), r.pc));
        }
        if (recorded != 0) { ImGui::SameLine(); ImGui::Text("\xc2\xb7 viewing recorded frame #%llu", recorded); }

        const bool canStep = mbHasData && se_supports_frame_control(ControlContext());
        if (ImGui::Button("Continue")) { Continue(); }
        ImGui::SameLine();
        // Step Into / Over need an instruction-level halt (a breakpoint or prior step) so
        // the emulator is spinning in its per-instruction gate; a bare frame-pause can't
        // single-step. Step Out only needs frame control (it runs to a return address).
        // Stepping applies to the CPU that halted. Showing the other one's stack does not change
        // that, so the buttons wait until the view is of the CPU they would step.
        const bool viewingHalted = mCallStackCpu == mStepHalt.HaltCpu();
        ImGui::BeginDisabled(!mStepHalt.HaltActive() || !viewingHalted);
        if (ImGui::Button("Step Into")) { StepInto(mCallStackCpu); }
        ImGui::SetItemTooltip("Run one SH-2 instruction");
        ImGui::SameLine();
        if (ImGui::Button("Step Over")) { StepOver(mCallStackCpu); }
        ImGui::SetItemTooltip("Run one instruction; over a call, run the subroutine to its return");
        ImGui::EndDisabled();
        ImGui::SameLine();
        // Enabled only when the recorded call frame says where this function returns to. (The tooltip
        // names that address; PR is not it once the function has called anything.) Judged on the LIVE
        // halt, as StepOut and the Assembly header do, so a scrubbed frame does not change the answer.
        const StepOutDecision& out = StepOutOffer();
        ImGui::BeginDisabled(!canStep || !viewingHalted || !out.Ok());
        if (ImGui::Button("Step Out")) { StepOut(mCallStackCpu); }
        if (out.Ok())
            ImGui::SetItemTooltip("Run to the current frame's return address (%08X)", out.target.returnAddress);
        else
            ImGui::SetItemTooltip("%s", viewingHalted ? out.WhyAsSentence().c_str() : "Stepping applies to the CPU that halted");
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // CPU selector + Reconstruct. The heuristic stack is a best-effort reconstruction;
    // Reconstruct forces a rebuild (e.g. after editing memory).
    const char* cpuNames[] = { "Master SH-2", "Slave SH-2" };
    ImGui::SetNextItemWidth(140.0f);
    if (ImGui::Combo("##cscpu", &mCallStackCpu, cpuNames, 2)) mCallStackDirty = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("Reconstruct")) mCallStackDirty = true;
    ImGui::SetItemTooltip(
        "Rebuild this CPU's call stack by rescanning its registers and stack memory.\n"
        "The stack is built automatically when execution stops; use this to refresh it\n"
        "after editing memory or registers, or if the frames below look stale or wrong.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Load Symbols\xe2\x80\xa6"))
    {
        std::string path;
        if (platform.OpenFileDialogFiltered(path, "Symbol / map files", "txt,map,sym"))
        {
            std::string err;
            const size_t n = mFunctionNames.Import(path.c_str(), &err);
            if (n) { SaveFunctionNames(); mCallStackDirty = true; }   // persist; frame #0 names itself from the store when built
            mLog.Info(n ? ("Imported " + std::to_string(n) + " symbols from " + path)
                        : std::string("No symbols found in " + path));
            if (!err.empty()) mLog.Error("Symbol map: " + err);
            else if (mFunctionNames.SkippedLines())
                mLog.Warn(path + ": " + std::to_string(mFunctionNames.SkippedLines()) + " line(s) are not \"<hex-address> <name>\" (an address is eight hex digits, or 0x and up to eight) and were skipped (a line that begins with the letters a-f alone, like \"dead\", or with a number below 80000 without 0x, like \"2026\", may be an old unpadded address: write it as eight digits, e.g. 0000DEAD, or put a remark after a semicolon); they stay in the file (the first is line " +
                          std::to_string(mFunctionNames.FirstSkippedLine()) + ")");
        }
    }
    ImGui::SetItemTooltip("Import a symbol / map file: \"<hex-addr> <name>\" per line");

    if (!showable)
    {
        ImGui::TextDisabled(mbHasData ? "Available when execution is paused."
                                      : "Load a savestate or connect to a running game.");
        ImGui::End();
        return;
    }

    if (mCallStackDirty || mCallStack.Empty(mCallStackCpu)) RebuildCallStack();

    const std::vector<CallStackFrame>& frames = mCallStack.Frames(mCallStackCpu);
    if (frames.empty())
    {
        ImGui::TextDisabled("No stack could be recovered.");
        ImGui::End();
        return;
    }

    // Draw a confidence glyph into the current cell: filled green (confirmed), filled
    // yellow (probable), gray outline (heuristic) — font-independent so it renders
    // anywhere. Returns after advancing past the drawn dot.
    auto confGlyph = [](FrameConfidence c) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float rad = ImGui::GetFontSize() * 0.30f;
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 ctr(p.x + rad + 2.0f, p.y + ImGui::GetTextLineHeight() * 0.5f);
        ImU32 col = (c == FrameConfidence::Confirmed) ? ui::Color(IM_COL32(90, 200, 110, 255), IM_COL32(22,117,60,255))
                  : (c == FrameConfidence::Probable)  ? ui::Color(IM_COL32(225, 195, 70, 255), IM_COL32(128,91,0,255))
                                                      : ui::Color(IM_COL32(150, 150, 150, 255), IM_COL32(89,101,121,255));
        if (c == FrameConfidence::Heuristic) dl->AddCircle(ctr, rad, col, 12, 1.5f);
        else                                 dl->AddCircleFilled(ctr, rad, col, 12);
        ImGui::Dummy(ImVec2(rad * 2.0f + 4.0f, ImGui::GetTextLineHeight()));
    };
    auto confName = [](FrameConfidence c) {
        return c == FrameConfidence::Confirmed ? "Confirmed (recorded call/return)"
             : c == FrameConfidence::Probable  ? "Probable (return addr after a bsr/jsr)"
                                               : "Heuristic (unverified code pointer)";
    };

    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    // The frame table and the Frame Detail section below it share the panel, split at a
    // boundary the user drags. Frame #0's detail runs to about eight lines, which the old
    // fixed 6.5-line reservation overflowed; each section now scrolls its own contents.
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    const float avail = ImGui::GetContentRegionAvail().y;
    const float minTable = lh * 3.0f;
    const float minDetail = lh * 2.0f;
    // Only adopt a height while the panel can honour both minimums: a squeezed dock is
    // drawn at the clamp but must not latch it as the user's choice, or widening the panel
    // again would leave the table stuck at three rows.
    const bool roomy = avail - SplitterHeight() >= minTable + minDetail;
    // First draw with nothing stored: leave room for a fully expanded frame #0 detail.
    if (mCallStackSplit <= 0.0f && roomy) mCallStackSplit = avail - lh * 8.0f;
    const float tableH = SplitTopHeight(mCallStackSplit, avail, minTable, minDetail);
    if (roomy) mCallStackSplit = tableH;   // drag from where the boundary actually is
    if (ImGui::BeginTable("callstack", 6, tf, ImVec2(0.0f, tableH)))
    {
        ImGui::TableSetupColumn("",        ImGuiTableColumnFlags_WidthFixed, 22.0f);
        ImGui::TableSetupColumn("#",       ImGuiTableColumnFlags_WidthFixed, 22.0f);
        ImGui::TableSetupColumn("Function / Label", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Return",  ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("SP",      ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("Source",  ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        const int selected = mCallStack.Selected(mCallStackCpu);
        for (int i = 0; i < static_cast<int>(frames.size()); ++i)
        {
            const CallStackFrame& fr = frames[i];
            ImGui::TableNextRow();
            ImGui::PushID(i);

            ImGui::TableNextColumn();
            confGlyph(fr.confidence);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", confName(fr.confidence));

            ImGui::TableNextColumn();
            ImGui::Text("%d", i);

            ImGui::TableNextColumn();
            // Selectable spanning the name cell drives select + double-click navigate.
            const std::string name = FrameLabel(fr);
            const bool isSel = (i == selected);
            // Route the row flags through the shared helper (the panel-interaction tests pin
            // this); the row has no interactive cells to its right, so no AllowOverlap, but it
            // navigates on double-click.
            if (ImGui::Selectable(name.c_str(), isSel,
                                  RowSelectableFlags(false) | ImGuiSelectableFlags_AllowDoubleClick))
            {
                mCallStack.Select(mCallStackCpu, i);
                if (ImGui::IsMouseDoubleClicked(0)) GoToFrame(fr);
            }
            if (ImGui::BeginPopupContextItem("csctx"))
            {
                mCallStack.Select(mCallStackCpu, i);
                if (ImGui::MenuItem("Go to Call Site", nullptr, false, fr.callSite != 0))
                { mAssemblyPanel.GoTo(fr.cpu, fr.callSite); mPanels.assembly = true; }
                // Disabled, not silently redirected, when the entry point is unknown: "Go to
                // Return Address" below is the honest version of that navigation.
                if (ImGui::MenuItem("Go to Function", nullptr, false, fr.functionKnown))
                { mAssemblyPanel.GoTo(fr.cpu, fr.functionAddress); mPanels.assembly = true; }
                if (ImGui::MenuItem("Go to Return Address"))
                { mAssemblyPanel.GoTo(fr.cpu, fr.returnAddress); mPanels.assembly = true; }
#if SE_ENABLE_DECOMPILER
                // The frame's entry when it is known; otherwise an address inside the function, from
                // which the panel finds the entry itself and says how it did.
                if (ImGui::MenuItem("Decompile"))
                {
                    mDecompilerPanel.ShowFunctionContaining(fr.cpu, fr.functionKnown ? fr.functionAddress
                                                                                     : fr.currentAddress);
                    mPanels.decompiler = true;
                }
#endif
                // The "Go to ..." items drive the Assembly panel (code); the "View ..." items
                // drive the Memory panel: this frame's code bytes, and its stack image.
                if (ImGui::MenuItem("View in Memory"))
                { mHexEditor.GoTo(FrameCodeAddress(fr)); mPanels.hexEditor = true; }
                if (ImGui::MenuItem("View Stack Memory"))
                { mHexEditor.GoTo(fr.stackPointer); mPanels.hexEditor = true; }
                if (ImGui::MenuItem("Add Address to Watch"))
                {
                    AddAddressWatch("stack", fr.stackPointer, WatchType::Pointer);
                }
                // Execution BPs are shared across both SH-2s, so the frame's own cpu plays
                // no part in where this lands — it would only ever collide by address.
                if (ImGui::MenuItem("Set Execution Breakpoint"))
                { mBreakpoints.EnableExecution(FrameCodeAddress(fr)); }
                // A rename is stored against an address, so offering it for a frame whose
                // entry point is unknown would file the name under a mid-function address and
                // then show it for every other frame that returns near there.
                if (ImGui::MenuItem("Rename Function...", nullptr, false, fr.functionKnown))
                {
                    mRenameAddr = fr.functionAddress;
                    std::snprintf(mRenameBuf, sizeof(mRenameBuf), "%s", mFunctionNames.UserName(fr.functionAddress).c_str());
                    mRenameOpen = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Copy Stack"))
                {
                    std::string dump;
                    char ln[160];
                    for (int k = 0; k < static_cast<int>(frames.size()); ++k)
                    {
                        const CallStackFrame& g = frames[k];
                        std::snprintf(ln, sizeof(ln), "#%d  %-24s ret=%08X sp=%08X\n", k,
                                      FrameLabel(g).c_str(),
                                      g.returnAddress, g.stackPointer);
                        dump += ln;
                    }
                    ImGui::SetClipboardText(dump.c_str());
                }
                ImGui::EndPopup();
            }

            ImGui::TableNextColumn();
            ImGui::Text("%08X", fr.returnAddress);
            ImGui::TableNextColumn();
            ImGui::Text("%08X", fr.stackPointer);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(i == 0 ? "Current" : "");

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Selected-frame detail: what's recoverable for the highlighted frame. PC, return,
    // and SP are always known; the full register file (and the SH-2 ABI argument
    // registers r4-r7) are recoverable only for frame #0 — the CPU's live registers ARE
    // that frame's. Deeper frames would need per-frame captures (a future extension).
    // tableH == 0 means the panel is too short to split at all: the table filled it and
    // there is nothing left to put the detail in.
    if (tableH > 0.0f)
    {
        // True once, when the drag is released, so the INI is written per drag not per frame.
        if (HorizontalSplitter("##csplit", mCallStackSplit, avail, minTable, minDetail))
            mSettingsDirty = true;

        ImGui::BeginChild("csdetail");
        const int sel = mCallStack.Selected(mCallStackCpu);
        if (sel >= 0 && sel < static_cast<int>(frames.size()))
        {
            const CallStackFrame& fr = frames[sel];
            ImGui::SeparatorText("Frame Detail");
            ImGui::Text("#%d  %s", sel, FrameLabel(fr).c_str());
            // "Func" is the function's *entry point*, and it is blank when nothing recovered
            // one: a shadow-stack frame records it and a bsr call site encodes it, but a jsr
            // through a register does not, and neither does a bare stack walk. "At" is the
            // address the frame really is at -- the halted PC, or a caller's return address.
            if (fr.functionKnown)
                ImGui::Text("Func %08X   At %08X   Return %08X   SP %08X", fr.functionAddress,
                            fr.currentAddress, fr.returnAddress, fr.stackPointer);
            else
                ImGui::Text("Func unknown   At %08X   Return %08X   SP %08X", fr.currentAddress,
                            fr.returnAddress, fr.stackPointer);
            if (fr.callSite) ImGui::Text("Call site %08X", fr.callSite);
            if (fr.confidence == FrameConfidence::Confirmed && (fr.cycle || fr.frameNumber))
                ImGui::TextDisabled("recorded: cycle %llu, frame %u",
                                    static_cast<unsigned long long>(fr.cycle), fr.frameNumber);

            se_sh2_regs r{};
            const bool haveRegs = (sel == 0) && mbHasData &&
                                  se_get_sh2_regs(mContext, mCallStackCpu, &r) == SE_OK;
            if (haveRegs)
            {
                ImGui::SeparatorText("Arguments (r4-r7, SH-2 ABI)");
                ImGui::Text("r4 %08X   r5 %08X", r.r[4], r.r[5]);
                ImGui::Text("r6 %08X   r7 %08X", r.r[6], r.r[7]);
                if (ImGui::TreeNode("Registers"))
                {
                    for (int row = 0; row < 4; ++row)
                        ImGui::Text("r%-2d %08X  r%-2d %08X  r%-2d %08X  r%-2d %08X",
                                    row, r.r[row], row + 4, r.r[row + 4],
                                    row + 8, r.r[row + 8], row + 12, r.r[row + 12]);
                    ImGui::Text("PR %08X  SR %08X  GBR %08X  VBR %08X", r.pr, r.sr, r.gbr, r.vbr);
                    ImGui::TreePop();
                }
            }
            else if (sel != 0)
            {
                ImGui::TextDisabled("Registers for caller frames need per-frame captures.");
            }
        }
        ImGui::EndChild();
    }

    ImGui::End();
}

// Rename Function modal: one for the whole app (Call Stack, SH-2 Pseudocode).
void App::DrawRenameFunctionModal()
{
    if (mRenameOpen) { ImGui::OpenPopup("Rename Function"); mRenameOpen = false; }
    if (ImGui::BeginPopupModal("Rename Function", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("Function at %08X", mRenameAddr);
        // A reserved spelling of another function's address would make a name the assembler refuses.
        const auto refuse = [this](const char* text) { return ReservedNameConflict(text, mRenameAddr); };
        if (NameDialogBody(mRenameBuf, sizeof(mRenameBuf), refuse) == NameDialogResult::Ok)
        {
            mFunctionNames.Rename(mRenameAddr, mRenameBuf);
            SaveFunctionNames();
            mCallStackDirty = true;   // frame #0's entry came from the store when the stack was built
        }
        ImGui::EndPopup();
    }
}

// Hex Editor — raw memory view/edit over the shared backend (same source as Watch).
void App::DrawHexEditor()
{
    mHexEditor.Draw(mMemBackend, mbLiveSource, ImGui::GetIO().DeltaTime);
    // Right-click "Find selection in data directory" raised inside the panel.
    std::vector<uint8_t> bytes;
    std::string label;
    if (mHexEditor.TakeSearchRequest(bytes, label)) BeginByteSearch(std::move(bytes), label);
    // Right-click "Add breakpoint" (read/write/either, byte/short/long) raised in the panel.
    HexEditorPanel::BreakpointRequest bpr;
    if (mHexEditor.TakeBreakpointRequest(bpr))
    {
        const BpKind kind = bpr.kind == 1 ? BpKind::MemRead
                          : bpr.kind == 2 ? BpKind::MemWrite
                          : BpKind::MemReadWrite;
        mBreakpoints.AddMemory(bpr.address, bpr.size, kind);
    }
#ifdef SE_ENABLE_LIVE
    // Right-click "Find in game files (for patching)" — open the context-bytes popup, then
    // search the game files and let the user accept matches into the patch library.
    HexEditorPanel::LocateRequest loc;
    if (mHexEditor.TakeLocateRequest(loc))
    {
        mLocatePending = loc;
        mOpenLocatePopup = true;
    }
#endif
}

// Saturn control pad. BuildUI forwards the final arbitrated state after the
// auxiliary playback and macro tools have also had a chance to update it.
void App::DrawController(IPlatform& platform)
{
    if (ImGui::Begin(kControllerPanel, nullptr, ImGuiWindowFlags_MenuBar))
    {
        if (ImGui::BeginMenuBar())
        {
            if (ImGui::BeginMenu("Debug"))
            {
                ImGui::MenuItem("Log input to Log window", nullptr,
                                &mLog.CategoryVisible(LogCategory::Input));
                ImGui::SetItemTooltip("Show the INPUT category in the Log window: each pad "
                                      "mask SE transmits, plus the emulator's receive / "
                                      "translate / merge lines and its own host keypresses.\n"
                                      "Same switch as the Log panel's INPUT filter chip.");
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }
        mController.Draw(mbLiveSource, mControllerFrame, platform);
    }
    else
    {
        mController.ReleaseManualInput();
    }
    ImGui::End();
}

// Decode an SE_PAD_* mask into a readable "UP|RIGHT|A" string (or "(none)"), for the
// input diagnostic log line below.
static std::string DescribePad(unsigned int mask)
{
    static const struct { unsigned int bit; const char* name; } kNames[] = {
        {SE_PAD_UP,"UP"}, {SE_PAD_DOWN,"DOWN"}, {SE_PAD_LEFT,"LEFT"}, {SE_PAD_RIGHT,"RIGHT"},
        {SE_PAD_A,"A"}, {SE_PAD_B,"B"}, {SE_PAD_C,"C"}, {SE_PAD_X,"X"}, {SE_PAD_Y,"Y"},
        {SE_PAD_Z,"Z"}, {SE_PAD_L,"L"}, {SE_PAD_R,"R"}, {SE_PAD_START,"START"},
    };
    std::string s;
    for (const auto& n : kNames)
        if (mask & n.bit) { if (!s.empty()) s += '|'; s += n.name; }
    return s.empty() ? "(none)" : s;
}

void App::SendInput(unsigned int mask)
{
    const int port = mController.Port();
    if (mask == mInputMask && port == mInputPort) { return; }   // only send on change (the glue latches)
#ifdef SE_ENABLE_LIVE
    // The pad moved to another port while a button was down: release the port we left,
    // otherwise the emulator keeps that button latched on it.
    if (mbLiveSource && port != mInputPort && mInputMask != 0)
        se_live_send_input(&mDataSource, static_cast<uint32_t>(mInputPort), 0);
#endif
    mInputMask = mask;
    mInputPort = port;
#ifdef SE_ENABLE_LIVE
    if (mbLiveSource)
    {
        se_live_send_input(&mDataSource, static_cast<uint32_t>(mController.Port()), mask);
        mController.NotifyStateSent(mControllerFrame, mask);
        // Diagnostic: show exactly what SE transmits to the emulator, so a
        // key-that-does-nothing shows up as either the right mask (emulator-side issue)
        // or the wrong/empty mask (a binding issue on our side). Always recorded under
        // LogCategory::Input — the panel's INPUT chip is the visibility switch, so gating
        // it here as well would leave the chip showing nothing when turned on.
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Input -> port %u: 0x%04X %s",
                      mController.Port(), mask & SE_PAD_ALL, DescribePad(mask).c_str());
        mLog.Push(LogCategory::Input, buf,
                  mContext ? static_cast<uint32_t>(se_frame_number(mContext)) : 0);
    }
#endif
}

// Push the current breakpoint set to the live emulator when it changes. Serializes
// every breakpoint into the wire descriptor (address + size + flags) the LiveDriver
// forwards with a BKP command. No-op off a live source or when nothing changed.
void App::SyncBreakpointsToLive()
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource) { return; }
    // Re-sync when the user set changes OR the transient step breakpoint was added/removed.
    // Taken first: it is a one-shot flag, and it was false in the case this returns on.
    const bool stepTargetDirty = mStepHalt.TakeStepTargetDirty();
    if (mBreakpoints.Generation() == mLastBpGeneration && !stepTargetDirty) { return; }
    mLastBpGeneration = mBreakpoints.Generation();

    const std::vector<Breakpoint>& all = mBreakpoints.All();
    std::vector<uint8_t> descs;
    descs.reserve((all.size() + 1) * SE_LIVE_BKPT_DESC_LEN);
    auto put32 = [&descs](uint32_t w) {
        for (int i = 0; i < 4; ++i) descs.push_back(static_cast<uint8_t>(w >> (8 * i)));
    };
    // Emit one 12-byte wire descriptor: address + size + (kind|cpu|enabled) flags.
    auto putDesc = [&](uint32_t address, uint32_t size, uint32_t kind, int cpu, bool enabled) {
        uint32_t flags = kind & SE_LIVE_BP_KIND_MASK;
        if (cpu != 0) { flags |= SE_LIVE_BP_CPU_SLAVE; }
        if (enabled)  { flags |= SE_LIVE_BP_ENABLED; }
        put32(address);
        put32(size);
        put32(flags);
    };
    for (const Breakpoint& b : all)
    {
        uint32_t kind = 0;   // 0 exec, 1 read, 2 write, 3 read/write
        switch (b.kind)
        {
            case BpKind::Execution:    kind = 0; break;
            case BpKind::MemRead:      kind = 1; break;
            case BpKind::MemWrite:     kind = 2; break;
            case BpKind::MemReadWrite: kind = 3; break;
        }
        // b.cpu is always 0 for an Execution breakpoint (shared across both SH-2s — see
        // BreakpointManager.h), so this only ever tags a SLAVE cpu flag for a memory watchpoint.
        putDesc(b.address, b.size, kind, b.cpu, b.enabled);
    }
    uint32_t count = static_cast<uint32_t>(all.size());
    if (mStepHalt.StepTargetActive())   // append the transient step breakpoint (execution, enabled)
    {
        // PC breakpoints are shared across both SH-2s, so the transient carries no CPU.
        putDesc(mStepHalt.StepTargetAddr(), 0u, 0u, 0, true);
        ++count;
    }
    se_live_set_breakpoints(&mDataSource, descs.data(), count);
#endif
}

// --- Instruction stepping (Step Into / Over / Out) --------------------------------
// Step Into is a true instruction step (IST verb). Step Over and Step Out reuse the
// breakpoint machinery: install a transient one-shot breakpoint at the computed target
// (return site / caller) and resume, letting it run at native speed; the stop handler
// retires the transient once hit. All operate on the halted CPU.

// Resume the halted emulator (the shared "Continue" used by the toolbar, both run-control
// strips, Run to Here, and the step helpers). No-op without live frame control.
void App::Continue()
{
    se_context* const ctl = ControlContext();   // the emulator, not the scrub view the panel may be showing
    if (mbHasData && se_supports_frame_control(ctl))
    {
        se_frame_resume(ctl);
        LeaveScrubForRun();
        mbPaused = false;
        mStepHalt.Resumed();   // the halt left behind is re-reported for a frame or two: not a new stop
    }
}

// The SH-2 a step applies to: the one that halted. The server's instruction step runs whichever CPU
// the stop latched, and a transient step breakpoint is completed only by the CPU recorded with it
// (StepHaltMachine), so the CPU shown in the panel the button was clicked in -- which can be the
// other one -- does not choose. The panels disable their step buttons while showing the other CPU,
// so this is only ever asked about the one the user is looking at.
int App::SteppedCpu() const
{
    return mStepHalt.HaltCpu() == 1 ? 1 : 0;
}

void App::RunToTransient(uint32_t addr, int cpu)
{
    if (mStepHalt.StepInFlight()) return;   // a step is already resuming the CPU; don't issue another
    // PC breakpoints are shared across both SH-2s, so the emulator stops whichever core reaches the
    // transient first; the machine records which one the step is waiting for. Arming the hold here
    // rather than after the resume is safe -- nothing between the two consults it.
    mStepHalt.BeginRunTo(addr, cpu);
    SyncBreakpointsToLive();   // ship the transient breakpoint before resuming
    Continue();
}

bool App::LiveHas(uint32_t cap) const
{
#ifdef SE_ENABLE_LIVE
    if (!mbLiveSource) return true;   // not a live source: nothing here is gated on the emulator
    if (se_live_server_version(&mDataSource) < SE_LIVE_MINVER_CAPS) return true;
    return (mLiveCaps & cap) != 0;
#else
    (void)cap;
    return true;
#endif
}

void App::StepInto(int cpu)
{
    (void)cpu;   // the halted CPU, always: see SteppedCpu
    if (mStepHalt.StepInFlight()) return;   // a step is already resuming the CPU; don't issue another
    if (!LiveHas(SE_LIVE_CAP_INSN_STEP))
    {
        // Asked of a build that cannot step, the request would release the halt and the CPU would
        // run on with nothing to stop it.
        mLog.Warn("Step Into: this emulator build cannot single-step (a Mednafen built with --disable-debugger, or Yabause).");
        return;
    }
#ifdef SE_ENABLE_LIVE
    se_live_step_insn(&mDataSource, 1);
#endif
    if (sfe::PlanCommand(sfe::DebugCommand::StepInto, true, Scrubbing() || ScrubViewUp()).leaveScrub)
        LeaveScrubForRun();   // moving the game on ends the scrub, as Play does
    mbPaused = false;
    mStepHalt.Resumed();
    mStepHalt.BeginStep();   // hold the halted UI until the re-halt lands
}

void App::StepOver(int cpu)
{
    // If the instruction at PC is a subroutine call, run to the return site (PC + 4, past
    // the SH-2 delay slot — the address the call pushes to PR); otherwise Step Over
    // degenerates to a single-instruction step. IsSh2CallOpcode matches exactly bsr/bsrf/jsr
    // (not trapa, whose return is PC+2), the same set the glue's SeMdfnTrackFlow uses.
    (void)cpu;   // the halted CPU, always: see SteppedCpu
    if (mStepHalt.StepInFlight()) return;   // a step is already in flight
    if (!LiveHas(SE_LIVE_CAP_EXEC_BP) || !LiveHas(SE_LIVE_CAP_INSN_STEP))
    {
        mLog.Warn("Step Over: this emulator build cannot step or halt at breakpoints (a Mednafen built "
                  "with --disable-debugger, or Yabause).");
        return;
    }
    const int stepped = SteppedCpu();
    // The instruction at the HALT, not at the recorded frame on screen: read the live emulator's
    // registers and memory (the backend follows mContext).
    ScopedContextSwap liveRead(&mContext, ControlContext());
    se_sh2_regs r{};
    if (!mbHasData || se_get_sh2_regs(mContext, stepped, &r) != SE_OK) { return; }
    bool isSubCall = false;
    std::vector<MemoryReadRequest> reqs{ { r.pc, 2 } };
    std::vector<MemoryReadResult> res = mMemBackend.ReadMemoryBatch(reqs);
    if (!res.empty() && res[0].success && res[0].bytes.size() >= 2)
    {
        const uint16_t op = static_cast<uint16_t>((res[0].bytes[0] << 8) | res[0].bytes[1]);
        isSubCall = IsSh2CallOpcode(op);
    }
    if (isSubCall) { RunToTransient(r.pc + 4, stepped); }
    else           { StepInto(stepped); }
}

void App::StepOut(int cpu)
{
    (void)cpu;   // the halted CPU, always: see SteppedCpu
    if (mStepHalt.StepInFlight()) return;   // a step is already in flight
    const StepOutDecision d = DecideStepOut();   // fresh, not the panels' copy from earlier this frame
    if (!d.canHalt)
    {
        mLog.Warn("Step Out: this emulator build cannot halt at breakpoints (Mednafen built with --disable-debugger).");
        return;
    }
    if (!d.haveRegs) { return; }
    if (!d.target.ok)
    {
        mLog.Warn(std::string("Step Out: cannot tell where this function returns to \xe2\x80\x94 ") +
                  d.target.why + ". Use Step Over, or Run to Here at the return address.");
        return;
    }
    RunToTransient(d.target.returnAddress, SteppedCpu());
}

// What StepOut will do, worked out from the live halt. PR is not the frame's return address once the
// function has made a call of its own, so the target comes from the recorded call frame
// (ChooseStepOutTarget says why that is the only answer it trusts). Built fresh: the Call Stack panel's
// copy follows whichever CPU and frame it shows.
App::StepOutDecision App::DecideStepOut()
{
    StepOutDecision d;
    d.canHalt = LiveHas(SE_LIVE_CAP_EXEC_BP);
    if (!d.canHalt) return d;
    const int stepped = SteppedCpu();
    ScopedContextSwap liveRead(&mContext, ControlContext());   // the halt's registers, stack and shadow stack
    se_sh2_regs r{};
    if (!mbHasData || se_get_sh2_regs(mContext, stepped, &r) != SE_OK)
    {
        d.target.why = "The halted CPU's registers are not available";
        return d;
    }
    d.haveRegs = true;
    CallStack stack;
    BuildCallStack(stepped, r, stack);
    d.target = ChooseStepOutTarget(stack.Frames(stepped), r);
    return d;
}

const App::StepOutDecision& App::StepOutOffer()
{
    // Deciding polls the emulator's recorded call stack and reads stack memory, which is too much to do
    // every UI frame for two buttons' enabled state. The answer only changes when the halt does, so it
    // is redone at once for a new halt (CPU or PC) and otherwise a few times a second. StepOut itself
    // always decides afresh.
    const int frame = ImGui::GetFrameCount();
    const bool sameHalt = mStepOutOfferFrame >= 0 && mStepOutOfferCpu == mStepHalt.HaltCpu() &&
                          mStepOutOfferPc == mStepHalt.HaltPc() && mStepOutOfferHalted == mStepHalt.HaltActive();
    if (!sameHalt || frame - mStepOutOfferFrame >= 15)
    {
        mStepOutOffer = DecideStepOut();
        mStepOutOfferFrame = frame;
        mStepOutOfferCpu = mStepHalt.HaltCpu();
        mStepOutOfferPc = mStepHalt.HaltPc();
        mStepOutOfferHalted = mStepHalt.HaltActive();
    }
    return mStepOutOffer;
}

void App::DrawVdpOutput(IPlatform& platform)
{
    if (ImGui::Begin("VDP Output"))
    {
        // Composite only when this window is actually on screen: a tab behind another, a
        // collapsed window or a closed panel needs no pixels. (A screenshot renders for itself.)
        RenderFrameToTexture(platform);
        // Reserve a strip at the bottom for the transport bar (live sources only).
        // The compare row wraps, so its height depends on the width it is drawn at.
        const float transportH = mbLiveSource
            ? (ImGui::GetFrameHeightWithSpacing() + CompareRowHeight(ImGui::GetContentRegionAvail().x) + 6.0f)
            : 0.0f;
        const ImVec2 vpContentStart = ImGui::GetCursorScreenPos();
        const ImVec2 vpFullAvail    = ImGui::GetContentRegionAvail();
        if (!mbHasData || mFrameTexture == 0)
        {
            ImGui::TextDisabled("No data loaded. File > Open Memory Dump...");
        }
        else
        {
            // Display the frame at the Saturn's 4:3 output aspect, centred and
            // letterbox/pillarboxed. The framebuffer's pixel count (320/352/640 wide,
            // 224/240/256/480 tall) is stretched to fill that 4:3 area exactly as the
            // hardware does — drawing the pixels square (e.g. 320x224 = 1.43:1) makes
            // everything look too wide. Horizontal and vertical scales therefore differ,
            // so the sprite overlays and hit-test use separate X/Y factors.
            const ImVec2 avail(vpFullAvail.x, std::max(1.0f, vpFullAvail.y - transportH));
            ImVec2 imgPos;
            const ImVec2 fit = FitToDisplayAspect(avail, imgPos);
            const float scaleX = (mFrameWidth > 0) ? fit.x / mFrameWidth : 1.0f;
            const float scaleY = (mFrameHeight > 0) ? fit.y / mFrameHeight : 1.0f;
            ImGui::SetCursorScreenPos(imgPos);
            ImGui::Image(mFrameTexture, fit);
            // Own mouse presses over the image so a drag moves the sprite rather
            // than treating the image as empty space and moving a floating panel.
            ImGui::SetCursorScreenPos(imgPos);
            ImGui::InvisibleButton("##vdp-output-input", fit);

            ImDrawList* dl = ImGui::GetWindowDrawList();

            // The source dimensions the compositor rendered at, shown at 4:3 aspect.
            char res[32];
            std::snprintf(res, sizeof(res), "%dx%d", mFrameWidth, mFrameHeight);
            ImageCornerLabel(imgPos, res);

            const ImVec2 spriteSpace = Vdp1CoordinateSize();
            auto toScreen = [&](const se_vec2& c)
            {
                return ImVec2(imgPos.x + c.x * fit.x / spriteSpace.x,
                              imgPos.y + c.y * fit.y / spriteSpace.y);
            };

            // Only walk the sprite list when an overlay actually needs it.
            const bool wantOverlays = mRenderOpts.show_bounding_boxes || mRenderOpts.show_wireframe ||
                                      mRenderOpts.show_object_numbers || !mSelection.empty();
            const size_t spriteCount = wantOverlays ? se_sprite_count(mContext) : 0;
            for (size_t i = 0; i < spriteCount; ++i)
            {
                se_sprite_2d sprite;
                if (se_get_sprite_2d(mContext, i, &sprite) != SE_OK)
                {
                    continue;
                }
                const bool selected = IsSelected(static_cast<int>(sprite.command_index));
                if (mRenderOpts.show_bounding_boxes || selected)
                {
                    const ImVec2 c0 = toScreen(sprite.corners[0]);
                    const ImVec2 c1 = toScreen(sprite.corners[1]);
                    const ImVec2 c2 = toScreen(sprite.corners[2]);
                    const ImVec2 c3 = toScreen(sprite.corners[3]);
                    if (selected)
                    {
                        // Tint the fill and draw a thick outline in the theme's
                        // selection color so a selection made elsewhere (e.g. the
                        // VRAM Map) is obvious and consistent across panels.
                        const ImU32 sel = ui::SelectionOutline();
                        dl->AddQuadFilled(c0, c1, c2, c3, (sel & 0x00FFFFFFu) | (60u << 24));
                        dl->AddQuad(c0, c1, c2, c3, sel, 3.0f);
                    }
                    else
                    {
                        dl->AddQuad(c0, c1, c2, c3, IM_COL32(230, 210, 60, 130), 1.0f);
                    }
                }
                if (mRenderOpts.show_wireframe && !selected)
                {
                    // The geometry rather than the picture: the sprite's edges in the order the
                    // command lists its vertices, with each vertex marked and A (the first) set
                    // apart so a flipped or rotated sprite's orientation can be read off it. The
                    // bounding box above is drawn in yellow; this is a different colour so the two
                    // can be on together. Works with the Sprites layer off, which is the point.
                    const ImVec2 c[4] = { toScreen(sprite.corners[0]), toScreen(sprite.corners[1]),
                                          toScreen(sprite.corners[2]), toScreen(sprite.corners[3]) };
                    const ImU32 wire = IM_COL32(70, 215, 255, 230);
                    for (int e = 0; e < 4; ++e) dl->AddLine(c[e], c[(e + 1) % 4], wire, 1.0f);
                    for (int v = 1; v < 4; ++v) dl->AddCircleFilled(c[v], 2.5f, wire);
                    dl->AddCircleFilled(c[0], 3.5f, IM_COL32(255, 90, 200, 240));
                }
                if (mRenderOpts.show_object_numbers)
                {
                    char num[8];
                    std::snprintf(num, sizeof(num), "%u", sprite.object_number);
                    dl->AddText(toScreen(sprite.corners[0]), IM_COL32(255, 240, 80, 220), num);
                }
            }

            bool startSpriteDrag = false;
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                const ImVec2 mouse = ImGui::GetMousePos();
                const int vx = static_cast<int>((mouse.x - imgPos.x) / scaleX);
                const int vy = static_cast<int>((mouse.y - imgPos.y) / scaleY);
                size_t hitCommand = 0;
                if (se_hit_test(mContext, vx, vy, &hitCommand) == SE_OK)
                {
                    startSpriteDrag = ImGui::GetIO().KeyShift && IsSelected(static_cast<int>(hitCommand));
                    if (startSpriteDrag)
                        mSelectedCommand = static_cast<int>(hitCommand);
                    else
                        SelectCommand(static_cast<int>(hitCommand), ImGui::GetIO().KeyShift);
                    RevealSelectionInTables();
                }
            }
            MoveSelectedSprite(imgPos, fit, startSpriteDrag);
            if (mShowTooltips && mSelectedCommand >= 0 &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Hold Shift and left-drag a selected sprite to move it.\n"
                                  "Release the mouse button or Shift to leave it in place.");
        }

        // Transport bar pinned to the bottom of the view: prev / play-pause / scrub / next.
        if (transportH > 0.0f)
        {
            ImGui::SetCursorScreenPos(
                ImVec2(vpContentStart.x, vpContentStart.y + vpFullAvail.y - transportH + 4.0f));
            ImGui::Separator();
            DrawTransportBar();
        }
    }
    ImGui::End();
}

void App::MoveSelectedSprite(ImVec2 imagePos, ImVec2 imageSize, bool startAllowed)
{
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = ImGui::GetMousePos();
    const int frame = ImGui::GetFrameCount();
    if (mSpriteMoveFrame != frame - 1)
    {
        mSpriteMove.active = false;
        mSpriteMove.leftWasDown = io.MouseDown[0]; // don't resume a hidden gesture
    }
    mSpriteMoveFrame = frame;
    se_command command {};
    const bool haveCommand = mSelectedCommand >= 0 &&
        se_get_command(mContext, static_cast<size_t>(mSelectedCommand), &command) == SE_OK;
    bool eligible = haveCommand && (mSpriteMove.active || startAllowed) && ImGui::IsItemHovered() &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !io.WantTextInput && (!ImGui::IsAnyItemActive() || ImGui::IsItemActive()) &&
        !io.MouseDown[1] && !io.MouseDown[2] &&
        !ImGui::IsKeyPressed(ImGuiKey_Escape) && imageSize.x > 0 && imageSize.y > 0 &&
        mMemBackend.CanWrite(kVdp1VramBase + command.table_address);
    Vdp1CommandBytes current {};
    if (eligible)
        eligible = se_read_vram(mContext, SE_VRAM_KIND_VDP1_VRAM, command.table_address,
                                current.data(), current.size()) == current.size() &&
                   Vdp1MoveAxes(current) != 0;
    if (mSpriteMove.active)
    {
        // A source/frame swap, outside edit or changed command must never redirect
        // the in-flight edit to whatever happens to occupy the old row/address.
        eligible = eligible && mSpriteMoveSource == mMemBackend.SourceId() &&
            mSpriteMoveCommand == mSelectedCommand && mSpriteMoveTable == command.table_address &&
            current == mSpriteMoveLast && imagePos.x == mSpriteMoveImagePos.x &&
            imagePos.y == mSpriteMoveImagePos.y && imageSize.x == mSpriteMoveImageSize.x &&
            imageSize.y == mSpriteMoveImageSize.y;
    }
    if (mSpriteMove.Update(io.KeyShift, io.MouseDown[0], eligible, mouse.x, mouse.y))
    {
        mSpriteMoveSource = mMemBackend.SourceId();
        mSpriteMoveCommand = mSelectedCommand;
        mSpriteMoveTable = command.table_address;
        mSpriteMoveOriginal = mSpriteMoveLast = current;
        mSpriteMoveImagePos = imagePos;
        mSpriteMoveImageSize = imageSize;
        const ImVec2 space = Vdp1CoordinateSize();
        mSpriteMoveUnits = ImVec2(space.x / imageSize.x, space.y / imageSize.y);
    }
    if (!mSpriteMove.active) return;
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    const int dx = Vdp1MoveGesture::Delta(mouse.x, mSpriteMove.startX, mSpriteMoveUnits.x);
    const int dy = Vdp1MoveGesture::Delta(mouse.y, mSpriteMove.startY, mSpriteMoveUnits.y);
    const Vdp1CommandBytes moved = MoveVdp1Command(mSpriteMoveOriginal, dx, dy);
    if (moved == mSpriteMoveLast) return;
    // Submit the coordinate block together, preserving unused words and everything
    // outside the block. The backend re-derives the view and forwards live pokes.
    constexpr size_t offset = 0x0C, size = 0x10;
    const uint32_t address = kVdp1VramBase + mSpriteMoveTable + offset;
    if (mMemBackend.WriteMemory(address, moved.data() + offset, size) != size)
    {
        mSpriteMove.active = false;
        mLog.Warn("Sprite move was not fully written. " + mMemBackend.WriteRefusal(address));
        return;
    }
    mSpriteMoveLast = moved;
}

ImVec2 App::Vdp1CoordinateSize() const
{
    // Match the core's framebuffer-to-display conversion for movement and
    // selection overlays. Hi-res doubles columns at scan-out; exclusive modes
    // double 240 rows to 480. Normal interlace uses the displayed line count.
    int width = 320;
    for (size_t i = 0; i < se_command_count(mContext); ++i)
    {
        se_command clip {};
        if (se_get_command(mContext, i, &clip) != SE_OK ||
            clip.type != SE_CMD_SYSTEM_CLIP || clip.status != SE_CMDSTAT_NORMAL) continue;
        uint8_t edges[4] = {};
        if (se_read_vram(mContext, SE_VRAM_KIND_VDP1_VRAM, clip.table_address + 0x14,
                         edges, sizeof edges) != sizeof edges) continue;
        const int x = ((edges[0] << 8) | edges[1]) & 0x1FFF;
        const int y = ((edges[2] << 8) | edges[3]) & 0x1FFF;
        if (x > 0 && y > 0) width = x + 1;
    }
    const bool exclusive = (se_get_vdp2_register(mContext, 0) & 4) != 0;
    return ImVec2(static_cast<float>(width), static_cast<float>(exclusive ? 240 : mFrameHeight));
}

// The per-layer viewer tabs. App owns nothing of theirs beyond the visibility flags —
// LayerPanels holds the textures, the export folder and the tile-grid toggles.
// A saved imgui.ini only knows the windows that existed when it was written, and ImGui
// opens an unknown window floating. For the per-layer viewers that is not just cosmetic:
// a floating panel renders a full frame every frame, where a docked one is skipped
// entirely unless its tab is selected — so six of them adrift is six composites per frame
// on top of VDP Output's. Park anything the layout has never seen in the central node,
// where BuildDefaultLayout would have put it. Windows the user has since moved have their
// own settings and are left alone.
void App::AdoptNewPanels(ImGuiID dockId)
{
    const ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockId);
    if (central == nullptr) return;
    for (const LayerPanelDesc& layer : LayerPanelList())
        if (ImGui::FindWindowSettingsByID(ImHashStr(layer.title)) == nullptr)
            ImGui::DockBuilderDockWindow(layer.title, central->ID);
#if SE_ENABLE_DECOMPILER
    // SH-2 Pseudocode joins SH-2 Assembly's dock node, where the default layout puts it.
    if (ImGui::FindWindowSettingsByID(ImHashStr(DecompilerPanel::kTitle)) == nullptr)
    {
        const ImGuiWindowSettings* assembly = ImGui::FindWindowSettingsByID(ImHashStr("SH-2 Assembly"));
        ImGui::DockBuilderDockWindow(DecompilerPanel::kTitle,
                                     assembly && assembly->DockId ? assembly->DockId : central->ID);
    }
#endif
    // Memory Compare joins the Memory tab's dock node and Structs joins Watch's, where the default layout
    // puts them (LayoutAdoption.h).
    AdoptPanelsBeside(central->ID);
}

void App::DrawLayerPanels(IPlatform& platform)
{
    LayerPanelFrame frame;
    frame.context = mContext;
    frame.opts = &mRenderOpts;
    frame.frame = mbHasData ? se_frame_number(mContext) : 0;
    bool visible[kLayerCount] = {};
    visible[kLayerVdp1] = mPanels.layerVdp1;
    visible[kLayerNbg0] = mPanels.layerNbg0;
    visible[kLayerNbg1] = mPanels.layerNbg1;
    visible[kLayerNbg2] = mPanels.layerNbg2;
    visible[kLayerNbg3] = mPanels.layerNbg3;
    visible[kLayerRbg0] = mPanels.layerRbg0;
    mLayerPanels.Draw(frame, visible, platform);
    if (mLayerPanels.ConsumeSettingsDirty()) mSettingsDirty = true;
    // The menu's result needs its own window: the status bar shows frame data in live mode.
    std::vector<LayerPanels::ExportResult> exports;
    mLayerPanels.TakeExportResults(exports);
    if (exports.empty()) return;
    for (const LayerPanels::ExportResult& result : exports)
    {
        mOperationStatus = result.message;
        mOperationError = result.error;
        if (result.error) mLog.Error(result.message);
        else              mLog.Info(result.message);
    }
    mTextureExportResults = std::move(exports);
    mTextureExportRevealFailure.clear();
    mOpenTextureExportResults = true;
}

void App::DrawTextureExportResults(IPlatform& platform)
{
    if (mTextureExportResults.empty()) return;

    const size_t failures = static_cast<size_t>(std::count_if(mTextureExportResults.begin(), mTextureExportResults.end(),
        [](const LayerPanels::ExportResult& result) { return result.error; }));
    const char* title = failures == 0 ? "Texture Export Complete###TextureExportResult"
                      : failures == mTextureExportResults.size() ? "Texture Export Failed###TextureExportResult"
                      : "Texture Export Finished with Errors###TextureExportResult";
    if (mOpenTextureExportResults)
    {
        ImGui::OpenPopup(title);
        mOpenTextureExportResults = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float margin = ImGui::GetStyle().WindowPadding.x;
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const ImVec2 maxSize(vp->WorkSize.x - margin * 2.0f, vp->WorkSize.y - margin * 2.0f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), maxSize);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    const ImVec4 titleBg = failures == 0
        ? ui::Color(ImVec4(0.13f, 0.33f, 0.24f, 1.0f), ImVec4(0.76f, 0.89f, 0.81f, 1.0f))
        : ui::Color(ImVec4(0.36f, 0.19f, 0.20f, 1.0f), ImVec4(0.94f, 0.82f, 0.82f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_TitleBg, titleBg);
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, titleBg);
    bool open = true;
    const bool visible = ImGui::BeginPopupModal(title, &open, flags);
    if (visible)
    {
        const float wrapWidth = std::min(ImGui::GetFontSize() * 40.0f, maxSize.x - margin * 2.0f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrapWidth);
        for (size_t i = 0; i < mTextureExportResults.size(); ++i)
        {
            if (i > 0) ImGui::Separator();
            ImGui::PushID(static_cast<int>(i));
            const LayerPanels::ExportResult& result = mTextureExportResults[i];
            if (result.error)
                ImGui::TextWrapped("Export failed. %s", result.message.c_str());
            else
            {
                ImGui::TextUnformatted(result.message.c_str());
                if (ImGui::Button("Show Folder"))
                {
                    if (platform.RevealPath(result.folder.c_str()))
                        mTextureExportRevealFailure.clear();
                    else
                        mTextureExportRevealFailure = result.folder;
                }
                ImGui::SameLine();
                if (ImGui::Button("Copy Path")) ImGui::SetClipboardText(result.folder.c_str());
                if (mTextureExportRevealFailure == result.folder)
                    ImGui::TextWrapped("Could not show the folder in the file manager.");
            }
            ImGui::PopID();
        }
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (ImGui::Button("OK"))
        {
            ImGui::CloseCurrentPopup();
            open = false;
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    if (!open) mTextureExportResults.clear();
}

void App::DrawWorldView(IPlatform& platform)
{
    if (ImGui::Begin("3D View"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded. Drag to orbit, wheel to zoom.");
        }
        else
        {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const int vw = static_cast<int>(avail.x);
            const int vh = static_cast<int>(avail.y);
            if (vw > 16 && vh > 16)
            {
                m3dTexture = EnsureTexture(platform, m3dTexture, m3dWidth, m3dHeight, vw, vh);

                se_camera3d cam = {};
                cam.yaw = mYaw;
                cam.pitch = mPitch;
                cam.distance = mDistance;
                cam.fov = vh * 1.1f;
                cam.viewport_width = static_cast<uint32_t>(vw);
                cam.viewport_height = static_cast<uint32_t>(vh);

                se_image img = {};
                size_t needed = 0;
                se_render_3d(mContext, &cam, &mRenderOpts, &img, &needed);
                m3dBuffer.resize(needed);
                img.pixels = m3dBuffer.data();
                img.capacity = m3dBuffer.size();
                if (se_render_3d(mContext, &cam, &mRenderOpts, &img, &needed) == SE_OK &&
                    m3dTexture != 0 &&
                    m3dBuffer.size() >= static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4u)
                {
                    platform.UpdateTexture(m3dTexture, m3dBuffer.data(), vw, vh);
                }

                ImGui::Image(m3dTexture, ImVec2(static_cast<float>(vw), static_cast<float>(vh)));
                const ImVec2 imgMin = ImGui::GetItemRectMin();
                const bool hovered = ImGui::IsItemHovered();

                // Record where a left-press started, to tell a click from an orbit.
                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    m3dPressPos = ImGui::GetMousePos();
                }
                if (hovered)
                {
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                    {
                        const ImVec2 drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
                        mYaw += drag.x * 0.01f;
                        mPitch += drag.y * 0.01f;
                        if (mPitch > 1.5f) mPitch = 1.5f;
                        if (mPitch < -1.5f) mPitch = -1.5f;
                        ImGui::ResetMouseDragDelta(ImGuiMouseButton_Left);
                    }
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (wheel != 0.0f)
                    {
                        mDistance *= (1.0f - wheel * 0.1f);
                        if (mDistance < 50.0f) mDistance = 50.0f;
                    }
                }
                // A left-release that barely moved is a click: pick the sprite under
                // it (same camera the frame was rendered with).
                if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    const ImVec2 up = ImGui::GetMousePos();
                    const float dx = up.x - m3dPressPos.x;
                    const float dy = up.y - m3dPressPos.y;
                    if (dx * dx + dy * dy < 16.0f)
                    {
                        size_t hit = 0;
                        if (se_hit_test_3d(mContext, &cam,
                                           static_cast<int>(up.x - imgMin.x),
                                           static_cast<int>(up.y - imgMin.y), &hit) == SE_OK)
                        {
                            SelectCommand(static_cast<int>(hit), ImGui::GetIO().KeyShift);
                            RevealSelectionInTables();
                        }
                    }
                }
            }
        }
    }
    ImGui::End();
}

void App::DrawCommandList(IPlatform& platform)
{
    mSpritePreviews.BeginFrame(platform, static_cast<uint64_t>(ImGui::GetFrameCount()));
    if (ImGui::Begin("VDP1 Command List"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded. File > Open Memory Dump...");
        }
        else
        {
            const size_t count = se_command_count(mContext);
            ImGui::Text("%zu commands", count);

            const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
            if (ImGui::BeginTable("commands", 8, flags))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthFixed |
                    ImGuiTableColumnFlags_NoResize, 60.0f);
                ImGui::TableSetupColumn("#");
                ImGui::TableSetupColumn("Type");
                ImGui::TableSetupColumn("Size");
                ImGui::TableSetupColumn("Scale");
                ImGui::TableSetupColumn("Position");
                ImGui::TableSetupColumn("Color");
                ImGui::TableSetupColumn("Tex Addr");
                CenteredTableHeadersRow();

                // If the selection was changed by another panel, scroll its row into
                // view once. IncludeItemByIndex keeps that row laid out even when the
                // clipper would otherwise skip it, so SetScrollHereY can act on it.
                const bool doScroll = mScrollCommandListToSelection;
                mScrollCommandListToSelection = false;

                // Size/Position cells become editable when the source can take writes (a loaded
                // snapshot). An edit re-encodes CMDSIZE/CMDXA/CMDYA and pokes VDP1 VRAM.
                const bool editable = mMemBackend.CanWrite(kVdp1VramBase);

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(count));
                if (doScroll && mSelectedCommand >= 0 &&
                    mSelectedCommand < static_cast<int>(count))
                {
                    clipper.IncludeItemByIndex(mSelectedCommand);
                }
                while (clipper.Step())
                {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    {
                        se_command cmd;
                        if (se_get_command(mContext, static_cast<size_t>(row), &cmd) != SE_OK)
                        {
                            continue;
                        }

                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        char label[16];
                        std::snprintf(label, sizeof(label), "##preview%d", row);
                        const ImVec2 previewPos = ImGui::GetCursorScreenPos();
                        const float previewWidth = ImGui::GetContentRegionAvail().x;
                        const float previewHeight = editable ? ImGui::GetFrameHeight() : ImGui::GetTextLineHeight();
                        // 'editable' here means framed: the size/position cells hold edit
                        // boxes. RowSelectable handles what that implies for the row --
                        // AllowOverlap so those boxes are reachable, the frame height, and
                        // the label's vertical centring. See PanelWidgets.h.
                        if (RowSelectable(label, IsSelected(row), editable,
                                          ImGuiSelectableFlags_SelectOnNav))
                        {
                            SelectCommand(row, ImGui::GetIO().KeyShift);
                            mScrollVdp1TableToSelection = true;   // reveal in the VDP1 Table
                        }
                        // Double-click: jump the Hex Editor to this command's table in
                        // VDP1 VRAM and surface the same row in the VDP1 Table.
                        if (ImGui::IsItemHovered() &&
                            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        {
                            SelectCommand(row, false);
                            mHexEditor.GoTo(kVdp1VramBase + cmd.table_address);
                            mScrollVdp1TableToSelection = true;
                        }
                        if (doScroll && row == mSelectedCommand)
                        {
                            ImGui::SetScrollHereY(0.5f);
                        }
                        // Draw directly into the selectable's existing row: even a
                        // huge sprite cannot change its height or clipper spacing.
                        if (const auto* preview = mSpritePreviews.Get(mContext, static_cast<size_t>(row), platform))
                            RowSpritePreview(preview->texture, preview->width, preview->height,
                                             previewPos, previewWidth, previewHeight);
                        ImGui::TableNextColumn();
                        if (editable) ImGui::AlignTextToFramePadding();
                        ImGui::Text("%d", row);
                        ImGui::TableNextColumn();
                        if (editable) ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(CommandTypeName(cmd.type));
                        ImGui::TableNextColumn();
                        if (editable)
                        {
                            EditCommandSize(cmd);
                        }
                        else
                        {
                            const uint32_t texBytes = TextureVramBytes(cmd);
                            if (texBytes > 0)
                                TextCenteredInCell("%ux%u (%u B)", cmd.width, cmd.height,
                                                   texBytes);
                            else
                                TextCenteredInCell("%ux%u", cmd.width, cmd.height);
                        }
                        ImGui::TableNextColumn();
                        if (editable) ImGui::AlignTextToFramePadding();
                        DrawCommandScaleCell(cmd);
                        ImGui::TableNextColumn();
                        if (editable)
                        {
                            EditCommandPosition(cmd);
                        }
                        else
                        {
                            TextCenteredInCell("(%d, %d)", cmd.x, cmd.y);
                        }
                        ImGui::TableNextColumn();
                        if (editable) ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(ColorModeName(cmd.color_mode));
                        ImGui::TableNextColumn();
                        if (editable) ImGui::AlignTextToFramePadding();
                        ImGui::Text("%06X", cmd.texture_address);
                    }
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}

// The Command List's Scale cell. Blank for an unscaled command, so the scaled ones stand out;
// a distorted sprite has no single factor per axis, so it says so instead of showing one.
void App::DrawCommandScaleCell(const se_command& cmd)
{
    if (cmd.type == SE_CMD_DISTORTED_SPRITE)
    {
        ImGui::TextDisabled("distorted");
        return;
    }
    if (cmd.type != SE_CMD_SCALED_SPRITE) return;
    // Magnitudes only: the scale's sign is corner order, which the flip bits can cancel, so
    // mirroring is reported from the two combined.
    const float sx = std::fabs(cmd.scale_x), sy = std::fabs(cmd.scale_y);
    const int shownW = int(std::lround(sx * cmd.width));
    const int shownH = int(std::lround(sy * cmd.height));
    const bool mirX = se_command_mirrored_x(&cmd) != 0, mirY = se_command_mirrored_y(&cmd) != 0;
    const char* mirror = mirX && mirY ? ", mirrored X+Y" : mirX ? ", mirrored X" : mirY ? ", mirrored Y" : "";
    if (sx == 1.0f && sy == 1.0f)
        TextCenteredInCell("1:1%s", mirror);
    else
        TextCenteredInCell("\xc3\x97%.2f \xc3\x97%.2f (%dx%d)%s", sx, sy, shownW, shownH, mirror);
    if (ImGui::IsItemHovered())
    {
        static const char* kZoom[4] = { "two-point (vertex C)", "near edge", "centre", "far edge" };
        const unsigned zp = (cmd.raw_cmdctrl >> 8) & 0xF;
        ImGui::BeginTooltip();
        ImGui::Text("Texture %ux%u drawn at %dx%d", cmd.width, cmd.height, shownW, shownH);
        ImGui::Text("Zoom point: horizontal %s, vertical %s", kZoom[zp & 3], kZoom[zp >> 2]);
        if (cmd.scale_x < 0 || cmd.scale_y < 0 || cmd.flip_x || cmd.flip_y)
            ImGui::Text("Corners reversed: %s%s; flip bits: %s%s", cmd.scale_x < 0 ? "X" : "",
                        cmd.scale_y < 0 ? "Y" : (cmd.scale_x < 0 ? "" : "none"),
                        cmd.flip_x ? "X" : "", cmd.flip_y ? "Y" : (cmd.flip_x ? "" : "none"));
        ImGui::EndTooltip();
    }
}

// VDP1 command-table field offsets (bytes from the table base). See Vdp1Parser::DecodeCommand.
namespace
{
constexpr uint32_t kCmdSizeOffset = 0x0Au;   // CMDSIZE: (charW<<8)|lines
constexpr uint32_t kCmdXaOffset   = 0x0Cu;   // CMDXA: signed x
constexpr uint32_t kCmdYaOffset   = 0x0Eu;   // CMDYA: signed y

int Clampi(int v, int lo, int hi) { return std::max(lo, std::min(v, hi)); }   // no std::clamp (C++14)

// One small editable integer cell that commits on Enter or focus-loss. Runs `commit(value)`
// once on commit and returns true then; otherwise false. Shared by the size/position cells.
template <typename Commit>
bool EditCell(const char* id, float width, int initial, Commit&& commit)
{
    int v = initial;
    ImGui::SetNextItemWidth(width);
    if (ImGui::InputInt(id, &v, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue) ||
        ImGui::IsItemDeactivatedAfterEdit())
    {
        commit(v);
        return true;
    }
    return false;
}
}  // namespace

// Re-encode one 16-bit command word and write it back to VDP1 VRAM. It goes through the Memory
// backend like any other edit, so the read-only policy and the accepted-byte count apply here
// too: the snapshot, the reconstructed image and a live emulator are updated only for what the
// source took, and a refusal is said so instead of leaving the cell showing a value that never
// landed.
void App::WriteCommandWord(const se_command& cmd, uint32_t fieldOffset, uint16_t value)
{
    const uint8_t be[2] = { static_cast<uint8_t>(value >> 8),
                            static_cast<uint8_t>(value & 0xFF) };
    const uint32_t address = kVdp1VramBase + cmd.table_address + fieldOffset;
    if (mMemBackend.WriteMemory(address, be, sizeof be) != sizeof be)
    {
        char msg[96];
        std::snprintf(msg, sizeof msg, "Edit of VDP1 command at %06X was not written.",
                      cmd.table_address);
        mLog.Warn(std::string(msg) + " " + mMemBackend.WriteRefusal(address));
    }
}

// An edit box is identified by the command it edits and the source that command came from, not
// by the row it happens to be drawn in. ImGui keeps an edit going across frames by ID, and the
// commit writes to whichever command the box is drawn for *now*: with the row as the ID, a live
// list that shifted under a half-typed value would commit it to a different command.
void App::PushCommandEditId(const se_command& cmd)
{
    const uint64_t source = mMemBackend.SourceId();
    ImGui::PushID(static_cast<int>(cmd.table_address));
    ImGui::PushID(static_cast<int>(source ^ (source >> 32)));
}

// Editable "W x H" cell. Width is stored in units of 8 dots (CMDSIZE bits 13:8), height in
// lines (bits 7:0); both edits preserve the other half of the word.
bool App::EditCommandSize(const se_command& cmd)
{
    PushCommandEditId(cmd);
    bool changed = false;
    const float cell = 40.0f;
    const float sep = 4.0f;
    CenterInCell(cell + sep + ImGui::CalcTextSize("x").x + sep + cell);

    changed |= EditCell("##w", cell, cmd.width, [&](int width) {
        const uint16_t charW = static_cast<uint16_t>(Clampi(width / 8, 0, 0x3F));
        WriteCommandWord(cmd, kCmdSizeOffset,
                         static_cast<uint16_t>((charW << 8) | (cmd.height & 0xFF)));
    });
    ImGui::SameLine(0.0f, sep);
    ImGui::AlignTextToFramePadding();   // sit the separator on the boxes' baseline
    ImGui::TextUnformatted("x");
    ImGui::SameLine(0.0f, sep);
    changed |= EditCell("##h", cell, cmd.height, [&](int height) {
        const uint16_t charW = static_cast<uint16_t>((cmd.width / 8) & 0x3F);
        WriteCommandWord(cmd, kCmdSizeOffset,
                         static_cast<uint16_t>((charW << 8) | (Clampi(height, 0, 0xFF) & 0xFF)));
    });
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

// Editable "(x, y)" cell. Writes CMDXA/CMDYA literally -- vertex A. For a normal or scaled
// sprite that is the sprite's draw position, so editing it moves the sprite. For a distorted
// sprite / polygon / polyline / line it is corner A of the shape: the VDP1 has no single
// "position" for those (each of the four vertices is independent), so editing it moves only
// that one corner -- exactly what poking CMDXA/YA does on the hardware.
bool App::EditCommandPosition(const se_command& cmd)
{
    PushCommandEditId(cmd);
    bool changed = false;
    const float cell = 46.0f;
    const float sep = 4.0f;
    CenterInCell(cell + sep + cell);

    changed |= EditCell("##x", cell, cmd.x, [&](int x) {
        WriteCommandWord(cmd, kCmdXaOffset,
                         static_cast<uint16_t>(static_cast<int16_t>(Clampi(x, -32768, 32767))));
    });
    ImGui::SameLine(0.0f, sep);
    changed |= EditCell("##y", cell, cmd.y, [&](int y) {
        WriteCommandWord(cmd, kCmdYaOffset,
                         static_cast<uint16_t>(static_cast<int16_t>(Clampi(y, -32768, 32767))));
    });
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

void App::DrawSelectedObject()
{
    if (ImGui::Begin("Selected Object"))
    {
        se_command cmd;
        if (!mbHasData || mSelectedCommand < 0 ||
            se_get_command(mContext, static_cast<size_t>(mSelectedCommand), &cmd) != SE_OK)
        {
            ImGui::TextDisabled("Select a command to inspect it.");
        }
        else
        {
            ImGui::Text("Command #%u  (%s)", cmd.index, CommandTypeName(cmd.type));
            ImGui::Separator();
            InspectorRow("Table Address",
                         "Where this command's 15-word table sits in VDP1 VRAM.",
                         "0x%06X", cmd.table_address);
            InspectorRow("Link Address",
                         "VRAM address of the next command the VDP1 processes.",
                         "0x%06X", cmd.link_address);
            InspectorRow("Texture Address",
                         "Where this sprite's texture pixels live in VDP1 VRAM.",
                         "0x%06X", cmd.texture_address);
            if (cmd.color_mode == SE_COLOR_LUT_16)
            {
                InspectorRow("CLUT Address",
                             "Address of this sprite's 16-color lookup table in VRAM.",
                             "0x%06X", cmd.clut_address);
            }
            else
            {
                InspectorRow("Palette Bank",
                             "Which Color RAM sub-palette (bank) the sprite's pixels index.",
                             "%u", cmd.palette_bank);
            }
            InspectorRow("Size", "Sprite width x height in pixels (from CMDSIZE).",
                         "%u x %u", cmd.width, cmd.height);
            InspectorRow("Position",
                         "Screen coordinate of vertex A (CMDXA, CMDYA) — the draw anchor.",
                         "(%d, %d)", cmd.x, cmd.y);
            InspectorRow("Color Mode",
                         "How texture pixels get their color: a CRAM bank, a 16-color LUT, or direct RGB555.",
                         "%s", ColorModeName(cmd.color_mode));
            InspectorRow("Draw Mode",
                         "Blend/shading applied while drawing: normal, shadow, half-luminance, half-transparent, or mesh.",
                         "%s", DrawModeName(cmd.draw_mode));
            InspectorRow("Transparency",
                         "Whether color-code 0 texels are drawn or left transparent.",
                         "%s", cmd.transparency == SE_TRANSP_PER_PIXEL ? "Per Pixel" : "None");
            InspectorRow("Gouraud",
                         "Per-corner color shading blended across the sprite (CMDGRDA).",
                         "%s", cmd.gouraud ? "On" : "Off");
            InspectorRow("Color Calc",
                         "Half-transparency color calculation with the pixel underneath.",
                         "%s", cmd.color_calc ? "On" : "Off");
            InspectorRow("Flip", "Horizontal / vertical mirroring of the texture.",
                         "%s%s%s", cmd.flip_x ? "H " : "", cmd.flip_y ? "V" : "",
                         (!cmd.flip_x && !cmd.flip_y) ? "None" : "");
            InspectorRow("CMDCTRL", "Raw control word: command type, jump mode, end bit.",
                         "0x%04X", cmd.raw_cmdctrl);
            InspectorRow("CMDPMOD", "Raw draw-mode word: color mode, transparency, blend flags.",
                         "0x%04X", cmd.raw_cmdpmod);
        }
    }
    ImGui::End();
}

// Build a texture reference straight from a parsed command's texture fields.
static se_texture_ref TextureRefOf(const se_command& cmd)
{
    se_texture_ref ref = {};
    ref.vram_address = cmd.texture_address;
    ref.width = cmd.width;
    ref.height = cmd.height;
    ref.color_mode = cmd.color_mode;
    ref.clut_address = cmd.clut_address;
    ref.palette_bank = cmd.palette_bank;
    return ref;
}

bool App::BreakOnTextureWrite(const se_command& cmd)
{
    const uint32_t bytes = TextureVramBytes(cmd);
    if (bytes == 0) return false;
    const uint32_t addr = kVdp1VramBase + cmd.texture_address;
    mBreakpoints.AddMemory(addr, bytes, BpKind::MemWrite);
    mPanels.breakpoints = true;   // surface the new breakpoint
    char msg[96];
    std::snprintf(msg, sizeof(msg),
                  "Break on write to VDP1 RAM texture @ %08X (%u bytes)", addr, bytes);
    mLog.Info(msg);
    return true;
}

void App::DrawTextureViewer(IPlatform& platform)
{
    if (ImGui::Begin("Texture Viewer"))
    {
        se_command cmd;
        const bool haveCmd = mbHasData && mSelectedCommand >= 0 &&
            se_get_command(mContext, static_cast<size_t>(mSelectedCommand), &cmd) == SE_OK;
        const bool textured = haveCmd &&
            (cmd.type == SE_CMD_NORMAL_SPRITE || cmd.type == SE_CMD_SCALED_SPRITE ||
             cmd.type == SE_CMD_DISTORTED_SPRITE) && cmd.width > 0 && cmd.height > 0;

        if (!haveCmd)
        {
            ImGui::TextDisabled("Select a sprite (Command List) to view its texture.");
        }
        else if (!textured)
        {
            ImGui::TextDisabled("Command #%u has no texture.", cmd.index);
        }
        else
        {
            const se_texture_ref ref = TextureRefOf(cmd);
            se_image img = {};
            size_t needed = 0;
            se_result r = se_decode_texture(mContext, &ref, &img, &needed);
            if (r == SE_OK)
            {
                const int w = static_cast<int>(img.width);
                const int h = static_cast<int>(img.height);
                mTexTexture = EnsureTexture(platform, mTexTexture, mTexWidth, mTexHeight, w, h);
                mTexBuffer.resize(needed);
                img.pixels = mTexBuffer.data();
                img.capacity = mTexBuffer.size();
                if (se_decode_texture(mContext, &ref, &img, &needed) == SE_OK && mTexTexture != 0)
                {
                    platform.UpdateTexture(mTexTexture, mTexBuffer.data(), w, h);
                }

                ImGui::Text("%d x %d   %s   @0x%06X", w, h,
                            ColorModeName(cmd.color_mode), cmd.texture_address);
                ImGui::SameLine();
                if (ImGui::Button("Export..."))
                {
                    ExportTexture(platform, cmd, w, h);
                }

                // Aspect-fit the texture into the remaining region, centered over a
                // checkerboard — same letterbox behavior as the VDP Output panel.
                const ImVec2 avail = ImGui::GetContentRegionAvail();
                float scale = 1.0f;
                const ImVec2 pos = AspectFit(avail, w, h, scale);
                const ImVec2 dispSize(w * scale, h * scale);
                ImGui::SetCursorScreenPos(pos);
                Checkerboard(pos, dispSize, 8.0f);
                ImGui::Image(mTexTexture, dispSize);

                // Match the VDP1 Command List navigation: the texture itself is the
                // natural target. Parsed command addresses are VRAM-relative, so
                // convert the texture offset to the Saturn's absolute VDP1 region.
                if (ImGui::IsItemHovered() &&
                    ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    mHexEditor.GoTo(kVdp1VramBase + cmd.texture_address);
                    mPanels.hexEditor = true;
                }
                ImGui::SetItemTooltip("Double-click to view texture data at 0x%08X in the Memory panel.",
                                      kVdp1VramBase + cmd.texture_address);

                // Right-click the texture -> search the game data directory for its
                // raw VRAM bytes. (Explicit id: Image() is not an interactive item.)
                if (ImGui::BeginPopupContextItem("##texture_ctx"))
                {
                    const uint32_t texBytes = TextureVramBytes(cmd);
                    if (ImGui::MenuItem("Break when written to VDP1 RAM", nullptr, false,
                                        texBytes > 0))
                    {
                        BreakOnTextureWrite(cmd);
                    }
                    ImGui::SetItemTooltip(
                        "Add a write watchpoint over this texture's %u bytes at 0x%08X.\n"
                        "Halts on a CPU write; VDP/SCU DMA uploads are not caught.",
                        texBytes, kVdp1VramBase + cmd.texture_address);
                    ImGui::Separator();
                    if (ImGui::MenuItem("Find in game data directory"))
                    {
                        BeginTextureSearch(platform, cmd);
                    }
                    if (ImGui::MenuItem("Search Options..."))
                    {
                        BeginTextureSearchOptions(cmd);
                    }
                    ImGui::SetItemTooltip(
                        "Choose where to search and whether the texture is stored raw or "
                        "PRS-compressed.");
                    ImGui::EndPopup();
                }
            }
            else
            {
                ImGui::TextDisabled("Texture decode failed (%d).", r);
            }
        }
    }
    ImGui::End();
}

void App::ExportTexture(IPlatform& platform, const se_command& cmd, int w, int h)
{
    if (w <= 0 || h <= 0 || mTexBuffer.size() < static_cast<size_t>(w) * h * 4)
    {
        return;   // nothing decoded to export
    }

    char name[80];
    std::vector<uint8_t> bmp;

    se_palette pal = {};
    if (PaletteOf(cmd, &pal) == SE_OK && pal.count > 0)
    {
        // Keep the game's own palette so the export can be re-palettised.
        std::snprintf(name, sizeof(name), "texture_%06X_%dx%d_pal%u.bmp",
                      cmd.texture_address, w, h, pal.count);
        bmp = BuildIndexedBmp(w, h, mTexBuffer, pal);
    }
    else
    {
        std::snprintf(name, sizeof(name), "texture_%06X_%dx%d.bmp",
                      cmd.texture_address, w, h);
        bmp = BuildBmp(w, h, mTexBuffer, 0, nullptr);
    }

    ReportSave(platform.SaveFile(name, bmp.data(), bmp.size()), name, &platform);
}

// Kick a "find this texture in the game data" search. The needle is the texture's
// raw packed VRAM bytes (Saturn big-endian — the same form they'd take in the game's
// files). If no data directory is set yet, stash the needle and pop the set-dir modal,
// which runs the pending search once a directory is chosen.
// Build a texture's raw packed VRAM bytes (Saturn big-endian — the same form they'd take
// in the game's files) as the search needle, plus a human label. Shared by the quick "Find
// in game data directory" and the richer "Search Options..." entry points.
bool App::BuildTextureNeedle(const se_command& cmd, std::vector<uint8_t>& needle,
                             std::string& label)
{
    const uint32_t n = TextureVramBytes(cmd);
    if (!mbHasData || n == 0)
    {
        return false;
    }
    needle.assign(n, 0);
    const size_t got = se_read_vram(mContext, SE_VRAM_KIND_VDP1_VRAM,
                                    cmd.texture_address, needle.data(), n);
    needle.resize(got);
    if (needle.empty())
    {
        return false;
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Texture @0x%06X (%ux%u, %u bytes)",
                  cmd.texture_address, cmd.width, cmd.height, static_cast<unsigned>(got));
    label = buf;
    return true;
}

void App::BeginTextureSearch(IPlatform& platform, const se_command& cmd)
{
    (void)platform;
    std::vector<uint8_t> needle;
    std::string label;
    if (BuildTextureNeedle(cmd, needle, label))
    {
        BeginByteSearch(std::move(needle), label);
    }
}

// Open the "Search Options..." dialog for this texture: stash its bytes as the needle, then
// let the modal choose the scope + compression and run the search on Save & Search.
void App::BeginTextureSearchOptions(const se_command& cmd)
{
    std::vector<uint8_t> needle;
    std::string label;
    if (!BuildTextureNeedle(cmd, needle, label))
    {
        return;
    }
    mPendingNeedle = std::move(needle);
    mPendingSearchLabel = label;
    mOpenSearchOptions = true;
}

// Shared entry point for "find these exact bytes in the game data directory", used by
// the texture search, the Hex Editor selection, and the SH-2 Assembly instruction
// selection. Opens the set-data-directory modal first if none is set yet.
void App::BeginByteSearch(std::vector<uint8_t> needle, const std::string& label)
{
    if (needle.empty())
    {
        return;
    }
    mPendingNeedle = std::move(needle);
    mPendingSearchLabel = label;
    mPendingDestination = kSearchToTextureResults;
    if (mDataDir.empty())
    {
        mSearchAfterSetDir = true;     // run once the user picks a directory
        mOpenDataDirModal = true;
    }
    else
    {
        RunPendingSearch();
    }
}

// The quick "Find in game data directory" path (also used by the Hex/Assembly byte
// searches): search the whole data directory for the raw bytes. mPendingDestination carries the
// result destination through the deferred (no-data-dir-yet) case, where there is no request yet
// to carry it.
void App::RunPendingSearch()
{
    LaunchSearch({mDataDir}, SearchCompression::None, "the game data directory",
                 mPendingDestination);
}

// Spawn the search on a worker thread and show the results window (which displays live
// progress while it runs). Roots are files and/or directories; empty entries are dropped.
void App::LaunchSearch(std::vector<std::string> roots, SearchCompression comp,
                       const std::string& scopeText, int destination)
{
    roots.erase(std::remove_if(roots.begin(), roots.end(),
                               [](const std::string& s) { return s.empty(); }),
                roots.end());

    // Nothing to search for, or nowhere to search: that is a message, not a worker. The runner
    // would happily start it and report zero hits, which reads as "not found" rather than
    // "you have not told me where to look". The message goes to the window that asked.
    if (mPendingNeedle.empty() || roots.empty())
    {
        const char* why = mPendingNeedle.empty() ? "Nothing to search for."
                                                : "No search location set.";
#ifdef SE_ENABLE_LIVE
        if (destination == kSearchToLocateResults)
        {
            mLocateResults.clear();
            mLocateRel.clear();
            mLocateRowAdded.clear();
            mLocateSummary = why;
            mShowLocateResults = true;
            return;
        }
#endif
        mSearchResults.clear();
        mSearchSummary = why;
        mShowSearchResults = true;
        return;
    }

    DataSearchRequest request;
    request.roots = std::move(roots);
    request.needle = mPendingNeedle;
    request.compression = comp;
    request.label = mPendingSearchLabel;
    request.scopeText = scopeText;
    request.destination = destination;

    // Raise the destination's window now, so a search started while another runs shows its
    // progress rather than appearing to do nothing.
#ifdef SE_ENABLE_LIVE
    if (destination == kSearchToLocateResults)
    {
        mShowLocateResults = true;
    }
    else
#endif
    {
        mShowSearchResults = true;
    }
    mSearchRunner.Start(std::move(request));
}

// Take a finished search's results from the runner and route them to the window that asked.
// Called once per frame before anything draws them.
void App::PollSearchWorker()
{
    DataSearchOutcome outcome;
    if (!mSearchRunner.Poll(outcome))
    {
        return;
    }

#ifdef SE_ENABLE_LIVE
    // A patch-locate search: its hits go to the locate-results window (accept/reject) rather
    // than the texture-results window. Precompute the relative path per result file and the
    // accepted-row flags once, so the per-frame draw doesn't recompute them.
    if (outcome.destination == kSearchToLocateResults)
    {
        // The hits are paths under the directory the search was given. If the Data Directory
        // has moved since, a path made relative to the NEW one falls back to something that
        // names a different file, and an accepted match would patch that file instead.
        const std::string root = outcome.roots.size() == 1 ? outcome.roots[0] : std::string();
        if (root.empty() || root != mDataDir)
        {
            ClearLocateResults("The Data Directory changed while this search ran, so its matches "
                               "are not offered. Search again.");
            mShowLocateResults = true;
            mShowSearchResults = false;
            return;
        }
        mLocateRoot = root;
        mLocateResults = std::move(outcome.hits);
        mLocateSummary = std::move(outcome.summary);
        mLocateRel.clear();
        size_t rows = 0;
        for (const DataSearchHit& h : mLocateResults)
        {
            std::string rel;
            mLocateRel.push_back(RelativePathUnder(root, h.path, rel) ? rel : std::string());
            rows += h.offsets.size();
        }
        mLocateRowAdded.assign(rows, 0);
        mShowLocateResults = true;
        mShowSearchResults = false;
        return;
    }
#endif
    mSearchResults = std::move(outcome.hits);
    mSearchSummary = std::move(outcome.summary);
}

#ifdef SE_ENABLE_LIVE
// ===========================================================================================
// Patch feature — locate memory edits in the game files (content search), curate a library of
// known memory->file locations, and emit + run a Python script that writes current memory into
// those files. Desktop only (needs a real filesystem + a Python interpreter on PATH).
// ===========================================================================================

void App::ClearLocateResults(const std::string& summary)
{
    mLocateResults.clear();
    mLocateRel.clear();
    mLocateRowAdded.clear();
    mLocateRoot.clear();
    mLocateSummary = summary;
}

// The context-bytes chooser opened from the Hex editor's "Find in game files". The user picks
// how many bytes before/after the selection to include (to disambiguate a common value), then
// the search runs over the Data Directory.
void App::DrawLocatePopup()
{
    if (mOpenLocatePopup) { ImGui::OpenPopup("Find in Game Files"); mOpenLocatePopup = false; }
    if (!ImGui::BeginPopupModal("Find in Game Files", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::Text("Selection: 0x%08X  (%u byte%s)", mLocatePending.address, mLocatePending.length,
                mLocatePending.length == 1 ? "" : "s");
    ImGui::TextWrapped("Include surrounding bytes to make the match unique. The search looks for "
                       "the selection plus this much context in the game data files.");
    ImGui::Separator();
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Bytes before", &mLocateBefore);
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Bytes after", &mLocateAfter);
    if (mLocateBefore < 0) mLocateBefore = 0;
    if (mLocateAfter < 0) mLocateAfter = 0;
    ImGui::TextDisabled("Search pattern: %u bytes",
                        mLocateBefore + mLocatePending.length + mLocateAfter);
    if (mDataDir.empty())
        ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.6f, 0.3f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1)),
                           "No Data Directory set - you'll be asked to pick one.");
    ImGui::Separator();
    if (ImGui::Button("Search"))
    {
        BeginLocateSearch(mLocatePending.address, mLocatePending.length,
                          (uint32_t)mLocateBefore, (uint32_t)mLocateAfter);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::BeginLocateSearch(uint32_t addr, uint32_t len, uint32_t before, uint32_t after)
{
    // Read the selection (the baseline "expected" bytes) and the wider needle (with context).
    const uint32_t start = (before <= addr) ? addr - before : 0;
    const uint32_t ctxBefore = addr - start;
    const uint32_t total = ctxBefore + len + after;

    MemoryReadResult needleRes = mMemBackend.ReadOne(start, total);
    MemoryReadResult selRes = mMemBackend.ReadOne(addr, len);
    if (!needleRes.success || !selRes.success)
    {
        mLocateResults.clear();
        mLocateRowAdded.clear();
        mLocateSummary = "Couldn't read that much memory (the selection + context may cross an "
                         "unmapped region). Try smaller before/after values.";
        mShowLocateResults = true;
        return;
    }

    mLocateAddr = addr;
    mLocateLen = len;
    mLocateCtxBefore = ctxBefore;
    mLocateExpected = selRes.bytes;
    char lbl[96];
    std::snprintf(lbl, sizeof(lbl), "0x%08X (%u byte%s)", addr, len, len == 1 ? "" : "s");
    mLocateLabel = lbl;

    mPendingNeedle = std::move(needleRes.bytes);
    mPendingSearchLabel = mLocateLabel;
    mPendingDestination = kSearchToLocateResults;   // survives a deferred data-directory prompt
    mShowLocateResults = true;
    mLocateResults.clear();
    mLocateRel.clear();
    mLocateRowAdded.clear();
    mLocateSummary.clear();

    if (mDataDir.empty())
    {
        mSearchAfterSetDir = true;   // RunPendingSearch fires once the dir is chosen (still a locate)
        mOpenDataDirModal = true;
    }
    else
    {
        LaunchSearch({mDataDir}, SearchCompression::None, "the game data files", /*locate=*/true);
    }
}

void App::DrawLocateResults()
{
    if (!mShowLocateResults) return;
    ImGui::SetNextWindowSize(ImVec2(640, 380), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Find in Game Files - Results", &mShowLocateResults))
    {
        if (mSearchRunner.Running())
        {
            const size_t done = mSearchRunner.Progress().filesScanned.load();
            const size_t total = mSearchRunner.Progress().filesTotal.load();
            ImGui::Text("Searching the game data files... (%zu / %zu files)", done, total);
            if (ImGui::Button("Cancel")) mSearchRunner.Cancel();
            ImGui::End();
            return;
        }

        ImGui::TextWrapped("Accept the match that is the real home of these bytes. Accepted "
                           "locations are added to the patch library and used by "
                           "Patch > Apply changes to disc.");
        ImGui::Separator();
        if (!mLocateSummary.empty()) ImGui::TextDisabled("%s", mLocateSummary.c_str());

        if (mLocateRowAdded.empty())   // == total (hit, offset) rows; built in PollSearchWorker
        {
            ImGui::TextDisabled("No matches. Try more/less context, or a different selection.");
        }
        size_t row = 0;
        for (size_t f = 0; f < mLocateResults.size(); ++f)
        {
            const std::string& rel = mLocateRel[f];   // precomputed when results arrived
            for (uint64_t off : mLocateResults[f].offsets)
            {
                const uint64_t selOffset = off + mLocateCtxBefore;   // where the SELECTION lands
                ImGui::PushID((int)row);
                if (row < mLocateRowAdded.size() && mLocateRowAdded[row])
                {
                    ImGui::TextDisabled("Added");
                }
                else if (rel.empty())
                {
                    ImGui::TextDisabled("Outside the Data Directory");
                }
                else if (ImGui::SmallButton("Accept"))
                {
                    AcceptLocateMatch(rel, selOffset);
                    if (row < mLocateRowAdded.size()) mLocateRowAdded[row] = 1;
                }
                ImGui::SameLine();
                ImGui::Text("%s  @ %llu (0x%llX)", rel.c_str(),
                            (unsigned long long)selOffset, (unsigned long long)selOffset);
                ImGui::PopID();
                ++row;
            }
        }
    }
    ImGui::End();
}

// Turn an accepted (file, offset) match into a PatchLocation and record it in the library.
// The label/offset arithmetic is model work kept out of the draw loop.
void App::AcceptLocateMatch(const std::string& rel, uint64_t selOffset)
{
    // 'rel' only means something against the directory it was found in.
    if (rel.empty() || mLocateRoot.empty() || mLocateRoot != mDataDir)
    {
        mPatchResultText = "Couldn't record that location: the Data Directory changed since the "
                           "search ran. Search again.";
        mShowPatchResults = true;
        return;
    }
    PatchLocation loc;
    char l[192];
    std::snprintf(l, sizeof(l), "%s -> %s @ %llu", mLocateLabel.c_str(), rel.c_str(),
                  (unsigned long long)selOffset);
    loc.label = l;
    loc.cpuAddr = mLocateAddr;
    loc.length = mLocateLen;
    loc.file = rel;
    loc.fileOffset = selOffset;
    loc.expected = mLocateExpected;
    // Refused only for a location that could not be patched or saved anyway -- a path holding a
    // field separator, or a baseline that is not the mapped length. Silently dropping it would
    // leave the user believing the match was accepted.
    std::string why;
    if (!mPatchLib.AddOrUpdate(loc, &why))
    {
        mPatchResultText = "Couldn't record that location: " + why;
        mShowPatchResults = true;
    }
}

void App::DrawPatchMenu(std::vector<TopBarCommand>& commands)
{
    if (ImGui::Button("Patch")) ImGui::OpenPopup("##patch_menu");
    ImGui::SetItemTooltip("Record where memory edits live in the game files, then patch them");
    if (ImGui::BeginPopup("##patch_menu"))
    {
        // Item enablement comes from the shared TopBarCommandEnabled policy (same one the native
        // menu bar reads), not from local patchCount/dataDir checks — one source of truth, no drift.
        const TopBarViewModel state = BuildTopBarViewModel();
        const size_t n = mPatchLib.Count();
        ImGui::TextDisabled("%zu known location%s%s", n, n == 1 ? "" : "s",
                            mPatchLib.Dirty() ? "  (unsaved *)" : "");
        ImGui::Separator();
        if (ImGui::MenuItem("Apply changes to disc", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::ApplyChangesToDisc, state)))
            commands.emplace_back(TopBarCommandType::ApplyChangesToDisc);
        if (ImGui::MenuItem("Manage locations...", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::ManageLocations, state)))
            commands.emplace_back(TopBarCommandType::ManageLocations);
        ImGui::Separator();
        if (ImGui::MenuItem("Save project...", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::SaveProject, state)))
            commands.emplace_back(TopBarCommandType::SaveProject);
        if (ImGui::MenuItem("Open project..."))
            commands.emplace_back(TopBarCommandType::OpenProject);
        ImGui::Separator();
        const bool haveDir = TopBarCommandEnabled(TopBarCommandType::OpenBuildDiscImage, state);
        if (ImGui::MenuItem("Build Disc Image...", nullptr, false, haveDir))
            commands.emplace_back(TopBarCommandType::OpenBuildDiscImage);
        ImGui::SetItemTooltip("Rebuild the data track from the Data Directory; copy the original "
                              "audio tracks and boot info. Outputs BIN/CUE (or a data-only ISO).");
        if (!haveDir) ImGui::TextDisabled("   (set a Data Directory first)");
        ImGui::EndPopup();
    }
}

void App::DrawManageLocationsModal()
{
    if (mOpenManageLocations) { ImGui::OpenPopup("Known Locations"); mOpenManageLocations = false; }
    ImGui::SetNextWindowSize(ImVec2(680, 400), ImGuiCond_FirstUseEver);
    if (!ImGui::BeginPopupModal("Known Locations", nullptr)) return;
    const auto& entries = mPatchLib.Entries();
    ImGui::Text("%zu location%s in the patch library.", entries.size(), entries.size() == 1 ? "" : "s");
    ImGui::Separator();
    int removeAt = -1;
    if (ImGui::BeginChild("loclist", ImVec2(0, 300)))
    {
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const PatchLocation& e = entries[i];
            ImGui::PushID((int)i);
            if (ImGui::SmallButton("Remove")) removeAt = (int)i;
            ImGui::SameLine();
            ImGui::Text("0x%08X (%u b) -> %s @ %llu", e.cpuAddr, e.length, e.file.c_str(),
                        (unsigned long long)e.fileOffset);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (removeAt >= 0) mPatchLib.RemoveAt((size_t)removeAt);
    ImGui::Separator();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::DrawPatchResultsModal()
{
    if (mShowPatchResults) { ImGui::OpenPopup("Apply Changes to Disc"); mShowPatchResults = false; }
    ImGui::SetNextWindowSize(ImVec2(620, 360), ImGuiCond_FirstUseEver);
    if (!ImGui::BeginPopupModal("Apply Changes to Disc", nullptr)) return;
    ImGui::TextUnformatted(mPatchResultText.c_str());
    ImGui::Separator();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::ApplyChangesToDisc(IPlatform& platform)
{
    if (mDataDir.empty())
    {
        mPatchResultText = "Set a Data Directory first - Patch targets the game files under it.";
        mShowPatchResults = true;
        return;
    }

    std::vector<PatchOutcome> outcomes;
    auto readMem = [this](uint32_t a, uint32_t l, std::vector<uint8_t>& out) -> bool {
        MemoryReadResult r = mMemBackend.ReadOne(a, l);
        if (!r.success || r.bytes.size() != l) return false;
        out = std::move(r.bytes);
        return true;
    };
    const std::string script = mPatchLib.EmitPython(readMem, outcomes);

    // Absolute: python is started with the Data Directory as its working directory, so a
    // relative "data/se_patch.py" would be looked up as data/data/se_patch.py.
    std::string scriptPath = AbsolutePath(mDataDir);
    if (!scriptPath.empty() && scriptPath.back() != '/' && scriptPath.back() != '\\')
        scriptPath += '/';
    scriptPath += "se_patch.py";

    std::string writeError;
    const bool wrote = WriteFileAtomically(scriptPath, script.data(), script.size(), writeError);

    int changed = 0, unchanged = 0, failed = 0;
    std::string detail;
    for (const PatchOutcome& o : outcomes)
    {
        if (o.readFailed) { ++failed; detail += "  [can't read memory] " + o.location->label + "\n"; }
        else if (o.changed)
        {
            ++changed;
            char line[256];
            std::snprintf(line, sizeof(line), "  [patch] %s @ %llu  (%u bytes)\n",
                          o.location->file.c_str(), (unsigned long long)o.location->fileOffset,
                          o.location->length);
            detail += line;
        }
        else ++unchanged;
    }

    bool launched = false;
    if (wrote && changed > 0)
    {
        // An auxiliary program, not the emulator: LaunchTool leaves the emulator SE owns alone (starting
        // this through the emulator launcher would have replaced its pid and stranded the real one).
        std::string err;
        const std::string workDir = AbsolutePath(mDataDir);
#ifdef _WIN32
        launched = platform.LaunchTool("py", { "-3", scriptPath }, workDir.c_str(), &err)
                || platform.LaunchTool("python", { scriptPath }, workDir.c_str(), &err);
#else
        launched = platform.LaunchTool("python3", { scriptPath }, workDir.c_str(), &err);
#endif
    }

    char hdr[512];
    std::snprintf(hdr, sizeof(hdr),
                  "%s\n\n%d location(s) changed, %d unchanged, %d unreadable.\n"
                  "Script: %s\n%s\n\n",
                  !wrote ? ("FAILED to write the patch script: " + writeError).c_str() :
                  changed == 0 ? "Nothing to patch - no known location differs from its baseline."
                               : (launched ? "Running the patch script (python)..."
                                           : "Wrote the patch script, but couldn't launch python. "
                                             "Run se_patch.py by hand."),
                  changed, unchanged, failed, scriptPath.c_str(),
                  changed > 0 ? "Changed locations:" : "");
    mPatchResultText = std::string(hdr) + detail;
    mShowPatchResults = true;
}

void App::DoSaveProject(IPlatform& platform)
{
    // IPlatform::SaveFile prompts (desktop Save-As / web download); emit the project text
    // through it under a suggested name.
    const std::string text = mPatchLib.Serialize();
    const SaveOutcome saved = platform.SaveFile("patches.seproj", text.data(), text.size());
    if (saved == SaveOutcome::Saved)
    {
        mPatchLib.ClearDirty();
        mPatchResultText = "Saved the patch project (" + std::to_string(mPatchLib.Count()) +
                           " location(s)).";
    }
    else if (saved == SaveOutcome::Cancelled)
    {
        // Still dirty, but nothing went wrong -- say so without crying failure.
        mPatchResultText = "Project save was cancelled; nothing was written.";
    }
    else
    {
        mPatchResultText = "Could not write the patch project. The file was not saved.";
    }
    mShowPatchResults = true;
}

void App::DoOpenProject(IPlatform& platform)
{
    std::string path;
    if (!platform.OpenFileDialogFiltered(path, "Saturn Explorer project", "seproj") &&
        !platform.OpenFileDialog(path))
        return;   // cancelled
    std::string why;
    if (mPatchLib.LoadProject(path, &why))
    {
        mPatchResultText = "Loaded " + std::to_string(mPatchLib.Count()) +
                           " location(s) from the project.";
    }
    else
    {
        // Say which record or header the parse stopped on: "couldn't open that project file" for
        // a file that is one bad line away from loading sends the user looking in the wrong place.
        mPatchResultText = why.empty() ? "Couldn't open that project file."
                                       : "Couldn't open that project: " + why;
    }
    mShowPatchResults = true;
}

void App::DrawClosePromptModal(IPlatform& platform)
{
    if (mClosePrompt) { ImGui::OpenPopup("Unsaved Patch Changes"); mClosePrompt = false; }
    if (!ImGui::BeginPopupModal("Unsaved Patch Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::TextWrapped("You have unsaved patch locations. Save the project before exiting?");
    ImGui::Separator();
    if (ImGui::Button("Save"))
    {
        DoSaveProject(platform);
        if (!mPatchLib.Dirty())   // saved (not cancelled): proceed with the close
        {
            mClosePromptActive = false;
            platform.AcknowledgeClose();
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard"))
    {
        mClosePromptActive = false;
        platform.AcknowledgeClose();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
    {
        // Dismiss the close request entirely so the app keeps running (the platform's
        // close-request flag is cleared; without this the prompt would re-raise next frame).
        mClosePromptActive = false;
        platform.CancelClose();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void App::DrawBuildResultModal()
{
    if (mShowBuildResult) { ImGui::OpenPopup("Build Disc Image###BuildResults"); mShowBuildResult = false; }
    ImGui::SetNextWindowSize(ImVec2(660, 340), ImGuiCond_FirstUseEver);
    if (!ImGui::BeginPopupModal("Build Disc Image###BuildResults", nullptr)) return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(mBuildResultText.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static std::string PathDirectory(const std::string& path);   // defined below

// The "Build Disc Image" options dialog: pick BIN/CUE (default) or ISO, then Build / Build &
// Launch. The actual work is App::BuildDisc.
void App::DrawBuildDiscModal(IPlatform& platform)
{
    if (mOpenBuildDiscModal) { ImGui::OpenPopup("Build Disc Image###BuildOptions"); mOpenBuildDiscModal = false; }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Build Disc Image###BuildOptions", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

    ImGui::TextDisabled("Rebuilds the data track from the Data Directory. The original audio "
                        "tracks, track layout and boot info are preserved.");
    ImGui::Spacing();
    ImGui::TextUnformatted("Output format");
    ImGui::RadioButton("BIN/CUE  (recommended — keeps CD-audio tracks)", &mBuildFormatBinCue, 1);
    ImGui::RadioButton("ISO  (data track only)", &mBuildFormatBinCue, 0);
    ImGui::Spacing();
    ImGui::TextDisabled("Data Directory: %s", mDataDir.c_str());
    const std::string rom = mLauncher.Rom();
    if (!rom.empty()) ImGui::TextDisabled("Source disc:    %s", PathBasename(rom).c_str());
    else if (mDisc.IsOpen()) ImGui::TextDisabled("Source disc:    %s", PathBasename(mDisc.ImagePath()).c_str());
    else ImGui::TextDisabled("Source disc:    (none — no IP.BIN / audio tracks available)");

    ImGui::Separator();
    if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ImGui::Button("Build", ImVec2(110, 0))) { ImGui::CloseCurrentPopup(); BuildDisc(platform, false); }
    ImGui::SameLine();
    if (ImGui::Button("Build & Launch", ImVec2(140, 0))) { ImGui::CloseCurrentPopup(); BuildDisc(platform, true); }
    ImGui::SameLine();
    // Independent self-check: re-encode the source disc's data track and diff it against the
    // original raw sectors, proving the EDC/ECC encoder reproduces genuine CD-ROM sectors.
    const bool haveSource = !mLauncher.Rom().empty() || mDisc.IsOpen();
    ImGui::BeginDisabled(!haveSource);
    if (ImGui::Button("Verify Encoder", ImVec2(130, 0))) { ImGui::CloseCurrentPopup(); VerifyEncoder(); }
    ImGui::EndDisabled();
    if (!haveSource && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Open a disc image or select the game ROM first.");
    ImGui::EndPopup();
}

// Re-encode the source disc's Track 01 and byte-compare against the original raw sectors — a fully
// independent check that the MODE1/2352 EDC/ECC encoder matches a real CD-ROM. Result in the modal.
void App::VerifyEncoder()
{
    auto report = [&](const std::string& msg) { mBuildResultText = msg; mShowBuildResult = true; };
    const std::string rom = mLauncher.Rom();
    const std::string source = !rom.empty() ? rom : (mDisc.IsOpen() ? mDisc.ImagePath() : std::string());
    if (source.empty()) { report("No source disc — open a disc image or select the game ROM first."); return; }

    const VerifyEncodeResult v = VerifyDataTrackEncoding(source);
    if (!v.ok) { report("Verify could not run:\n" + v.error); return; }

    std::string msg = "Encoder verification against " + PathBasename(source) + "\n\n";
    msg += "Sectors checked: " + std::to_string(v.sectorsChecked) + "\n";
    if (v.match)
    {
        msg += "Result: MATCH — every re-encoded sector is byte-for-byte identical to the\n"
               "original disc, so the sync / address / EDC / ECC encoder is correct.";
    }
    else
    {
        msg += "Mismatches:      " + std::to_string(v.mismatches) + "\n";
        if (v.firstMismatchByte >= 0)
        {
            char b[96];
            std::snprintf(b, sizeof b, "First at LBA %u, byte offset %d within the 2352-byte sector.",
                          v.firstMismatchLba, v.firstMismatchByte);
            msg += b;
        }
    }
    mLog.Info("Verified disc encoder against " + PathBasename(source) + ": " +
              (v.match ? "match" : std::to_string(v.mismatches) + " mismatch(es)"));
    report(msg);
}

// Rebuild the disc from the Data Directory: Track 01 from the modified filesystem (with the
// original IP.BIN + PVD ids), audio/extra tracks copied verbatim from the source disc, into
// BIN/CUE or a data-only ISO. Optionally launch the result. Outcome shown in a modal.
void App::BuildDisc(IPlatform& platform, bool launch)
{
    auto report = [&](const std::string& msg) { mBuildResultText = msg; mShowBuildResult = true; };
    if (mDataDir.empty()) { report("Set a Data Directory first — the build packs the files under it."); return; }
    if (!IsDirectory(mDataDir)) { report("The Data Directory is not a folder:\n" + mDataDir); return; }

    const bool binCue = mBuildFormatBinCue != 0;
    const std::string rom = mLauncher.Rom();

    // Resolved, so its parent is a real directory: the parent of a bare relative "data" is ""
    // and the output landed inside the tree being packed, where the next build packed it.
    const std::string dataDir = CanonicalPath(mDataDir);
    if (dataDir.empty()) { report("The Data Directory could not be resolved:\n" + mDataDir); return; }

    // One source disc supplies both the track layout and the boot header: the selected ROM if
    // there is one, else the disc open in Disc Explorer. Taking the header from one and the
    // tracks from the other built game B's boot sector onto game A's disc.
    const std::string source = !rom.empty() ? rom : (mDisc.IsOpen() ? mDisc.ImagePath() : std::string());
    const bool sourceIsOpenDisc = mDisc.IsOpen() &&
        (rom.empty() || mDisc.ImagePath() == rom || SameFile(mDisc.ImagePath(), rom));

    IsoBuildOptions iso;
    iso.rootDir = dataDir;

    // Boot header + PVD ids: an IP.BIN file in the Data Directory wins; otherwise take the 32 KB
    // system area and the reader's PVD ids from the source disc (open Disc Explorer, else ROM).
    std::string ipSource;
    const std::string ipPath = dataDir + "/IP.BIN";
    if (PathExists(ipPath))
    {
        std::string bytes;
        if (!ReadWholeFile(ipPath, bytes)) { report("Could not read " + ipPath); return; }
        iso.ipBin.assign(bytes.begin(), bytes.end());
        if (iso.ipBin.size() > 32768) iso.ipBin.resize(32768);
        ipSource = "IP.BIN in the Data Directory";
    }
    else
    {
        auto grab = [&](DiscImage& d, const IsoFs& fs) -> bool {
            if (!d.ReadBootHeader(iso.ipBin)) return false;
            if (fs.ok)
            {
                if (!fs.volumeId.empty()) iso.volumeId = fs.volumeId;
                if (!fs.systemId.empty()) iso.systemId = fs.systemId;
                iso.publisherId   = fs.publisherId;
                iso.preparerId    = fs.preparerId;
                iso.applicationId = fs.applicationId;
            }
            return true;
        };
        DiscImage src;
        if (sourceIsOpenDisc && grab(mDisc, mDiscFs))
            ipSource = "the open disc image (" + PathBasename(mDisc.ImagePath()) + ")";
        else if (!rom.empty() && src.Open(rom) && grab(src, IsoParse(src.Reader())))
            ipSource = "the selected ROM (" + PathBasename(rom) + ")";
    }
    if (!rom.empty()) iso.skipNames.push_back(PathBasename(rom));   // don't pack the source image

    // Output next to the Data Directory (outputs never live inside the packed tree).
    std::string stem = "saturn";
    if (!rom.empty()) { stem = PathBasename(rom); const size_t d = stem.find_last_of('.'); if (d != std::string::npos) stem.resize(d); }
    else if (!iso.volumeId.empty()) stem = iso.volumeId;
    std::string outDir = PathDirectory(dataDir);
    if (outDir.empty() && !dataDir.empty() && (dataDir[0] == '/' || dataDir[0] == '\\'))
        outDir = dataDir.substr(0, 1);   // "/game": the parent is the filesystem root
    if (outDir.empty() || PathIsWithin(outDir, dataDir))
    {
        report("The Data Directory has no parent folder to write the rebuilt disc into:\n" + dataDir);
        return;
    }
    if (outDir.back() != '/' && outDir.back() != '\\') outDir += '/';

    DiscBuildOptions d;
    d.iso = iso;
    d.sourceImage = source;
    d.binCue = binCue;
    d.outPath = outDir + stem + "_rebuilt" + (binCue ? ".cue" : ".iso");

    const DiscBuildResult res = BuildDiscImage(d);
    if (!res.ok) { report("Build failed:\n" + res.error); return; }

    char sz[64];
    std::snprintf(sz, sizeof sz, "%.1f MB", double(res.totalBytes) / 1048576.0);
    std::string msg;
    msg += binCue ? "Format: BIN/CUE\n" : "Format: ISO (data track only)\n";
    msg += "Cue:    " + res.cuePath + "\n";
    for (const std::string& o : res.outputs)
        if (o != res.cuePath) msg += "        " + PathBasename(o) + "\n";
    msg += "Files:  " + std::to_string(res.fileCount) + "    Dirs: " + std::to_string(res.dirCount) + "\n";
    msg += "Tracks: " + std::to_string(res.trackCount);
    if (res.audioTracksCopied) msg += "  (" + std::to_string(res.audioTracksCopied) + " audio copied)";
    msg += "\nSize:   " + std::string(sz) + "\n";
    msg += res.ipBinInjected
             ? "Boot header: injected from " + ipSource + "\n"
             : "Boot header: NONE FOUND - the disc likely won't boot. Put IP.BIN in the Data\n"
               "Directory, or select the original game as the ROM (Session > Game), and rebuild.\n";
    for (const std::string& w : res.warnings) msg += "Note: " + w + "\n";

    mLog.Info("Built disc image: " + res.cuePath + " (" + std::string(sz) + ")");

    if (launch)
    {
        msg += "\n";
        msg += LaunchSession(platform, res.cuePath)
                 ? "Launching the rebuilt disc in the emulator..."
                 : "Build succeeded, but launch failed - " + mLaunchValidation.message;
    }
    report(msg);
}
#endif  // SE_ENABLE_LIVE

// The "Set Game Data Directory" modal. Opened from the toolbar button, the status-bar path, or
// automatically when a search is requested with no directory set.
void App::DrawDataDirModal(IPlatform& platform)
{
    static char buf[1024] = {};
    if (mOpenDataDirModal)
    {
        std::snprintf(buf, sizeof(buf), "%s", mDataDir.c_str());
        ImGui::OpenPopup("Set Game Data Directory");
        mOpenDataDirModal = false;
    }

    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Set Game Data Directory", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextWrapped("Point Saturn Explorer at the game's original data: either a "
                           "folder containing the game's files, or an ISO / disc image.");
        ImGui::Spacing();
        ImGui::SetNextItemWidth(520.0f);
        ImGui::InputText("##datadir", buf, sizeof(buf));
        ImGui::SameLine();
        if (ImGui::Button("Folder..."))
        {
            std::string p;
            if (platform.PickDirectory(p))
            {
                std::snprintf(buf, sizeof(buf), "%s", p.c_str());
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("ISO / File..."))
        {
            std::string p;
            if (platform.OpenFileDialog(p))
            {
                std::snprintf(buf, sizeof(buf), "%s", p.c_str());
            }
        }

        ImGui::Separator();
        const bool valid = buf[0] != '\0';
        ImGui::BeginDisabled(!valid);
        if (ImGui::Button("OK", ImVec2(90, 0)))
        {
#ifdef SE_ENABLE_LIVE
            if (mDataDir != buf)
            {
                // Locate results are relative to the old directory; accepting one now would
                // record a path that names a different file.
                ClearLocateResults(mSearchRunner.Running() ? std::string()
                                   : "The Data Directory changed. Search again.");
            }
#endif
            mDataDir = buf;
            mSettingsDirty = true;   // remember the data dir across runs
            ImGui::CloseCurrentPopup();
            if (mSearchAfterSetDir)
            {
                mSearchAfterSetDir = false;
                RunPendingSearch();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0)))
        {
            mSearchAfterSetDir = false;   // abandon any pending search
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// "Search Options..." dialog (opened from the texture right-click). Chooses the compression
// type and the set of files/directories to search, then runs the search on Save & Search.
void App::DrawSearchOptionsModal(IPlatform& platform)
{
    const bool justOpened = mOpenSearchOptions;
    if (mOpenSearchOptions)
    {
        ImGui::OpenPopup("Search Options");
        mOpenSearchOptions = false;
    }

    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Search Options", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    ImGui::TextWrapped("Search for: %s", mPendingSearchLabel.c_str());
    ImGui::Spacing();

    // Compression Type.
    const char* kComp[] = {"None", "PRS"};
    int compIdx = (mSearchOptions.compression == SearchCompression::Prs) ? 1 : 0;
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::Combo("Compression Type", &compIdx, kComp, IM_ARRAYSIZE(kComp)))
    {
        mSearchOptions.compression =
            compIdx == 1 ? SearchCompression::Prs : SearchCompression::None;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    ImGui::SetItemTooltip(
        "None: find the texture's raw bytes.\n"
        "PRS: find the texture inside a PRS-compressed block (each file is decompressed and "
        "checked). Slower, and files larger than 64 MB are skipped.");

    ImGui::Spacing();
    ImGui::TextUnformatted("Search in these files / folders:");
    static int selPath = -1;
    if (justOpened) selPath = -1;   // don't carry a stale row selection into a fresh open
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginListBox("##searchpaths", ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 5)))
    {
        for (int i = 0; i < static_cast<int>(mSearchOptions.paths.size()); ++i)
        {
            const bool sel = (selPath == i);
            if (ImGui::Selectable(mSearchOptions.paths[i].c_str(), sel))
            {
                selPath = i;
            }
        }
        if (mSearchOptions.paths.empty())
        {
            ImGui::TextDisabled("(empty — the game data directory will be searched)");
        }
        ImGui::EndListBox();
    }

    if (ImGui::Button("Add File..."))
    {
        std::string p;
        if (platform.OpenFileDialog(p) && !p.empty())
        {
            mSearchOptions.paths.push_back(p);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Folder..."))
    {
        std::string p;
        if (platform.PickDirectory(p) && !p.empty())
        {
            mSearchOptions.paths.push_back(p);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selPath < 0 || selPath >= static_cast<int>(mSearchOptions.paths.size()));
    if (ImGui::Button("Remove Selected"))
    {
        mSearchOptions.paths.erase(mSearchOptions.paths.begin() + selPath);
        selPath = -1;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(mSearchOptions.paths.empty());
    if (ImGui::Button("Clear"))
    {
        mSearchOptions.paths.clear();
        selPath = -1;
    }
    ImGui::EndDisabled();

    if (mSearchOptions.paths.empty() && mDataDir.empty())
    {
        ImGui::TextColored(ui::Color(ImVec4(0.90f, 0.55f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1)),
                           "No files/folders chosen and no game data directory is set.");
    }

    ImGui::Separator();
    // Save & Search: persist the options, close, and kick the search.
    const bool canSearch = !mSearchOptions.paths.empty() || !mDataDir.empty();
    ImGui::BeginDisabled(!canSearch);
    if (ImGui::Button("Save && Search", ImVec2(130, 0)))
    {
        SaveSearchOptions();
        mSettingsDirty = true;
        std::vector<std::string> roots =
            mSearchOptions.paths.empty() ? std::vector<std::string>{mDataDir}
                                         : mSearchOptions.paths;
        const char* scope = mSearchOptions.paths.empty()
                                ? "the game data directory"
                                : (mSearchOptions.paths.size() == 1 ? "the chosen location"
                                                                    : "the chosen locations");
        ImGui::CloseCurrentPopup();
        LaunchSearch(std::move(roots), mSearchOptions.compression, scope);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(100, 0)))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Results of a texture search: which file(s) it was found in and where. Each file is
// a clickable link that reveals it in the OS file manager (Explorer/Finder/etc.).
void App::DrawDataSearchResults(IPlatform& platform)
{
    // No guard for a locate search here: LaunchSearch raises the window its destination names,
    // so a locate never turns this one on in the first place. It used to raise this window for
    // every search and then suppress it from here when a locate was running.
    if (!mShowSearchResults)
    {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(620, 320), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Data Search Results", &mShowSearchResults))
    {
        // While the worker runs, show live progress + a Cancel button. The results themselves
        // only exist here once the runner has handed them over, so there is nothing to read early.
        if (mSearchRunner.Running())
        {
            const SearchProgress& progress = mSearchRunner.Progress();
            const size_t done = progress.filesScanned.load();
            const size_t total = progress.filesTotal.load();
            ImGui::Text("Searching %s%s\xe2\x80\xa6", mSearchRunner.ScopeText().c_str(),
                        progress.filesSkipped.load() ? " (some large files skipped)" : "");
            const float frac = total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
            char ov[64];
            std::snprintf(ov, sizeof(ov), "%zu / %zu files", done, total);
            ImGui::ProgressBar(frac, ImVec2(-FLT_MIN, 0), ov);

            const uint64_t curSz = progress.curFileSize.load();
            if (curSz)   // within-file position, meaningful for a PRS scan of a big file
            {
                const uint64_t off = progress.curOffset.load();
                ImGui::ProgressBar(curSz ? static_cast<float>(off) / static_cast<float>(curSz) : 0.0f,
                                   ImVec2(-FLT_MIN, 0), "current file");
            }
            if (ImGui::Button("Cancel"))
            {
                mSearchRunner.Cancel();
            }
            ImGui::End();
            return;
        }

        ImGui::TextWrapped("%s", mSearchSummary.c_str());
        ImGui::Separator();
        if (mSearchResults.empty())
        {
            // Every search kind lands here (a texture, Memory bytes, SH-2 code), so the advice is not the texture's alone,
            // and it wraps: one long disabled line ran off the window's edge.
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("No matches. The bytes may be stored compressed or in a different form in the game "
                               "files, or the search location is wrong. For a texture, Search Options... in the "
                               "Texture Viewer's right-click menu can also search PRS-compressed files.");
            ImGui::PopStyleColor();
        }
        for (const DataSearchHit& hit : mSearchResults)
        {
            if (ImGui::Selectable(hit.path.c_str()))
            {
                platform.RevealPath(hit.path.c_str());
            }
            ImGui::SetItemTooltip("Click to reveal this file in the file manager");

            ImGui::Indent();
            std::string offs;
            for (size_t i = 0; i < hit.offsets.size(); ++i)
            {
                if (i >= 16)
                {
                    offs += "  (+" + std::to_string(hit.offsets.size() - i) + " more)";
                    break;
                }
                char o[24];
                std::snprintf(o, sizeof(o), "0x%llX",
                              static_cast<unsigned long long>(hit.offsets[i]));
                if (!offs.empty()) offs += ", ";
                offs += o;
            }
            ImGui::TextDisabled("%s: %s", hit.offsets.size() == 1 ? "offset" : "offsets", offs.c_str());
            ImGui::Unindent();
        }
    }
    ImGui::End();
}

// Disc-image extensions for the ROM Browse filter (Saturn discs + common images).
static const char* kRomExts = "cue,chd,iso,ccd,mds,mdf,img,bin,gdi,nrg,cdi,m3u";

static std::string PathDirectory(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

static void DrawLaunchStatusMark(bool ok, const char* label)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetTextLineHeight();
    const ImVec2 c(p.x + 8.0f, p.y + h * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(ok ? ImVec4(0.25f, 0.76f, 0.38f, 1.0f)
                                              : ImVec4(0.90f, 0.30f, 0.27f, 1.0f));
    dl->AddCircleFilled(c, 7.0f, color, 16);
    if (ok)
    {
        dl->AddLine(ImVec2(c.x - 3.5f, c.y), ImVec2(c.x - 0.8f, c.y + 2.8f), IM_COL32_WHITE, 1.6f);
        dl->AddLine(ImVec2(c.x - 0.8f, c.y + 2.8f), ImVec2(c.x + 4.0f, c.y - 3.0f), IM_COL32_WHITE, 1.6f);
    }
    else
    {
        dl->AddLine(ImVec2(c.x - 3.0f, c.y - 3.0f), ImVec2(c.x + 3.0f, c.y + 3.0f), IM_COL32_WHITE, 1.6f);
        dl->AddLine(ImVec2(c.x + 3.0f, c.y - 3.0f), ImVec2(c.x - 3.0f, c.y + 3.0f), IM_COL32_WHITE, 1.6f);
    }
    ImGui::Dummy(ImVec2(17.0f, h));
    ImGui::SameLine(0.0f, 7.0f);
    ImGui::TextUnformatted(label);
}

// Heroicons' solid star adapted to ImGui draw-list geometry. Rendering the icon as
// vectors avoids depending on a Unicode glyph that may not exist in the active font.
static void DrawLaunchDefaultBadge()
{
    const char* text = "Default";
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 size(textSize.x + 35.0f, ImGui::GetFrameHeight());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 green = ImGui::GetColorU32(ui::Color(ImVec4(0.30f, 0.85f, 0.40f, 1.0f), ImVec4(22/255.0f,117/255.0f,60/255.0f,1)));
    const ImU32 bg = ImGui::GetColorU32(ui::Color(ImVec4(0.10f, 0.34f, 0.18f, 0.72f), ImVec4(223/255.0f,241/255.0f,229/255.0f,1)));
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, 4.0f);
    dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), green, 4.0f);

    const ImVec2 c(p.x + 13.0f, p.y + size.y * 0.5f);
    const float r = 7.0f;
    const ImVec2 star[10] = {
        {c.x, c.y - r}, {c.x + 0.225f*r, c.y - 0.309f*r},
        {c.x + 0.951f*r, c.y - 0.309f*r}, {c.x + 0.363f*r, c.y + 0.118f*r},
        {c.x + 0.588f*r, c.y + 0.809f*r}, {c.x, c.y + 0.382f*r},
        {c.x - 0.588f*r, c.y + 0.809f*r}, {c.x - 0.363f*r, c.y + 0.118f*r},
        {c.x - 0.951f*r, c.y - 0.309f*r}, {c.x - 0.225f*r, c.y - 0.309f*r},
    };
    dl->AddConvexPolyFilled(star, 10, green);
    dl->AddText(ImVec2(p.x + 25.0f, p.y + (size.y - textSize.y) * 0.5f), green, text);
}

enum class LaunchGlyph
{
    Play,
    Save,
};

static void DrawLaunchPlayGlyph(ImDrawList* dl, const ImVec2 center, float size, ImU32 color)
{
    const float half = size * 0.5f;
    const ImVec2 points[3] = {
        {center.x - half * 0.65f, center.y - half},
        {center.x - half * 0.65f, center.y + half},
        {center.x + half, center.y},
    };
    dl->AddPolyline(points, 3, color, ImDrawFlags_Closed, 1.7f);
}

static void DrawLaunchSaveGlyph(ImDrawList* dl, const ImVec2 center, float size, ImU32 color)
{
    const float half = size * 0.5f;
    const ImVec2 a(center.x - half, center.y - half);
    const ImVec2 b(center.x + half, center.y + half);
    dl->AddRect(a, b, color, 1.5f, ImDrawFlags_None, 1.6f);
    dl->AddRect(ImVec2(a.x + size * 0.23f, a.y),
                ImVec2(b.x - size * 0.20f, a.y + size * 0.36f), color, 0.5f, ImDrawFlags_None, 1.4f);
    dl->AddRect(ImVec2(a.x + size * 0.22f, a.y + size * 0.60f),
                ImVec2(b.x - size * 0.22f, b.y), color, 0.5f, ImDrawFlags_None, 1.4f);
}

static bool DrawLaunchIconButton(const char* id, const char* label, LaunchGlyph glyph,
                                 const ImVec2 size, bool primary = false)
{
    if (primary)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.43f, 0.78f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::Color(ImVec4(0.20f, 0.50f, 0.88f, 1.0f), ImVec4(0.12f, 0.40f, 0.72f, 1.0f)));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.36f, 0.69f, 1.0f));
    }
    const bool clicked = ImGui::Button(id, size);
    if (primary) ImGui::PopStyleColor(3);

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    const float glyphSize = 14.0f;
    const float gap = 8.0f;
    const float totalWidth = glyphSize + gap + textSize.x;
    const float startX = min.x + ((max.x - min.x) - totalWidth) * 0.5f;
    const float centerY = (min.y + max.y) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(primary ? ImVec4(1,1,1,1) : ImGui::GetStyle().Colors[ImGuiCol_Text]);
    const ImVec2 glyphCenter(startX + glyphSize * 0.5f, centerY);
    if (glyph == LaunchGlyph::Play)
        DrawLaunchPlayGlyph(dl, glyphCenter, glyphSize, color);
    else
        DrawLaunchSaveGlyph(dl, glyphCenter, glyphSize, color);
    dl->AddText(ImVec2(startX + glyphSize + gap, centerY - textSize.y * 0.5f), color, label);
    return clicked;
}

static void DrawLaunchRocketIcon(ImDrawList* dl, const ImVec2 center, float size, ImU32 color)
{
    const float r = size * 0.5f;
    dl->AddLine(ImVec2(center.x - r * 0.55f, center.y + r * 0.40f),
                ImVec2(center.x + r * 0.48f, center.y - r * 0.63f), color, 1.8f);
    dl->AddBezierCubic(ImVec2(center.x + r * 0.48f, center.y - r * 0.63f),
                       ImVec2(center.x + r * 0.82f, center.y - r * 0.75f),
                       ImVec2(center.x + r * 0.76f, center.y - r * 0.18f),
                       ImVec2(center.x + r * 0.18f, center.y + r * 0.38f), color, 1.8f);
    dl->AddLine(ImVec2(center.x + r * 0.18f, center.y + r * 0.38f),
                ImVec2(center.x - r * 0.55f, center.y + r * 0.40f), color, 1.8f);
    dl->AddCircle(ImVec2(center.x + r * 0.24f, center.y - r * 0.18f), r * 0.18f, color, 12, 1.5f);
    dl->AddLine(ImVec2(center.x - r * 0.42f, center.y + r * 0.33f),
                ImVec2(center.x - r * 0.72f, center.y + r * 0.74f), color, 1.6f);
    dl->AddLine(ImVec2(center.x - r * 0.20f, center.y + r * 0.48f),
                ImVec2(center.x - r * 0.47f, center.y + r * 0.82f), color, 1.6f);
}

static void DrawLaunchEmulatorIcon(bool mednafen)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float size = 32.0f;
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 border = ImGui::GetColorU32(ImVec4(0.30f, 0.35f, 0.42f, 1.0f));
    const ImU32 tile = ImGui::GetColorU32(ImVec4(0.08f, 0.10f, 0.14f, 0.88f));
    dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), tile, 6.0f);
    dl->AddRect(p, ImVec2(p.x + size, p.y + size), border, 6.0f);
    if (mednafen)
    {
        const char* m = "M";
        const float fontSize = 20.0f;
        ImFont* font = ImGui::GetFont();
        const ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, m);
        dl->AddText(font, fontSize,
                    ImVec2(p.x + (size - ts.x) * 0.5f, p.y + (size - ts.y) * 0.5f),
                    ImGui::GetColorU32(ImVec4(0.92f, 0.94f, 0.96f, 1.0f)), m);
    }
    else
    {
        const ImU32 purple = ImGui::GetColorU32(ImVec4(0.65f, 0.43f, 0.91f, 1.0f));
        const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.55f);
        dl->AddRectFilled(ImVec2(c.x - 10.0f, c.y - 6.0f), ImVec2(c.x + 10.0f, c.y + 6.0f), purple, 5.0f);
        dl->AddLine(ImVec2(c.x - 6.0f, c.y - 3.0f), ImVec2(c.x - 6.0f, c.y + 3.0f), tile, 1.6f);
        dl->AddLine(ImVec2(c.x - 9.0f, c.y), ImVec2(c.x - 3.0f, c.y), tile, 1.6f);
        dl->AddCircleFilled(ImVec2(c.x + 5.0f, c.y - 1.5f), 1.4f, tile);
        dl->AddCircleFilled(ImVec2(c.x + 8.0f, c.y + 1.5f), 1.4f, tile);
    }
}

void App::RefreshLaunchValidation()
{
    // Filesystem validation is intentionally event-driven. BuildTopBarViewModel is
    // called every frame, and probing an unavailable network path from there can
    // stall the entire UI.
    mLaunchValidation = mLauncher.Validate();
}

TopBarViewModel App::BuildTopBarViewModel() const
{
    TopBarViewModel vm;
    vm.source = mSource.type;
    vm.connected = mbLiveSource;
#ifdef SE_ENABLE_LIVE
    vm.recording = mbRecording;
#endif
    vm.paused = mbPaused;
    vm.frameControl = mbHasData && mContext && se_supports_frame_control(ControlContext());
#ifdef SE_ENABLE_LIVE
    // Both halves must be there: a state has actually arrived, and the emulator can take one
    // back. A build without rewind support streams nothing, so this simply stays false.
    vm.canSaveState = mStateSlots.HaveState() &&
                      se_supports_state_rewind(ControlContext()) != 0;
    vm.hasEmulatorStates = mEmuSlotCount > 0;
    // Pause, frame step and every load are applied at the emulator's frame gate, and a save-state
    // load needs its real savestate hooks: a build without them would take the request and do nothing.
    vm.canPause = LiveHas(SE_LIVE_CAP_FRAME_GATE);
    vm.canSaveState = vm.canSaveState && LiveHas(SE_LIVE_CAP_FRAME_GATE) &&
                      LiveHas(SE_LIVE_CAP_STATE_REWIND);
    // Loading a slot sends the file's own state, so unlike Save it does not wait for one to be
    // streamed: right after a restart nothing has arrived yet, and the slots on disk still load.
    vm.canLoadState = se_supports_state_rewind(ControlContext()) != 0 &&
                      LiveHas(SE_LIVE_CAP_FRAME_GATE) && LiveHas(SE_LIVE_CAP_STATE_REWIND);
    vm.hasEmulatorStates = vm.hasEmulatorStates && LiveHas(SE_LIVE_CAP_FRAME_GATE);
    // Explicit version check: LiveHas answers yes for a pre-v24 server, which has no ESV at all.
    // Not while halted at a breakpoint: the save is written at a frame boundary, which a halt never
    // reaches, so it would save whatever state the resume runs into instead of the one shown.
    vm.canSaveEmulatorState = mbLiveSource && mEmuSlotCount > 0 &&
                              se_live_server_version(&mDataSource) >= SE_LIVE_MINVER_EMUSAVE &&
                              LiveHas(SE_LIVE_CAP_EMU_SAVE) &&
                              !se_live_get_stop(&mDataSource, nullptr, nullptr, nullptr);
#endif
    vm.launchValid = mLaunchValidation.valid;
    vm.launchValidationMessage = mLaunchValidation.message;
#ifdef SE_ENABLE_LIVE
    // An emulator this app started is replaced by Launch (LaunchSession stops it first); one it did not
    // start cannot be, and a second would be refused or run beside it. Only while that emulator is there:
    // the live source stays open after it exits, waiting to reattach, and a launch then is what it attaches to.
    vm.liveEmulatorNotOwned = mbLiveSource && !mbLaunchedEmulator && se_live_attached(&mDataSource) != 0;
    // Bounded, so an emulator that never connects (a wrong game, a build without the live server) does not
    // leave Launch greyed for good.
    const double kLaunchSettleSeconds = 15.0;
    vm.launchInFlight = mbLaunchedEmulator && mbAutoConnectLive && !mbLiveSource && mLaunchStartedAt >= 0.0 &&
                        ImGui::GetTime() - mLaunchStartedAt < kLaunchSettleSeconds;
#endif
    // Auto-connect is a cheap background poll. It must not disable launching or
    // loading a dump while Saturn Explorer waits for an emulator to appear.
    vm.operationBusy = false;
    // Patch feature enablement inputs — consulted by TopBarCommandEnabled for the Patch items.
#ifdef SE_ENABLE_LIVE   // the Patch feature (PatchLibrary.h) is in the live build only
    vm.patchLocationCount = static_cast<int>(mPatchLib.Count());
#endif
    vm.hasDataDir = !mDataDir.empty();
    return vm;
}

void App::DrawDumpTexturesMenu(const TopBarViewModel& state,
                               std::vector<TopBarCommand>& commands)
{
    const bool enabled = TopBarCommandEnabled(TopBarCommandType::DumpTextures, state);
    ImGui::BeginDisabled(!enabled);
    if (ImGui::Button("Dump Textures")) ImGui::OpenPopup("##dump_textures_menu");
    ImGui::EndDisabled();
    ImGui::SetItemTooltip(
        "Write a layer's graphics to the export folder: for VDP1, every sprite on screen as "
        "its own BMP; for a scroll screen, its tileset and tile-index CSV.");
    if (!ImGui::BeginPopup("##dump_textures_menu")) return;

    // Driven off LayerPanelList so this menu, the panel tabs and the Windows menu cannot
    // disagree about which layers exist or what they are called.
    for (const LayerPanelDesc& layer : LayerPanelList())
        if (ImGui::MenuItem(layer.title))
            commands.emplace_back(TopBarCommandType::DumpTextures, static_cast<int>(layer.id));
    ImGui::EndPopup();
}

void App::DrawWindowsMenu(std::vector<TopBarCommand>& commands)
{
    if (ImGui::Button("Windows")) ImGui::OpenPopup("##windows_menu");
    ImGui::SetItemTooltip("Show, hide, and arrange debugger windows");
    if (!ImGui::BeginPopup("##windows_menu")) return;

    // Panels are grouped into category submenus (display order fixed here); the toggle
    // command still carries each panel's flat PanelList index, so that mapping is unchanged.
    static const char* kCategories[] = {
        "Graphics", "Memory & Data", "Debugger", "Audio", "Files & Input"
    };
    for (const char* cat : kCategories)
    {
        if (!ImGui::BeginMenu(cat)) continue;
        int index = 0;
        for (const PanelInfo& panel : PanelList())
        {
            if (std::strcmp(panel.category, cat) == 0 &&
                ImGui::MenuItem(panel.label, nullptr, mPanels.*(panel.flag)))
                commands.emplace_back(TopBarCommandType::ToggleWindow, index);
            ++index;
        }
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Reset Layout")) commands.emplace_back(TopBarCommandType::ResetLayout);
    if (ImGui::MenuItem("Save Layout")) commands.emplace_back(TopBarCommandType::SaveLayout);
    ImGui::EndPopup();
}

// Shared keyboard-shortcut prelude. Called every frame on all platforms (whether the visible bar
// is the ImGui toolbar or the native Win32 menu), so the hotkeys fire even when the ImGui toolbar
// isn't drawn. Enqueues the same TopBarCommands the toolbar/menu items do.
void App::CollectToolbarShortcuts(std::vector<TopBarCommand>& commands, const TopBarViewModel& state)
{
    if (AppShortcut(ImGuiMod_Ctrl | ImGuiKey_O) &&
        TopBarCommandEnabled(TopBarCommandType::LoadYabauseState, state))
        commands.emplace_back(TopBarCommandType::LoadYabauseState);
    if (AppShortcut(ImGuiKey_F5))
    {
        if (TopBarCommandEnabled(TopBarCommandType::Launch, state))
            commands.emplace_back(TopBarCommandType::Launch);
        else
        {
            // The native menu greys the item with no room for a reason; a key press would otherwise do nothing
            // at all. A press during a launch in flight is ignored quietly (it is said in the status line only).
            const std::string why = LaunchDisabledReason(state);
            if (!why.empty())
            {
                mOperationStatus = why;
                mOperationError = false;
                if (!state.launchInFlight) mLog.Info("Launch: " + why);
            }
        }
    }
    if (AppShortcut(ImGuiKey_F6) && TopBarCommandEnabled(TopBarCommandType::TogglePause, state))
        commands.emplace_back(TopBarCommandType::TogglePause);
    if (AppShortcut(ImGuiKey_F10) && TopBarCommandEnabled(TopBarCommandType::StepFrame, state))
        commands.emplace_back(TopBarCommandType::StepFrame);
    if (AppShortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_D) &&
        TopBarCommandEnabled(TopBarCommandType::DumpMemory, state))
        commands.emplace_back(TopBarCommandType::DumpMemory);
    if (AppShortcut(ImGuiKey_F12)) commands.emplace_back(TopBarCommandType::TakeScreenshot);
#ifndef SE_NO_DEMO_MENU
    // Demo Mode: F7 start/stop, F8 next beat, Shift+F8 previous beat. Applied in UpdateDemo.
    if (AppShortcut(ImGuiKey_F7)) mDemoReqToggle = true;
    if (AppShortcut(ImGuiMod_Shift | ImGuiKey_F8)) mDemoReqPrev = true;
    else if (AppShortcut(ImGuiKey_F8)) mDemoReqNext = true;
#endif
}

void App::DrawToolbar(std::vector<TopBarCommand>& commands)
{
    const TopBarViewModel state = BuildTopBarViewModel();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float height = ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.y * 2.0f;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::BeginViewportSideBar("##Toolbar", vp, ImGuiDir_Up, height, flags))
    {
        // Session consolidates the former Source / Emulator / Game buttons + launch.
        DrawSessionMenu(state, commands);

        ImGui::SameLine();
        DrawLayersMenu();   // VDP layer visibility (formerly the Layer Controls panel)

        ImGui::SameLine();
        if (state.paused)
        {
            if (IconButton("##resume", Ico::Play, "Resume",
                           !TopBarCommandEnabled(TopBarCommandType::TogglePause, state)))
                commands.emplace_back(TopBarCommandType::TogglePause);
        }
        else if (IconButton("##pause", Ico::Pause, "Pause",
                            !TopBarCommandEnabled(TopBarCommandType::TogglePause, state)))
            commands.emplace_back(TopBarCommandType::TogglePause);
        ImGui::SameLine();
        if (IconButton("##step", Ico::Step, "Step one frame",
                       !TopBarCommandEnabled(TopBarCommandType::StepFrame, state)))
            commands.emplace_back(TopBarCommandType::StepFrame);

#ifdef SE_ENABLE_LIVE
        ImGui::SameLine();
        DrawStateMenu(state, commands);   // save/load the emulator's state to numbered slots
#endif

        ImGui::SameLine();
        ImGui::BeginDisabled(!TopBarCommandEnabled(TopBarCommandType::DumpMemory, state));
        if (ImGui::Button("Dump Memory")) commands.emplace_back(TopBarCommandType::DumpMemory);
        ImGui::SetItemTooltip("Save the current memory and registers to a .sedump file");
        ImGui::EndDisabled();

        ImGui::SameLine();
        DrawDumpTexturesMenu(state, commands);

        ImGui::SameLine();
        ImGui::BeginDisabled(!TopBarCommandEnabled(TopBarCommandType::DumpSh2, state));
        if (ImGui::Button("Dump SH-2")) commands.emplace_back(TopBarCommandType::DumpSh2);
        ImGui::SetItemTooltip("Write the SH-2 disassembly to a text file");
        ImGui::EndDisabled();

        ImGui::SameLine();
        if (ImGui::Button(ImGui::GetWindowWidth() < 1500.0f ? "Data Directory" : "Set Data Directory"))
            commands.emplace_back(TopBarCommandType::SetDataDirectory);
        ImGui::SetItemTooltip("%s", mDataDir.empty() ? "No game data directory is set" : mDataDir.c_str());

#ifdef SE_ENABLE_LIVE
        ImGui::SameLine();
        DrawPatchMenu(commands);   // locate memory edits in game files + apply them to disc
#endif

        ImGui::SameLine();
        DrawWindowsMenu(commands);

#ifndef SE_NO_DEMO_MENU
        ImGui::SameLine();
        DrawDemoMenu();   // feature-tour playback (drives panels for a screen recording)
#endif
        const bool compact = ImGui::GetWindowWidth() < 1450.0f;
        if (compact)
        {
            ImGui::SameLine();
            if (ImGui::Button("More")) ImGui::OpenPopup("##more_menu");
            if (ImGui::BeginPopup("##more_menu"))
            {
                ImGui::MenuItem("Bookmarks", nullptr, false, false);
                ImGui::MenuItem("Compare", nullptr, false, false);
                if (ImGui::MenuItem("Screenshot", "F12")) commands.emplace_back(TopBarCommandType::TakeScreenshot);
                ImGui::Separator();
                if (ImGui::BeginMenu("Settings"))
                {
                    if (ImGui::BeginMenu("Appearance"))
                    {
                        if (ImGui::MenuItem("Light", nullptr, mTheme.Mode() == ThemeMode::Light))
                            DispatchNativeMenuAction(NativeMenuAction(MenuCommand::ThemeLight), commands);
                        if (ImGui::MenuItem("Dark", nullptr, mTheme.Mode() == ThemeMode::Dark))
                            DispatchNativeMenuAction(NativeMenuAction(MenuCommand::ThemeDark), commands);
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Diff...")) commands.emplace_back(TopBarCommandType::OpenDiffSettings);
                    ImGui::SetItemTooltip("Choose the program Compare Memory opens the two marked frames in");
                    if (ImGui::MenuItem("Emulator Paths...")) commands.emplace_back(TopBarCommandType::OpenLaunchSettings);
                    if (ImGui::MenuItem("Input Settings..."))
                        commands.emplace_back(TopBarCommandType::ShowWindow, std::string(kControllerPanel));
                    ImGui::Separator();
                    if (ImGui::MenuItem("Tooltips", nullptr, mShowTooltips))
                    { mShowTooltips = !mShowTooltips; mSettingsDirty = true; }
                    ImGui::SetItemTooltip("Show a short hover explanation on field, register, and column labels");
                    if (ImGui::MenuItem("Rewind (save a state every frame)", nullptr, mRewindEnabled))
                    { mRewindEnabled = !mRewindEnabled; mSettingsDirty = true; }
                    ImGui::SetItemTooltip("%s", kRewindHelp);
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Help"))
                {
                    if (ImGui::MenuItem("Help")) commands.emplace_back(TopBarCommandType::OpenHelp);
                    // The guides have their own submenu: one entry per web page made Help a long list.
                    if (ImGui::BeginMenu("Guides"))
                    {
                        if (ImGui::MenuItem("Hardware Guides (web)...")) commands.emplace_back(TopBarCommandType::OpenGuides);
                        for (int g = 0; g < kPanelGuideCount; ++g)
                            if (ImGui::MenuItem((std::string(PanelGuideList()[g].label) + "...").c_str()))
                                commands.emplace_back(TopBarCommandType::OpenPanelReference, g);
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Check for Updates...")) commands.emplace_back(TopBarCommandType::CheckForUpdates);
                    if (ImGui::MenuItem("About")) commands.emplace_back(TopBarCommandType::OpenAbout);
                    ImGui::EndMenu();
                }
                ImGui::EndPopup();
            }
        }
        else
        {
            ImGui::SameLine();
            ImGui::BeginDisabled(true);
            ImGui::Button("Bookmarks"); ImGui::SameLine(); ImGui::Button("Compare");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Screenshot")) commands.emplace_back(TopBarCommandType::TakeScreenshot);
            ImGui::SetItemTooltip("Save the current VDP output as a BMP image");
            ImGui::SameLine();
            if (ImGui::Button("Settings")) ImGui::OpenPopup("##settings_menu");
            if (ImGui::BeginPopup("##settings_menu"))
            {
                if (ImGui::BeginMenu("Appearance"))
                    {
                        if (ImGui::MenuItem("Light", nullptr, mTheme.Mode() == ThemeMode::Light))
                            DispatchNativeMenuAction(NativeMenuAction(MenuCommand::ThemeLight), commands);
                        if (ImGui::MenuItem("Dark", nullptr, mTheme.Mode() == ThemeMode::Dark))
                            DispatchNativeMenuAction(NativeMenuAction(MenuCommand::ThemeDark), commands);
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Diff...")) commands.emplace_back(TopBarCommandType::OpenDiffSettings);
                ImGui::SetItemTooltip("Choose the program Compare Memory opens the two marked frames in");
                if (ImGui::MenuItem("Emulator Paths...")) commands.emplace_back(TopBarCommandType::OpenLaunchSettings);
                if (ImGui::MenuItem("Input Settings..."))
                    commands.emplace_back(TopBarCommandType::ShowWindow, std::string(kControllerPanel));
                ImGui::Separator();
                if (ImGui::MenuItem("Tooltips", nullptr, mShowTooltips))
                { mShowTooltips = !mShowTooltips; mSettingsDirty = true; }
                ImGui::SetItemTooltip("Show a short hover explanation on field, register, and column labels");
                if (ImGui::MenuItem("Rewind (save a state every frame)", nullptr, mRewindEnabled))
                { mRewindEnabled = !mRewindEnabled; mSettingsDirty = true; }
                ImGui::SetItemTooltip("%s", kRewindHelp);
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Help")) ImGui::OpenPopup("##help_menu");
            if (ImGui::BeginPopup("##help_menu"))
            {
                if (ImGui::MenuItem("Help")) commands.emplace_back(TopBarCommandType::OpenHelp);
                if (ImGui::BeginMenu("Guides"))
                {
                    if (ImGui::MenuItem("Hardware Guides (web)...")) commands.emplace_back(TopBarCommandType::OpenGuides);
                    for (int g = 0; g < kPanelGuideCount; ++g)
                        if (ImGui::MenuItem((std::string(PanelGuideList()[g].label) + "...").c_str()))
                            commands.emplace_back(TopBarCommandType::OpenPanelReference, g);
                    ImGui::EndMenu();
                }
                ImGui::MenuItem("Check for Updates...", nullptr, false, false);
                if (ImGui::MenuItem("About")) commands.emplace_back(TopBarCommandType::OpenAbout);
                ImGui::EndPopup();
            }
        }

        char info[128];
        if (mbLiveSource)
            std::snprintf(info, sizeof(info), "UI FPS %.1f | VDP1: %zu | Live connected",
                          ImGui::GetIO().Framerate, se_sprite_count(mContext));
        else if (mbHasData)
            std::snprintf(info, sizeof(info), "UI FPS %.1f | VDP1: %zu | Static dump",
                          ImGui::GetIO().Framerate, se_sprite_count(mContext));
        else
            info[0] = '\0';
        const float infoWidth = ImGui::CalcTextSize(info).x;
        const float infoX = ImGui::GetWindowWidth() - infoWidth - 12.0f;
        if (info[0] && ImGui::GetCursorPosX() + 20.0f < infoX)
        {
            ImGui::SameLine(infoX);
            ImGui::TextColored(mbLiveSource ? ui::Color(ImVec4(0.31f, 0.78f, 0.47f, 1.0f), ImVec4(0.086f,0.459f,0.235f,1.0f))
                                            : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", info);
            ImGui::SetItemTooltip("How often this window redraws. It is not the game's frame rate: the Profiler's\n"
                                  "Frame tab shows Game FPS and Emulation Speed.");
        }
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Feature-tour Demo Mode. A .sedemo script is a sequence of beats that drive the real UI
// (show/solo/focus panels, select a command, toggle layers) so a feature walkthrough can be
// screen-recorded hands-light. Narration is read separately from the generated script; the
// tour draws nothing on screen except an opt-in operator HUD.
// ---------------------------------------------------------------------------

// Toolbar dropdown. Reads player state directly; actions that need the platform handle (load
// a script, start/step — which applies a beat) only set a request flag drained by UpdateDemo.
void App::DrawDemoMenu()
{
    if (ImGui::Button("Demo")) ImGui::OpenPopup("##demo_menu");
    ImGui::SetItemTooltip("Play a scripted feature tour that drives the panels for a recording");
    if (ImGui::BeginPopup("##demo_menu"))
    {
        if (mDemo.Loaded())
            ImGui::Text("%s  (%d beats)", mDemoScriptName.c_str(), mDemo.Count());
        else
            ImGui::TextDisabled("No demo script loaded");
        ImGui::Separator();

        const bool playing = mDemo.Playing();
        if (ImGui::MenuItem(playing ? "Stop" : "Play", "F7", false, mDemo.Loaded()))
            mDemoReqToggle = true;
        if (ImGui::MenuItem("Next beat", "F8", false, playing)) mDemoReqNext = true;
        if (ImGui::MenuItem("Previous beat", "Shift+F8", false, playing)) mDemoReqPrev = true;

        bool autoPlay = mDemo.Auto();
        if (ImGui::MenuItem("Auto-advance (timed)", nullptr, &autoPlay)) mDemo.SetAuto(autoPlay);
        ImGui::SetItemTooltip("On: advance by each beat's hold time. Off: advance on F8 "
                              "(best for live narration).");
        ImGui::Separator();

        if (ImGui::MenuItem("Load demo script...")) mDemoReqLoad = true;
        ImGui::MenuItem("Operator overlay", nullptr, &mDemoOverlay);
        ImGui::MenuItem("Overlay shows narration", nullptr, &mDemoShowNote);
        ImGui::SetItemTooltip("Teleprompter — leave off for a clean recording (no on-screen text)");
        if (!mDemoStatus.empty())
        {
            ImGui::Separator();
            ImGui::TextDisabled("%s", mDemoStatus.c_str());
        }
        ImGui::EndPopup();
    }
}

bool App::SetPanelVisible(const std::string& key, bool visible)
{
    for (const PanelInfo& info : PanelList())
        if (key == info.key) { mPanels.*(info.flag) = visible; return true; }
    return false;
}

bool App::SetRenderLayer(const std::string& name, bool on)
{
    const uint8_t v = on ? 1u : 0u;
    if (name == "vdp1" || name == "sprites")  { mRenderOpts.show_vdp1_sprites = v; return true; }
    if (name == "wireframe")                   { mRenderOpts.show_wireframe = v; return true; }
    if (name == "bounds" || name == "bbox")    { mRenderOpts.show_bounding_boxes = v; return true; }
    if (name == "objnums" || name == "objnum") { mRenderOpts.show_object_numbers = v; return true; }
    if (name == "nbg0") { mRenderOpts.show_layer[SE_LAYER_NBG0] = v; return true; }
    if (name == "nbg1") { mRenderOpts.show_layer[SE_LAYER_NBG1] = v; return true; }
    if (name == "nbg2") { mRenderOpts.show_layer[SE_LAYER_NBG2] = v; return true; }
    if (name == "nbg3") { mRenderOpts.show_layer[SE_LAYER_NBG3] = v; return true; }
    if (name == "rbg0") { mRenderOpts.show_layer[SE_LAYER_RBG0] = v; return true; }
    if (name == "window")    { mRenderOpts.show_window = v; return true; }
    if (name == "colorcalc") { mRenderOpts.show_color_calculation = v; return true; }
    if (name == "shadow")    { mRenderOpts.show_shadow_highlight = v; return true; }
    return false;
}

void App::LoadDemoScript(const std::string& path, IPlatform& platform)
{
    (void)platform;
    std::ifstream f(se::NativePath(path).c_str(), std::ios::binary);
    if (!f)
    {
        mDemoStatus = "Could not open " + path;
        mLog.Warn("Demo: " + mDemoStatus);
        return;
    }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    DemoScript script = DemoParseText(text);
    if (!script.ok)
    {
        mDemoStatus = "Parse error: " + script.error;
        mLog.Warn("Demo: " + mDemoStatus);
        return;
    }
    const int beats = static_cast<int>(script.beats.size());
    mDemo.Load(std::move(script));
    const size_t slash = path.find_last_of("/\\");
    mDemoScriptName = (slash == std::string::npos) ? path : path.substr(slash + 1);
    mDemoStatus = "Loaded " + std::to_string(beats) + " beats";
    mLog.Info("Demo: loaded " + mDemoScriptName + " (" + std::to_string(beats) + " beats)");
}

// Once per frame: drain the menu/hotkey requests, tick the auto timer, and apply the current
// beat exactly once when it changes.
void App::UpdateDemo(IPlatform& platform)
{
    if (mDemoReqLoad)
    {
        mDemoReqLoad = false;
        std::string path;
        if (platform.OpenFileDialogFiltered(path, "Demo script (*.sedemo)", "sedemo"))
            LoadDemoScript(path, platform);
    }
    if (mDemoReqToggle)
    {
        mDemoReqToggle = false;
        if (mDemo.Playing())
        {
            mDemo.Stop();
        }
        else
        {
            // Panel visibility is persisted, so remember it before the tour rearranges it.
            mDemoSavedPanels = mPanels;
            mDemoPanelsSaved = true;
            mDemo.Start();
        }
    }
    if (mDemoReqNext) { mDemoReqNext = false; mDemo.Next(); }
    if (mDemoReqPrev) { mDemoReqPrev = false; mDemo.Prev(); }

    mDemo.Tick(ImGui::GetIO().DeltaTime);
    if (mDemo.ConsumeDirty())
        if (const DemoBeat* beat = mDemo.Current())
            ApplyDemoBeat(*beat, platform);

    // However playback ended -- F7, stepping past the last beat, or an auto run finishing --
    // put the user's own panel layout back, so a tour never persists its own.
    if (mDemoPanelsSaved && !mDemo.Playing())
    {
        mPanels = mDemoSavedPanels;
        mDemoPanelsSaved = false;
    }
}

// Translate one beat's actions into real UI state. The only impure part of the engine.
void App::ApplyDemoBeat(const DemoBeat& beat, IPlatform& platform)
{
    // A panel a beat reveals has not been submitted to ImGui yet, so focusing it now would
    // silently miss. Remember the window and focus it at the end of the frame instead.
    auto focusPanel = [this](const std::string& key)
    {
        for (const PanelInfo& info : PanelList())
            if (key == info.key) { mDemoPendingFocus = info.label; return; }
    };
    auto parseOnOff = [](const std::string& v, bool& out)
    {
        if (v == "on"  || v == "1" || v == "true"  || v == "yes") { out = true;  return true; }
        if (v == "off" || v == "0" || v == "false" || v == "no")  { out = false; return true; }
        return false;
    };
    auto warn = [this, &beat](const std::string& msg)
    {
        mLog.Warn("Demo beat '" + beat.id + "': " + msg);
    };

    for (const DemoAction& a : beat.actions)
    {
        switch (a.verb)
        {
        case DemoVerb::Show:
            if (!a.args.empty() && !SetPanelVisible(a.args[0], true))
                warn("unknown panel key '" + a.args[0] + "'");
            break;
        case DemoVerb::Hide:
            if (!a.args.empty() && !SetPanelVisible(a.args[0], false))
                warn("unknown panel key '" + a.args[0] + "'");
            break;
        case DemoVerb::Solo:
            // Hide every panel, then reveal exactly the listed ones (and focus the first).
            // A typo here would otherwise record a blank dockspace, so it is reported.
            for (const PanelInfo& info : PanelList()) mPanels.*(info.flag) = false;
            for (const std::string& key : a.args)
                if (!SetPanelVisible(key, true)) warn("unknown panel key '" + key + "'");
            if (!a.args.empty()) focusPanel(a.args[0]);
            break;
        case DemoVerb::Focus:
            if (!a.args.empty())
            {
                if (!SetPanelVisible(a.args[0], true)) warn("unknown panel key '" + a.args[0] + "'");
                else                                   focusPanel(a.args[0]);
            }
            break;
        case DemoVerb::Select:
            if (!a.args.empty())
            {
                const std::string& n = a.args[0];
                if (n.empty() || n.find_first_not_of("0123456789") != std::string::npos)
                    warn("'select' expects a number, got '" + n + "'");
                else if (mbHasData)
                {
                    SelectCommand(std::atoi(n.c_str()), false);
                    RevealSelectionInTables();
                }
            }
            break;
        case DemoVerb::Layer:
            if (!a.args.empty())
            {
                bool on = true;
                if (a.args.size() >= 2 && !parseOnOff(a.args[1], on))
                    warn("'layer " + a.args[0] + "' expects on/off, got '" + a.args[1] + "'");
                else if (!SetRenderLayer(a.args[0], on))
                    warn("unknown layer '" + a.args[0] + "'");
            }
            break;
        case DemoVerb::Load:
            if (!a.args.empty() && !OpenSavestate(a.args[0].c_str()))
                warn("could not load '" + a.args[0] + "'");
            break;
        case DemoVerb::Command:
            // A deliberately small, safe whitelist -- nothing that launches a process or writes
            // a disc, so an unattended auto-play can't do anything surprising. Each goes through
            // the same enablement policy the toolbar uses, so a command that can't run on this
            // source is skipped rather than leaving the UI in a state it can't get out of (a
            // failed se_frame_pause would otherwise strand mbPaused = true).
            if (!a.args.empty())
            {
                const std::string& c = a.args[0];
                const TopBarViewModel vm = BuildTopBarViewModel();
                const bool canToggle = TopBarCommandEnabled(TopBarCommandType::TogglePause, vm);
                if (c == "pause" || c == "resume")
                {
                    const bool want = (c == "pause");
                    if (mbPaused == want)      { /* already in the requested state */ }
                    else if (!canToggle)       warn("'" + c + "' needs a source with frame control");
                    else ExecuteTopBarCommand(TopBarCommand(TopBarCommandType::TogglePause), platform);
                }
                else if (c == "step")
                {
                    if (!TopBarCommandEnabled(TopBarCommandType::StepFrame, vm))
                        warn("'step' needs a source with frame control");
                    else ExecuteTopBarCommand(TopBarCommand(TopBarCommandType::StepFrame), platform);
                }
                else if (c == "screenshot")
                    ExecuteTopBarCommand(TopBarCommand(TopBarCommandType::TakeScreenshot), platform);
                else
                    warn("unknown command '" + c + "'");
            }
            break;
        case DemoVerb::Unknown:
            break;   // forward-compatible: a newer script's verb is simply ignored
        }
    }
}

// Small operator HUD, top-left, click-through. Only while a demo is playing; hidden for a
// clean take via the Demo menu. Shows the narration note only when the operator opts in.
void App::DrawDemoOverlay()
{
    if (!mDemo.Playing() || !mDemoOverlay) return;
    const DemoBeat* beat = mDemo.Current();
    if (!beat) return;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 16.0f, vp->WorkPos.y + 56.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.80f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##demo_overlay", nullptr, flags))
    {
        ImGui::TextColored(ui::Color(ImVec4(0.98f, 0.74f, 0.25f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "DEMO  %d/%d  %s",
                           mDemo.Index() + 1, mDemo.Count(), beat->id.c_str());
        if (mDemo.Auto())
            ImGui::Text("auto  %.0f/%.0fs", mDemo.Elapsed(), mDemo.CurrentHold());
        else
            ImGui::TextDisabled("manual  -  F8 next  -  F7 stop");
        if (mDemoShowNote && !beat->note.empty())
        {
            ImGui::Separator();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 460.0f);
            ImGui::TextUnformatted(beat->note.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::End();
}

#ifdef SE_ENABLE_LIVE
// "State" — the toolbar's save-state menu: ten numbered slots, each showing the frame it
// holds and when it was written. Save captures the emulator's own savestate (the one it
// already streams for rewind); Load hands it back through the same LST path rewind uses.
void App::DrawStateMenu(const TopBarViewModel& state, std::vector<TopBarCommand>& commands)
{
    const bool enabled = TopBarCommandEnabled(TopBarCommandType::SaveState, state);
    if (ImGui::Button("State")) { RefreshSlotCache(); ImGui::OpenPopup("##state_menu"); }
    ImGui::SetItemTooltip("%s", enabled
        ? "Save and load emulator save states"
        : (state.connected
            ? "Waiting for the emulator's first save state (a few seconds after connecting)"
            : "Connect to an emulator to use save states"));
    if (!ImGui::BeginPopup("##state_menu")) return;

    const std::string& rom = mLauncher.Rom();
    if (rom.empty())
    {
        ImGui::TextDisabled("No game selected.");
        ImGui::EndPopup();
        return;
    }
    if (!enabled)
    {
        ImGui::TextDisabled("%s", state.connected
            ? "No save state received yet."
            : "Not connected to an emulator.");
        ImGui::Separator();
    }

    // Slot rows. Save is gated on having a state; Load additionally needs that slot to
    // exist, so an empty slot reads as empty rather than failing when clicked.
    if (ImGui::BeginMenu("Save State", enabled))
    {
        for (int i = 0; i < SavestateSlots::kSlotCount; ++i)
        {
            char label[64];
            std::snprintf(label, sizeof(label), "Slot %d%s", i,
                          mSlotLabel[i].empty() ? "  (empty)" : "");
            if (ImGui::MenuItem(label))
                commands.emplace_back(TopBarCommandType::SaveState, i);
            if (!mSlotLabel[i].empty())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("  %s", mSlotLabel[i].c_str());
            }
        }
        ImGui::EndMenu();
    }
    // The emulator's own slots, written by the emulator -- the ones its save-state hotkeys use, so
    // a state saved here also loads from inside the emulator and survives without Saturn Explorer.
    if (ImGui::BeginMenu("Save to Emulator Slot",
                         TopBarCommandEnabled(TopBarCommandType::SaveEmulatorState, state)))
    {
        for (uint32_t i = 0; i < mEmuSlotCount; ++i)
        {
            char label[64];
            std::snprintf(label, sizeof(label), "Slot %u%s", i, mEmuSlotPresent[i] ? "" : "  (empty)");
            if (ImGui::MenuItem(label))
                commands.emplace_back(TopBarCommandType::SaveEmulatorState, static_cast<int>(i));
            if (mEmuSlotPresent[i])
            {
                ImGui::SameLine();
                ImGui::TextDisabled("  %s", FormatLocalTime(mEmuSlotMtime[i]).c_str());
            }
        }
        ImGui::EndMenu();
    }
    // Load offers the emulator's own slots too, so it opens even when Saturn Explorer has
    // no state of its own to save.
    if (ImGui::BeginMenu("Load State", TopBarCommandEnabled(TopBarCommandType::LoadState, state) ||
                                       state.hasEmulatorStates))
    {
        ImGui::TextDisabled("Saturn Explorer");
        bool any = false;
        for (int i = 0; i < SavestateSlots::kSlotCount; ++i)
        {
            if (mSlotLabel[i].empty()) continue;
            any = true;
            char label[64];
            std::snprintf(label, sizeof(label), "Slot %d", i);
            if (ImGui::MenuItem(label))
                commands.emplace_back(TopBarCommandType::LoadState, i);
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", mSlotLabel[i].c_str());
        }
        if (!any) ImGui::TextDisabled("No saved states for this game.");

        // The emulator's own slots -- the ones its save-state hotkeys use. Kept in a
        // separate group because they behave differently: the emulator performs the load,
        // so Saturn Explorer does not learn the frame and has to drop its recorded history.
        if (state.hasEmulatorStates)
        {
            ImGui::Separator();
            ImGui::TextDisabled("Emulator");
            bool anyEmu = false;
            for (uint32_t i = 0; i < mEmuSlotCount; ++i)
            {
                if (!mEmuSlotPresent[i]) continue;
                anyEmu = true;
                char label[64];
                std::snprintf(label, sizeof(label), "Slot %u", i);
                if (ImGui::MenuItem(label))
                    commands.emplace_back(TopBarCommandType::LoadEmulatorState,
                                          static_cast<int>(i));
                ImGui::SameLine();
                ImGui::TextDisabled("  %s", FormatLocalTime(mEmuSlotMtime[i]).c_str());
            }
            if (!anyEmu) ImGui::TextDisabled("None saved in the emulator.");
            ImGui::TextDisabled("Loaded by the emulator; clears recorded history.");
        }
        ImGui::EndMenu();
    }

    if (!mStateStatus.empty())
    {
        ImGui::Separator();
        ImGui::TextDisabled("%s", mStateStatus.c_str());
    }
    ImGui::EndPopup();
}

void App::DoSaveState(int slot)
{
    std::string error;
    if (mStateSlots.SaveToSlot(mLauncher.Rom(), slot, error))
    {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "Saved to slot %d.", slot);
        mStateStatus = msg;
        mLog.Info(mStateStatus, static_cast<uint32_t>(se_frame_number(mContext)));
        RefreshSlotCache();   // the slot just gained (or replaced) a state
    }
    else
    {
        mStateStatus = error;
        mLog.Error("Save state failed: " + error, static_cast<uint32_t>(se_frame_number(mContext)));
    }
}

void App::DoLoadState(int slot)
{
    if (!LiveHas(SE_LIVE_CAP_FRAME_GATE) || !LiveHas(SE_LIVE_CAP_STATE_REWIND))
    {
        mStateStatus = "This emulator build cannot load a state (it needs the frame gate and the rewind hooks).";
        mLog.Error(mStateStatus);
        return;
    }
    se_context* const ctl = ControlContext();
    std::vector<uint8_t> image;
    uint64_t frame = 0;
    std::string error;
    if (!SavestateSlots::LoadFromSlot(mLauncher.Rom(), slot, image, frame, error))
    {
        mStateStatus = error;
        mLog.Error("Load state failed: " + error, static_cast<uint32_t>(se_frame_number(mContext)));
        return;
    }
    // No edits ride along: a slot is a point in time on its own, not a scrubbed frame the user
    // has been poking at, and the emulator applies whatever blob it is given on top of the
    // restored state -- the staged pokes belong to a different frame's rewind. Anything
    // recorded after this moment is a future that never happened now, so the ring and the slot
    // tracker both start over from the next block.
    const RestoreBaseline before = SampleRestoreBaseline();
    if (se_load_state(ctl, frame, image.data(), image.size(), nullptr, 0) != SE_OK)
    {
        mStateStatus = "The emulator refused the save state.";
        mLog.Error("Load state failed: the emulator refused it.", static_cast<uint32_t>(se_frame_number(mContext)));
        return;
    }
    DropRecordedHistory();
    BeginRestoreWait(before);
    char msg[96];
    std::snprintf(msg, sizeof(msg), "Loaded slot %d (frame %llu).", slot,
                  static_cast<unsigned long long>(frame));
    mStateStatus = msg;
    mLog.Info(mStateStatus, static_cast<uint32_t>(frame));
}

// The driver reconnects on its own, so the emulator on the other end of a live source can
// be replaced without the context ever being torn down: stop Mednafen, launch another game
// from the Session menu, and the socket comes back on the same endpoint. Nothing in the
// protocol identifies the process, so without this the old run's recorded frames stay in
// the ring and pausing scrubs straight back into the game that is no longer running.
//
// Deliberately does not touch mContext or mDataSource. The driver's reconnect is working
// correctly and re-opening the source would undo it; what is stale is everything SE
// derived from the run that ended.
void App::AdoptNewEmulatorInstance()
{
#ifdef SE_ENABLE_LIVE
    // The session of the DISPLAY, i.e. of the last capture -- not the connection's current one.
    // The two differ while a reconnect has completed and this thread has not yet captured the
    // new emulator; adopting by the connection's number could run before the capture it has to
    // match, leaving a frame in which the data on screen is from a session the pending edits and
    // history were not reset for. Called after the capture, so what is adopted is what is shown.
    const uint32_t generation = se_live_captured_generation(&mDataSource);
    if (generation == mLiveConnGeneration) { return; }
    const bool firstAttach = mLiveConnGeneration == 0;
    mLiveConnGeneration = generation;
    if (firstAttach) { return; }   // the connection this source was opened for

    ResetCompareSession();   // the old run's snapshots are not comparable with this one's
    DropRecordedHistory();   // the ring, the slot tracker and any scrubbed-frame edits
    mProfiler.Clear();       // a different emulator process: its frame counts start over
    mRawPcFolder.Clear();
    mPoolTracker.Reset();    // and its RAM is not the previous run's: nothing compares across the switch
    mPoolSampleCountdown = 0;
    mRestoreOutstanding = 0; // its counters start over; a wait on the old run can never resolve
    mBlockEpochFloor = 0;
    mRestoreTimedOut = mRestoreUnconfirmable = false;   // a new process: the load is moot
    if (mScrubContext)
    {
        se_destroy(mScrubContext);   // holds a decompressed frame of the previous run
        mScrubContext = nullptr;
    }
    mScrubShownIndex = -1;
    mScrubShownFrame = 0;
    mMemBackend.NoteSourceChanged();
    mCallStack.ClearAll();           // a stack through code the new run may not even load
    CallStackCleared();
    mCallStackDirty = true;
    mSelectedCommand = -1;           // indexes into the old frame's VDP1 command list
    mSelection.clear();
    mCramPaletteCount = 0;
    mNavigateToCramPalette = false;
    mStepHalt.ResetForNewEmulator();  // no halt is in flight on a process that just started,
                                     // and it holds none of our breakpoints

    mbPaused = false;                // a freshly launched emulator is free-running
    // Breakpoints live in the emulator, and this one has none: force a full re-sync rather
    // than leave the user's set showing in the gutter while nothing is armed.
    mLastBpGeneration = mBreakpoints.Generation() - 1;
    ResetSessionDebugState();        // its tracepoints are not installed, its counts start at
                                     // nothing, and the old game's search/access rows are void
    mSeekSupported = mRewindEnabled && se_live_server_version(&mDataSource) >= 16u &&
                     LiveHas(SE_LIVE_CAP_FRAME_GATE) && LiveHas(SE_LIVE_CAP_STATE_REWIND);
    mLog.Info("The emulator was replaced — cleared the recorded history from the previous "
              "session.");
#endif
}

// The ring is emptied: markers keep their snapshots but can no longer be found by frame number.
// The emulator has jumped to a state we did not record our way to (DropRecordedHistory below): the
// recorded frames, the keyframe the next delta would diff against and every frame's edits describe a
// timeline that no longer exists. The scrub-rewind path does NOT use it -- it restores a frame that IS
// in the ring, so it truncates the future (and that future's edits) instead of dropping the past.
void App::ClearRecordedFrames()
{
    mRecorder.Clear();
    ClearAllEdits();   // the recording is cleared: its frames' edits go with it
#if SE_ENABLE_DECOMPILER
    ++mScrubTimeline;   // frame numbers may be reused by whatever is recorded next
#endif
    mCompare.ReplaceTimeline();
}

void App::DropRecordedHistory()
{
    ClearRecordedFrames();
    mStateSlots.Reset();
    mScrubShownIndex = -1;   // the frame on screen is gone; frame numbers may come back as different frames
    mScrubShownFrame = 0;
    mScrubShownTimeline = 0;
    mCallStackDirty = true;   // the registers it was built from are about to be replaced
    mbScrubbing = false;
    mScrubIndex = -1;
    mScrubTargetFrame = 0;   // a navigation to a frame of the history that was just dropped
    mbPaused = false;
    VoidEditTarget();
}

void App::VoidEditTarget()
{
    mMemBackend.NoteSourceChanged();   // Memory panel / command boxes drop what they hold
    mMemBackend.SetReadOnly(true, "The emulator was replaced; the view is being brought up to date.");   // and nothing commits to the context still on screen
}

App::RestoreBaseline App::SampleRestoreBaseline() const
{
    RestoreBaseline b;
    b.signal = se_live_restore_state(&mDataSource, &b.done, &b.failed) != 0;
    return b;
}

void App::BeginRestoreWait(const RestoreBaseline& before)
{
    VoidEditTarget();
    mCallStackDirty = true;   // a state is being loaded; whatever was built is the old game's
    if (!before.signal)
    {
        // An emulator older than protocol v19 reports nothing back, so there is no way to know
        // when (or whether) the load lands. Guessing from elapsed time would let an edit hit the
        // old data, so editing stays off until the connection is replaced -- said plainly.
        mRestoreUnconfirmable = true;
        mLog.Warn("This emulator build cannot confirm a state load, so editing is turned off "
                  "until it is restarted with a current build or the connection is re-established.");
        return;
    }
    if (mRestoreOutstanding == 0)
    {
        mRestoreBaseDone = before.done;
        mRestoreBaseFailed = before.failed;
        mRestoreWaitSeconds = 0.0f;
        mRestoreTimedOut = false;
    }
    ++mRestoreOutstanding;
    // Blocks the emulator stamped before this load belong to the timeline it abandons. Its count of
    // settled loads will be the batch's base plus every load submitted since, this one included --
    // counted from the base, not from the latest sample, which already includes the loads of the
    // batch that have settled while others are still outstanding. (Only against a server that
    // stamps its blocks; an older one sends 0 there, which any floor would reject, so for it stale
    // blocks go unfiltered as they always did.)
    if (EmulatorStampsStates())
        mBlockEpochFloor = std::max(mBlockEpochFloor,
                                    (mRestoreBaseDone + mRestoreBaseFailed +
                                     static_cast<uint32_t>(mRestoreOutstanding)) & 0xFFFFFFu);
}

// A poke to a running emulator is queued and applied later on the emulator's own thread, and the
// reply to it says nothing about whether it took -- the view already shows the edit. Two counters do
// say: the emulator counts the pokes it had no writer for or no room to hold, and the driver counts
// the ones it accepted and never delivered (a dropped connection, a server too old for the verb, a
// failed send). Either way the view now shows a byte the emulator does not have.
void App::ReconcilePokes()
{
    uint32_t applied = 0, dropped = 0, lost = 0, unconfirmed = 0, caps = 0;
    se_live_poke_info(&mDataSource, &applied, &dropped, &lost, &unconfirmed, &caps);
    mVdpPokeSupported = (caps & SE_LIVE_CAP_VDP_POKE) != 0;
    mLiveCaps = caps;
    if (se_live_server_version(&mDataSource) >= SE_LIVE_MINVER_CAPS && caps != mLiveCapsLogged)
    {
        mLiveCapsLogged = caps;
        std::string missing;
        auto note = [&](uint32_t bit, const char* what) { if (!(caps & bit)) missing += std::string("\n  - ") + what; };
        note(SE_LIVE_CAP_FRAME_GATE, "pause, frame step and state loads (apply.py --with-pause)");
        note(SE_LIVE_CAP_STATE_REWIND, "rewind, Play From Here and save states (-DSE_MDFN_REWIND=1)");
        note(SE_LIVE_CAP_EXEC_BP, "execution breakpoints (Mednafen built with --disable-debugger)");
        note(SE_LIVE_CAP_MEM_WATCH, "memory watchpoints");
        note(SE_LIVE_CAP_INSN_STEP, "instruction stepping");
        note(SE_LIVE_CAP_TRACEPOINTS, "tracepoints");
        if (!missing.empty()) mLog.Warn("This emulator build does not support:" + missing);
    }
    mRecorder.SetVdpBusEditsAccepted(mVdpPokeSupported);
    // Both counters belong to something that can start over: the emulator's to one run of it, the
    // driver's to the source. A smaller value than the one reported is a new baseline, not a debt.
    if (dropped < mPokeDroppedSeen) mPokeDroppedSeen = dropped;
    if (lost < mPokeLostSeen) mPokeLostSeen = lost;
    if (unconfirmed < mPokeUnconfirmedSeen) mPokeUnconfirmedSeen = unconfirmed;
    const uint32_t refused = dropped - mPokeDroppedSeen;
    const uint32_t undelivered = lost - mPokeLostSeen;
    const uint32_t uncertain = unconfirmed - mPokeUnconfirmedSeen;
    mPokeDroppedSeen = dropped;
    mPokeLostSeen = lost;
    mPokeUnconfirmedSeen = unconfirmed;
    const std::string what = DescribePokeLoss(refused, undelivered, uncertain);
    if (what.empty()) return;
    mOperationStatus = what;
    mOperationError = true;
    mLog.Error(what);
}

void App::ResolveRestoreWait(uint32_t done, uint32_t failed)
{
    const uint32_t applied = done - mRestoreBaseDone;
    const uint32_t refused = failed - mRestoreBaseFailed;
    if (applied + refused < static_cast<uint32_t>(mRestoreOutstanding)) return;   // still pending
    if (refused)
        mLog.Error("The emulator could not apply the state load; its state is unchanged.");
    mRestoreOutstanding = 0;
    // Hardware events keep the frame they happened on, and a restore moves the frame counter, so the
    // log would otherwise appear to run backwards. One row marks the discontinuity. Only a slot load
    // is detectable here; a rewind seek does not pass through this wait, so it adds no row.
    if (applied > 0 && mLog.HwRequestMask() != 0)
        mLog.Info("State restored; hardware event frame numbers continue from " +
                  std::to_string(static_cast<unsigned long long>(se_frame_number(mContext))));
    if (mRestoreTimedOut)
    {
        mRestoreTimedOut = false;
        mLog.Info("The emulator has now confirmed the state load; editing is available again.");
    }
    mMemBackend.NoteSourceChanged();   // edits begun against the pre-load data are void
    mCallStackDirty = true;            // the stack was built for the state that was replaced
}

// SE's own slots, read from disk. Only the events that can change them call this: the
// native menu bar asks for this view model every frame, but a stat() per slot per frame
// is filesystem traffic nobody reads until a menu actually opens.
void App::RefreshSlotCache()
{
    mSlotCacheRom = mLauncher.Rom();
    for (int i = 0; i < SavestateSlots::kSlotCount; ++i)
    {
        mSlotOccupied[i] = SavestateSlots::SlotExists(mLauncher.Rom(), i);
        mSlotLabel[i] = SavestateSlots::SlotLabel(mLauncher.Rom(), i);
    }
}

void App::RefreshEmulatorSlots()
{
    mEmuSlotCount = se_live_emu_slots(&mDataSource, mEmuSlotPresent, mEmuSlotMtime,
                                      SE_LIVE_EMU_SLOTS);
}

void App::DoLoadEmulatorState(int slot)
{
    if (!LiveHas(SE_LIVE_CAP_FRAME_GATE))
    {
        mStateStatus = "This emulator build has no frame gate (apply.py --with-pause), so it cannot load a slot.";
        mLog.Error(mStateStatus);
        return;
    }
    // The emulator loads its own slot through its own code, so nothing comes back about
    // where it lands -- no frame number, unlike a rewind. Everything recorded is therefore
    // a future that may never have happened: drop it rather than leave a ring that claims
    // frames the emulator is no longer playing.
    const RestoreBaseline before = SampleRestoreBaseline();
    if (se_live_emu_load_slot(&mDataSource, static_cast<uint32_t>(slot)) != 0)
    {
        // Refused (no emulator attached, a stale session, or another load still queued): nothing
        // was asked of the emulator, so there is no outcome to wait for and nothing to drop.
        mStateStatus = "The emulator slot load was not sent.";
        mLog.Error(mStateStatus, static_cast<uint32_t>(se_frame_number(mContext)));
        return;
    }
    DropRecordedHistory();
    BeginRestoreWait(before);
    char msg[96];
    std::snprintf(msg, sizeof(msg), "Asked the emulator to load its slot %d.", slot);
    mStateStatus = msg;
    mLog.Info(mStateStatus, static_cast<uint32_t>(se_frame_number(mContext)));
}

void App::DoSaveEmulatorState(int slot)
{
    // The emulator writes the file itself, at its next frame boundary, and keeps running: nothing
    // is restored, so the recorded history and any pending edits all stay. The slot inventory that
    // rides on every reply shows the new file once it is written.
    const int rc = se_live_emu_save_slot(&mDataSource, static_cast<uint32_t>(slot));
    if (rc != 0)
    {
        mStateStatus = rc == SE_LIVE_EMUSAVE_HALTED
            ? "Cannot save to an emulator slot while halted at a breakpoint: the emulator saves only "
              "between frames. Resume or step to the next frame first."
            : rc == SE_LIVE_EMUSAVE_LOADING
                ? "Cannot save to an emulator slot while a state load is still being applied."
                : "The emulator slot save was not sent.";
        mLog.Error(mStateStatus, static_cast<uint32_t>(se_frame_number(mContext)));
        return;
    }
    char msg[96];
    std::snprintf(msg, sizeof(msg), "Saving emulator slot %d.", slot);
    mStateStatus = msg;
    mLog.Info(mStateStatus, static_cast<uint32_t>(se_frame_number(mContext)));
}
#endif  // SE_ENABLE_LIVE

// "Launch Session" — the nested toolbar menu. One "Launch" button + a down-arrow open
// a popup that shows the current emulator + game, lets the user change either (recent
// ROMs + Browse), and opens Launch Settings. The primary item launches the current
// configuration. Think "choose a debugging environment", not "pick an executable".
void App::DrawSessionMenu(const TopBarViewModel& state, std::vector<TopBarCommand>& commands)
{
    if (ImGui::Button("Session")) ImGui::OpenPopup("##session_menu");
    ImGui::SetItemTooltip("Source, emulator, game, and launch");
    if (!ImGui::BeginPopup("##session_menu")) return;

    // --- Launch ---
    const bool launchEnabled = TopBarCommandEnabled(TopBarCommandType::Launch, state);
    if (ImGui::MenuItem("Launch", "F5", false, launchEnabled))
        commands.emplace_back(TopBarCommandType::Launch);
    if (!launchEnabled)
    {
        const std::string why = LaunchDisabledReason(state);
        if (!why.empty()) ImGui::TextDisabled("%s", why.c_str());
    }

    ImGui::Separator();
    // --- Source (formerly a standalone toolbar button) ---
    if (ImGui::BeginMenu("Source"))
    {
        if (ImGui::BeginMenu("Load Dump...",
                             TopBarCommandEnabled(TopBarCommandType::LoadYabauseState, state)))
        {
            if (ImGui::MenuItem("Yabause Save State...", "Ctrl+O"))
                commands.emplace_back(TopBarCommandType::LoadYabauseState);
            if (ImGui::MenuItem("Mednafen Save State..."))
                commands.emplace_back(TopBarCommandType::LoadMednafenState);
            ImGui::Separator();
            if (ImGui::MenuItem("Raw Memory Dump..."))
                commands.emplace_back(TopBarCommandType::LoadRawDump);
            ImGui::EndMenu();
        }
#ifdef SE_ENABLE_LIVE
        if (ImGui::MenuItem("Connect to Emulator (live)", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::ConnectLive, state)))
            commands.emplace_back(TopBarCommandType::ConnectLive);
        if (ImGui::MenuItem("Disconnect (live)", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::DisconnectLive, state)))
            commands.emplace_back(TopBarCommandType::DisconnectLive);
        ImGui::Separator();
        if (ImGui::BeginMenu("Recording (live)"))
        {
            if (ImGui::MenuItem("Start Recording", nullptr, false,
                                TopBarCommandEnabled(TopBarCommandType::StartRecording, state)))
                commands.emplace_back(TopBarCommandType::StartRecording);
            if (ImGui::MenuItem("Stop Recording", nullptr, false,
                                TopBarCommandEnabled(TopBarCommandType::StopRecording, state)))
                commands.emplace_back(TopBarCommandType::StopRecording);
            const double elapsed = mbRecording ? ImGui::GetTime() - mRecordingStartedAt : 0.0;
            ImGui::TextDisabled("Duration: %02d:%02d:%02d", static_cast<int>(elapsed) / 3600,
                                (static_cast<int>(elapsed) / 60) % 60, static_cast<int>(elapsed) % 60);
            ImGui::TextDisabled("Approx. Size: %.1f MB",
                                static_cast<double>(mRecorder.BytesUsed()) / (1024.0 * 1024.0));
            if (ImGui::MenuItem("Recording Settings..."))
                commands.emplace_back(TopBarCommandType::OpenRecordingSettings);
            ImGui::EndMenu();
        }
#endif
        ImGui::Separator();
        if (ImGui::MenuItem("Close Source", nullptr, false,
                            TopBarCommandEnabled(TopBarCommandType::CloseSource, state)))
            commands.emplace_back(TopBarCommandType::CloseSource);
        ImGui::EndMenu();
    }

    ImGui::Separator();
    // --- Emulator (formerly a standalone toolbar button) ---
    const EmulatorSpec* emulator = mLauncher.Selected();
    if (ImGui::BeginMenu("Emulator"))
    {
        const std::vector<EmulatorSpec>& emulators = mLauncher.Emulators();
        for (int i = 0; i < static_cast<int>(emulators.size()); ++i)
        {
            std::string label = emulators[i].label;
            if (emulators[i].exePath.empty() || !PathExists(emulators[i].exePath))
                label += "  (! not configured)";
            if (ImGui::MenuItem(label.c_str(), nullptr, i == mLauncher.SelectedIndex()))
                commands.emplace_back(TopBarCommandType::SelectEmulator, i);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Manage Emulators..."))
            commands.emplace_back(TopBarCommandType::OpenLaunchSettings);
        ImGui::EndMenu();
    }
    // --- Game / ROM (formerly a standalone toolbar button) ---
    if (ImGui::BeginMenu("Game / ROM"))
    {
        if (!mLauncher.Rom().empty())
        {
            ImGui::TextDisabled("Current");
            ImGui::TextUnformatted(PathBasename(mLauncher.Rom()).c_str());
            ImGui::SetItemTooltip("%s", mLauncher.Rom().c_str());
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Change ROM...")) commands.emplace_back(TopBarCommandType::BrowseRom);
        if (ImGui::BeginMenu("Recent ROMs"))
        {
            const std::vector<std::string>& recent = mLauncher.Recent();
            if (recent.empty()) ImGui::TextDisabled("(none)");
            for (size_t i = 0; i < recent.size(); ++i)
            {
                std::string label = PathBasename(recent[i]);
                if (!PathExists(recent[i])) label += "  (! missing)";
                if (ImGui::MenuItem((label + "##rom" + std::to_string(i)).c_str(), nullptr,
                                    recent[i] == mLauncher.Rom()))
                    commands.emplace_back(TopBarCommandType::SelectRecentRom, static_cast<int>(i));
                ImGui::SetItemTooltip("%s", recent[i].c_str());
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Clear Selection", nullptr, false, !mLauncher.Rom().empty()))
            commands.emplace_back(TopBarCommandType::ClearRom);
        if (ImGui::MenuItem("Reveal in Explorer", nullptr, false,
                            !mLauncher.Rom().empty() && PathExists(mLauncher.Rom())))
            commands.emplace_back(TopBarCommandType::RevealRom);
        ImGui::EndMenu();
    }

    ImGui::Separator();
    ImGui::TextDisabled("Emulator: %s", emulator ? emulator->label.c_str() : "(none)");
    ImGui::TextDisabled("Game: %s",
                        mLauncher.Rom().empty() ? "(none)" : PathBasename(mLauncher.Rom()).c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Launch Settings...")) commands.emplace_back(TopBarCommandType::OpenLaunchSettings);
    ImGui::EndPopup();
}

void App::ExecuteTopBarCommand(const TopBarCommand& command, IPlatform& platform)
{
    std::string path;
    switch (command.type)
    {
    case TopBarCommandType::LoadYabauseState:
    case TopBarCommandType::LoadMednafenState:
        if (platform.OpenFileDialog(path) && !OpenSavestate(path.c_str()))
        {
            mOperationStatus = "Could not load the selected savestate (the Log says why).";   // OpenSavestate logged the reason (A12-25)
            mOperationError = true;
        }
        break;
    case TopBarCommandType::LoadRawDump:
        if (platform.OpenFileDialog(path) && !OpenFullDump(path.c_str(), 0x00000000u))
        {
            mOperationStatus = "Could not load the selected memory dump.";
            mOperationError = true;
            mLog.Error(mOperationStatus);
        }
        break;
    case TopBarCommandType::ConnectLive:
#ifdef SE_ENABLE_LIVE
        StartLiveOpen(nullptr, true);   // collected by PollLiveOpen on a later frame
#else
        mOperationStatus = "No compatible live emulator endpoint was found.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
#endif
        break;
    case TopBarCommandType::DisconnectLive:
        mController.ClearAll();
        SendInput(0);
        CloseData();
        mOperationStatus = "Disconnected from the live emulator.";
        mOperationError = false;
        mLog.Info(mOperationStatus);
        break;
    case TopBarCommandType::CloseSource:
        if (mbLiveSource) { mController.ClearAll(); SendInput(0); }
        CloseData();
        mOperationStatus = "Source closed.";
        mOperationError = false;
        break;
#ifdef SE_ENABLE_LIVE
    case TopBarCommandType::StartRecording:
        ClearRecordedFrames();
        mbRecording = true;
        mRecordingStartedAt = ImGui::GetTime();
        mOperationStatus = "Recording live frame history.";
        mOperationError = false;
        mLog.Info(mOperationStatus);
        break;
    case TopBarCommandType::StopRecording:
        mbRecording = false;
        mOperationStatus = "Recording stopped; captured frames remain available in the timeline.";
        mOperationError = false;
        mLog.Info(mOperationStatus);
        break;
#endif
    case TopBarCommandType::OpenRecordingSettings:
        mOpenRecordingSettings = true;
        break;
    case TopBarCommandType::SelectEmulator:
        mLauncher.Select(command.index);
        RefreshLaunchValidation();
        mSettingsDirty = true;
        break;
    case TopBarCommandType::SelectRecentRom:
        if (command.index >= 0 && static_cast<size_t>(command.index) < mLauncher.Recent().size())
        {
            const std::string selectedRom = mLauncher.Recent()[static_cast<size_t>(command.index)];
            mLauncher.SetRom(selectedRom);
            RefreshLaunchValidation();
            mSettingsDirty = true;
        }
        break;
    case TopBarCommandType::BrowseRom:
        if (platform.OpenFileDialogFiltered(path, "Saturn discs", kRomExts))
        {
            mLauncher.SetRom(path);
            RefreshLaunchValidation();
            mSettingsDirty = true;
        }
        break;
    case TopBarCommandType::ClearRom:
        mLauncher.ClearRom();
        RefreshLaunchValidation();
        mSettingsDirty = true;
        break;
    case TopBarCommandType::RevealRom:
        if (!platform.RevealPath(mLauncher.Rom().c_str())) mLog.Error("Could not reveal the selected ROM.");
        break;
    case TopBarCommandType::Launch:
        LaunchSession(platform);
        break;
    case TopBarCommandType::OpenLaunchSettings:
        mOpenLaunchSettings = true;
        mLaunchSettingsInit = true;
        break;
    case TopBarCommandType::OpenDiffSettings:
        mOpenDiffSettings = true;
        break;
    case TopBarCommandType::TogglePause:
        if (mbPaused)
        {
            se_frame_resume(ControlContext());
            LeaveScrubForRun();
            mbPaused = false;
            mStepHalt.Resumed();
        }
        else { se_frame_pause(ControlContext()); mbPaused = true; }
        break;
    case TopBarCommandType::StepFrame:
#ifdef SE_ENABLE_LIVE
        StepFrameForward(ControlContext());   // the real emulator, not the scrub view
#else
        se_frame_step(mContext, 1);
        mbPaused = true;
        mStepHalt.BeginSettle();   // re-capture briefly so the stepped frame shows
#endif
        break;
    case TopBarCommandType::DumpMemory:
        // Queued, not run: see the dispatch point in BuildUI. Running it here would dump the
        // live frame while a scrubbed one is on screen.
        mDumpMemoryRequested = true;
        break;
    case TopBarCommandType::DumpTextures:
        RequestTextureDump(command.index);
        break;
    case TopBarCommandType::DumpSh2:
        mOpenDumpSh2Modal = true;
        break;
#ifdef SE_ENABLE_LIVE
    case TopBarCommandType::SaveState: DoSaveState(command.index); break;
    case TopBarCommandType::LoadState: DoLoadState(command.index); break;
    case TopBarCommandType::LoadEmulatorState: DoLoadEmulatorState(command.index); break;
    case TopBarCommandType::SaveEmulatorState: DoSaveEmulatorState(command.index); break;
#endif
    case TopBarCommandType::SetDataDirectory:
        mOpenDataDirModal = true;
        break;
#ifdef SE_ENABLE_LIVE
    case TopBarCommandType::ApplyChangesToDisc: ApplyChangesToDisc(platform); break;
    case TopBarCommandType::SaveProject:        DoSaveProject(platform);      break;
    case TopBarCommandType::OpenProject:        DoOpenProject(platform);      break;
    case TopBarCommandType::ManageLocations:    mOpenManageLocations = true;  break;
    case TopBarCommandType::OpenBuildDiscImage: mOpenBuildDiscModal = true;   break;
#endif
    case TopBarCommandType::ToggleWindow:
    case TopBarCommandType::ShowWindow:
        {
        int panelIndex = command.index;
        if (panelIndex < 0 && !command.value.empty())
            for (size_t i = 0; i < PanelList().size(); ++i)
                if (command.value == PanelList()[i].label) { panelIndex = static_cast<int>(i); break; }
        if (panelIndex >= 0 && static_cast<size_t>(panelIndex) < PanelList().size())
        {
            const PanelInfo& panel = PanelList()[static_cast<size_t>(panelIndex)];
            if (command.type == TopBarCommandType::ShowWindow)
                mPanels.*(panel.flag) = true;
            else
                mPanels.*(panel.flag) = !(mPanels.*(panel.flag));
            if (mPanels.*(panel.flag)) ImGui::SetWindowFocus(panel.label);
            mSettingsDirty = true;
        }
        break;
        }
    case TopBarCommandType::ResetLayout:
        mForceRebuildLayout = true;
        break;
    case TopBarCommandType::SaveLayout:
        if (!mIniPath.empty())
        {
            ImGui::SaveIniSettingsToDisk(mIniPath.c_str());
            mOperationStatus = "Layout saved.";
            mOperationError = false;
        }
        break;
    case TopBarCommandType::TakeScreenshot:
        // Top-bar commands run before the scrub context is selected as the view, and a
        // screenshot is of the view. Taken later in the frame, once mContext is the displayed one.
        mScreenshotRequested = true;
        break;
    case TopBarCommandType::OpenHelp:
        mOpenHelp = true;
        break;
    case TopBarCommandType::OpenAbout:
        mOpenAbout = true;
        break;
    case TopBarCommandType::OpenGuides:
        // Plain-English hardware guides (audio / VDP1 / VDP2), hosted on GitHub Pages.
        platform.OpenURL(kGuidesSiteUrl);
        break;
    case TopBarCommandType::OpenPanelReference:
        // A page of web/guides, published with the guides. A stale index (none today) opens nothing.
        if (command.index >= 0 && command.index < kPanelGuideCount)
            platform.OpenURL((std::string(kGuidesSiteUrl) + PanelGuideList()[command.index].page).c_str());
        break;
    case TopBarCommandType::CheckForUpdates:
        mOpenUpdate = true;
        mUpdateOpenFailed = false;
        mUpdateChecker.Start(platform);   // kicks off the worker; the modal polls it
        break;
    case TopBarCommandType::None:
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// Native OS menu-bar bridge (compiled everywhere, used under SE_NATIVE_MENUBAR). These mirror
// the ImGui toolbar exactly: BuildNativeMenuState is the data the platform renders, and
// DispatchNativeMenuAction turns a selection back into the same TopBarCommand queue (plus the
// handful of view-only toggles the toolbar performs inline: layers, tooltips, Demo playback).
// ---------------------------------------------------------------------------
NativeMenuState App::BuildNativeMenuState(const TopBarViewModel& s) const
{
    NativeMenuState m;

    // Session / Run / Data enablement (same policy the toolbar reads).
    m.launchEnabled = TopBarCommandEnabled(TopBarCommandType::Launch, s);
    m.loadDumpEnabled = TopBarCommandEnabled(TopBarCommandType::LoadYabauseState, s);
    m.connectEnabled = TopBarCommandEnabled(TopBarCommandType::ConnectLive, s);
    m.disconnectEnabled = TopBarCommandEnabled(TopBarCommandType::DisconnectLive, s);
    m.startRecordingEnabled = TopBarCommandEnabled(TopBarCommandType::StartRecording, s);
    m.stopRecordingEnabled = TopBarCommandEnabled(TopBarCommandType::StopRecording, s);
    m.closeSourceEnabled = TopBarCommandEnabled(TopBarCommandType::CloseSource, s);
    m.paused = s.paused;
    m.togglePauseEnabled = TopBarCommandEnabled(TopBarCommandType::TogglePause, s);
    m.stepEnabled = TopBarCommandEnabled(TopBarCommandType::StepFrame, s);
    m.dumpEnabled = TopBarCommandEnabled(TopBarCommandType::DumpMemory, s);
    m.dumpTexturesEnabled = TopBarCommandEnabled(TopBarCommandType::DumpTextures, s);
    m.dumpSh2Enabled = TopBarCommandEnabled(TopBarCommandType::DumpSh2, s);
#ifdef SE_ENABLE_LIVE
    m.saveStateEnabled = TopBarCommandEnabled(TopBarCommandType::SaveState, s);
    m.loadStateEnabled = TopBarCommandEnabled(TopBarCommandType::LoadState, s);
    for (int i = 0; i < kNativeStateSlots && i < SavestateSlots::kSlotCount; ++i)
        m.slotOccupied[i] = mSlotOccupied[i];
    m.emuSlotsOffered = s.hasEmulatorStates;
    m.emuSaveEnabled = TopBarCommandEnabled(TopBarCommandType::SaveEmulatorState, s);
    for (int i = 0; i < kNativeStateSlots && i < static_cast<int>(mEmuSlotCount); ++i)
        m.emuSlotOccupied[i] = mEmuSlotPresent[i] != 0;
#endif

    // Layers (same order as DrawLayersMenu / NativeMenuLayer).
    m.layer[NM_LAYER_SPRITES]  = mRenderOpts.show_vdp1_sprites != 0;
    m.layer[NM_LAYER_WIREFRAME] = mRenderOpts.show_wireframe != 0;
    m.layer[NM_LAYER_BBOX]     = mRenderOpts.show_bounding_boxes != 0;
    m.layer[NM_LAYER_OBJNUM]   = mRenderOpts.show_object_numbers != 0;
    m.layer[NM_LAYER_NBG0]     = mRenderOpts.show_layer[SE_LAYER_NBG0] != 0;
    m.layer[NM_LAYER_NBG1]     = mRenderOpts.show_layer[SE_LAYER_NBG1] != 0;
    m.layer[NM_LAYER_NBG2]     = mRenderOpts.show_layer[SE_LAYER_NBG2] != 0;
    m.layer[NM_LAYER_NBG3]     = mRenderOpts.show_layer[SE_LAYER_NBG3] != 0;
    m.layer[NM_LAYER_RBG0]     = mRenderOpts.show_layer[SE_LAYER_RBG0] != 0;
    m.layer[NM_LAYER_WINDOW]   = mRenderOpts.show_window != 0;
    m.layer[NM_LAYER_COLORCALC] = mRenderOpts.show_color_calculation != 0;
    m.layer[NM_LAYER_SHADOW]   = mRenderOpts.show_shadow_highlight != 0;

    m.lightTheme = mTheme.Mode() == ThemeMode::Light;
    m.tooltips = mShowTooltips;
    m.rewind = mRewindEnabled;

    // Patch (the Win32 build always has the live/patch feature compiled in). Enablement goes
    // through the same TopBarCommandEnabled policy the ImGui Patch menu uses, so the two front
    // ends can't drift; `s` already carries the patch-location count and Data Directory state.
    m.patchApplyEnabled = TopBarCommandEnabled(TopBarCommandType::ApplyChangesToDisc, s);
    m.patchManageEnabled = TopBarCommandEnabled(TopBarCommandType::ManageLocations, s);
    m.patchSaveEnabled = TopBarCommandEnabled(TopBarCommandType::SaveProject, s);
    m.buildDiscEnabled = TopBarCommandEnabled(TopBarCommandType::OpenBuildDiscImage, s);

    // Emulator submenu — label carries the "(! not configured)" hint, selection drives the check.
    const std::vector<EmulatorSpec>& emulators = mLauncher.Emulators();
    for (int i = 0; i < static_cast<int>(emulators.size()); ++i)
    {
        NativeMenuState::EmulatorItem item;
        item.label = emulators[i].label;
        if (emulators[i].exePath.empty() || !PathExists(emulators[i].exePath))
            item.label += "  (! not configured)";
        item.selected = (i == mLauncher.SelectedIndex());
        m.emulators.push_back(std::move(item));
    }

    // Game / ROM submenu — recent list with a "(! missing)" hint + the current-ROM check.
    const std::vector<std::string>& recent = mLauncher.Recent();
    for (size_t i = 0; i < recent.size(); ++i)
    {
        NativeMenuState::RecentRomItem item;
        item.label = PathBasename(recent[i]);
        if (!PathExists(recent[i])) item.label += "  (! missing)";
        item.current = (recent[i] == mLauncher.Rom());
        m.recentRoms.push_back(std::move(item));
    }
    m.clearRomEnabled = !mLauncher.Rom().empty();
    m.revealRomEnabled = !mLauncher.Rom().empty() && PathExists(mLauncher.Rom());

    // Windows submenu — the flat PanelList, so the ToggleWindow index matches ExecuteTopBarCommand.
    for (const PanelInfo& panel : PanelList())
    {
        NativeMenuState::PanelItem item;
        item.category = panel.category;
        item.label = panel.label;
        item.visible = mPanels.*(panel.flag);
        m.panels.push_back(std::move(item));
    }

    // Demo submenu.
    m.demoLoaded = mDemo.Loaded();
    m.demoPlaying = mDemo.Playing();
    m.demoAuto = mDemo.Auto();
    m.demoOverlay = mDemoOverlay;
    m.demoShowNote = mDemoShowNote;

    // Structural fingerprint: labels + list contents. Enable/check/visibility flags are refreshed
    // live by the platform, so they are deliberately excluded — only a structural change (a ROM
    // added, an emulator renamed, a panel list revision) forces the HMENU to be rebuilt.
    m.structureKey = BuildNativeMenuStructureKey(m);

    return m;
}

void App::ToggleMenuLayer(int layer)
{
    ToggleRenderLayer(mRenderOpts, layer);   // NM_LAYER_* -> se_render_opts field (NativeMenu.cpp)
}

void App::DispatchNativeMenuAction(const NativeMenuAction& a, std::vector<TopBarCommand>& commands)
{
    // Command-backed items map 1:1 to the TopBarCommand the toolbar emits (NativeMenu.cpp keeps
    // that table). Anything it doesn't claim is one of the view-only toggles App performs inline.
    TopBarCommand command;
    if (NativeMenuActionToCommand(a, command))
    {
        commands.push_back(command);
        return;
    }

    switch (a.command)
    {
    // --- View-only toggles the ImGui toolbar performs inline (no command queue). ---
    case MenuCommand::LayerToggle:       ToggleMenuLayer(a.index); break;
    case MenuCommand::ThemeLight:
    case MenuCommand::ThemeDark:
        mTheme.Request(a.command);
        mSettingsDirty = true;
        break;
    case MenuCommand::ToggleTooltips:    mShowTooltips = !mShowTooltips; mSettingsDirty = true; break;
    case MenuCommand::ToggleRewind:      mRewindEnabled = !mRewindEnabled; mSettingsDirty = true; break;
    case MenuCommand::DemoToggle:        mDemoReqToggle = true; break;
    case MenuCommand::DemoNext:          mDemoReqNext = true; break;
    case MenuCommand::DemoPrev:          mDemoReqPrev = true; break;
    case MenuCommand::DemoToggleAuto:    mDemo.SetAuto(!mDemo.Auto()); break;
    case MenuCommand::DemoLoad:          mDemoReqLoad = true; break;
    case MenuCommand::DemoToggleOverlay: mDemoOverlay = !mDemoOverlay; break;
    case MenuCommand::DemoToggleNote:    mDemoShowNote = !mDemoShowNote; break;

    case MenuCommand::None:
    default: break;
    }
}

void App::DrawRecordingSettingsModal()
{
    if (mOpenRecordingSettings)
    {
        ImGui::OpenPopup("Recording Settings");
        mOpenRecordingSettings = false;
    }
    if (!ImGui::BeginPopupModal("Recording Settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
#ifdef SE_ENABLE_LIVE
    ImGui::TextUnformatted("Frame-history recording");
    if (ImGui::SliderInt("Maximum Length", &mRecordSeconds, 5, kMaxRecordSeconds, "%d seconds"))
    {
        mRecorder.Configure(mRecordSeconds * kFramesPerSecond);
        mSettingsDirty = true;
    }
    ImGui::TextDisabled("Estimated maximum: %.0f MB", RecorderCapacityMB());
#else
    ImGui::TextDisabled("Live recording is unavailable in this build.");
#endif
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::DrawDiffSettingsModal(IPlatform& platform)
{
    static const char* kTitle = "Diff Tool";
    if (mOpenDiffSettings)
    {
        std::snprintf(mDiffExeEdit, sizeof(mDiffExeEdit), "%s", mDiffExe.c_str());
        std::snprintf(mDiffArgsEdit, sizeof(mDiffArgsEdit), "%s", mDiffArgs.c_str());
        ImGui::OpenPopup(kTitle);
        mOpenDiffSettings = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
    ImGui::TextUnformatted("Compare Memory also opens the two marked frames in this program, such as Beyond "
                           "Compare, WinMerge or Meld, alongside the built-in Memory Compare panel. "
                           "Leave the executable empty to use the panel alone.");
    ImGui::PopTextWrapPos();
    ImGui::Separator();

    ImGui::TextUnformatted("Executable");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30.0f);
    ImGui::InputText("##diff_exe", mDiffExeEdit, sizeof(mDiffExeEdit));
    ImGui::SameLine();
    if (ImGui::Button("Browse..."))
    {
        std::string p;
        if (platform.OpenFileDialog(p)) std::snprintf(mDiffExeEdit, sizeof(mDiffExeEdit), "%s", p.c_str());
    }
    const std::string exe = CleanDiffExe(mDiffExeEdit);
    if (!exe.empty() && DiffExeMissing(exe))
        ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.7f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "That file was not found.");

    ImGui::TextUnformatted("Arguments");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30.0f);
    ImGui::InputTextWithHint("##diff_args", kDefaultDiffArgs, mDiffArgsEdit, sizeof(mDiffArgsEdit));
    ImGui::SetItemTooltip("{a} and {b} are replaced with the folder holding frame A's and frame B's memory. "
                          "Keep them in quotes so paths containing spaces are passed correctly. "
                          "Empty means %s.", kDefaultDiffArgs);
    if (mDiffArgsEdit[0] && !DiffArgsUseFrames(mDiffArgsEdit))
        ImGui::TextColored(ui::Color(ImVec4(0.9f, 0.7f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "The arguments use neither {a} nor {b}, so the tool is not given the frames.");

    ImGui::Spacing();
    ImGui::TextDisabled("{a}  Folder with frame A's memory, one .bin file per region");
    ImGui::TextDisabled("{b}  Folder with frame B's memory, one .bin file per region");

    const std::string sep(1, Settings::PathSeparator());
    // The arguments as the program will receive them, one per argument, quoted only to show the split.
    std::string example;
    for (const std::string& arg : BuildDiffArgv(mDiffArgsEdit, "<folder>" + sep + "A_frame_N", "<folder>" + sep + "B_frame_N"))
        example += (example.empty() ? "\"" : " \"") + arg + "\"";
    ImGui::Spacing();
    ImGui::TextUnformatted("Command");
    ImGui::TextDisabled("%s %s", exe.empty() ? "(built-in Memory Compare)" : PathBasename(exe).c_str(),
                        exe.empty() ? "" : example.c_str());
    ImGui::Spacing();
    // The frames of earlier comparisons stay on disk for a week so a diff window left open keeps its
    // files; this removes them all now (a Windows diff window that still has one open keeps that one).
    if (ImGui::Button("Delete saved comparison files"))
    {
        PurgeDiffFolders(Settings::ConfigSubDir("diff", false), static_cast<uint64_t>(std::time(nullptr)), 0);
        mLog.Info("Deleted the saved diff comparison files.");
    }
    ImGui::SetItemTooltip("Comparison folders are kept for 7 days, so a diff window you leave open keeps its files.");

    ImGui::Separator();
    if (ImGui::Button("Save"))
    {
        mDiffExe = exe;
        mDiffArgs = mDiffArgsEdit;
        mSettingsDirty = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// Write the two marked frames out as folders of raw region files and start the diff tool on them.
// Synchronous like OpenCompare: it is a few MB of files.
void App::LaunchExternalDiff(IPlatform& platform)
{
    mLaunchDiffRequested = false;
    auto fail = [this](const std::string& why)
    {
        mCompareStatus = why;
        mLog.Error(why);
    };
    const std::shared_ptr<const MemSnapshot> a = mCompare.Snapshot(CompareMarkers::A);
    const std::shared_ptr<const MemSnapshot> b = mCompare.Snapshot(CompareMarkers::B);
    if (!a || !b) return fail("Mark both frames first.");
    if (DiffExeMissing(mDiffExe))
        return fail("The diff tool was not found: " + mDiffExe + ". Change it under Settings > Diff...");

    const std::string root = Settings::ConfigSubDir("diff", true);
    if (root.empty()) return fail("There is nowhere to write the frames for the diff tool.");
    const std::string sep(1, Settings::PathSeparator());
    // Folders of this comparison's own: a frame number can name different memory after a state load or
    // a reconnect, and an earlier diff window may still be showing the folders it was given.
    std::string folderA, folderB;
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        const std::string id = NewDiffComparisonId(static_cast<uint64_t>(std::time(nullptr)));
        folderA = root + sep + DiffSideFolderName(id, 'A', a->origin.frameNo);
        folderB = root + sep + DiffSideFolderName(id, 'B', b->origin.frameNo);
        if (!FileOrDirectoryExists(folderA) && !FileOrDirectoryExists(folderB)) break;
        folderA.clear();   // an id that is already taken: try another, never write into it
    }
    if (folderA.empty()) return fail("Could not find an unused folder for the diff tool's frames.");
    std::string error;
    if (!WriteSnapshotFolder(*a, folderA, error) || !WriteSnapshotFolder(*b, folderB, error))
        return fail("Could not write the frames for the diff tool. " + error);

    if (!platform.LaunchTool(mDiffExe.c_str(), BuildDiffArgv(mDiffArgs, folderA, folderB), nullptr, &error))
        return fail("Could not start the diff tool " + mDiffExe + ". " + error);
    mCompareStatus.clear();
    mLog.Info("Opened frames A and B in " + PathBasename(mDiffExe));
}

void App::DrawHelpModal()
{
    if (mOpenHelp)
    {
        ImGui::OpenPopup("Saturn Explorer Help");
        mOpenHelp = false;
    }
    if (!ImGui::BeginPopupModal("Saturn Explorer Help", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted("Created by Noah Steam");
    ImGui::Separator();
    ImGui::TextWrapped("Source controls the debugger's current data. Emulator and Game select what the next Launch will start.");
    ImGui::Separator();
    ImGui::TextUnformatted("Ctrl+O  Load dump");
    ImGui::TextUnformatted("F5      Launch");
    ImGui::TextUnformatted("F6      Pause or resume");
    ImGui::TextUnformatted("F10     Step one frame");
    ImGui::TextUnformatted("F12     Screenshot");
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void App::DrawBundledMednafenNotice()
{
    static const char* kTitle = "Before you launch";
    if (mOpenBundledNotice)
    {
        ImGui::OpenPopup(kTitle);
        mOpenBundledNotice = false;
    }
    if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const EmulatorSpec* mednafen = nullptr;
    for (const EmulatorSpec& e : mLauncher.Emulators())
        if (e.key == "mednafen") mednafen = &e;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
    ImGui::TextWrapped("This download includes a modified build of Mednafen (mednafen-se). It is not an "
                       "official Mednafen release; its source and licences are in SOURCE.txt and the "
                       "licenses folder.");
    ImGui::Spacing();
    ImGui::TextWrapped("The Saturn BIOS is not included. Put your own sega_101.bin and mpr-17933.bin in:");
    ImGui::TextDisabled("%s", mednafen ? MednafenFirmwareDir(mednafen->exePath).c_str() : "mednafen-se/firmware");
    ImGui::Spacing();
    ImGui::TextWrapped("While it runs, this Mednafen lets Saturn Explorer read and write the emulated machine "
                       "over a local connection (a Unix socket or named pipe, and loopback TCP port 6845). "
                       "Anything on this computer that can connect can do the same, so do not expose that "
                       "port to a network.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (ImGui::Button("OK"))
    {
        mSettings.Set("notice", "bundledmednafen", "1");
        SaveSettings();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void App::DrawAboutModal()
{
    if (mOpenAbout)
    {
        ImGui::OpenPopup("About Saturn Explorer");
        mOpenAbout = false;
    }
    if (!ImGui::BeginPopupModal("About Saturn Explorer", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted("Saturn Explorer");
    ImGui::TextUnformatted("Created by Noah Steam");
    ImGui::TextDisabled("Sega Saturn graphics and live-debugging workspace");
    ImGui::Spacing();
    ImGui::TextWrapped("Source selects the debugger's active data provider. Emulator and Game select the next launch configuration.");
    ImGui::Spacing();
    ImGui::TextDisabled("Build: %s", UpdateChecker::BuildDescription().c_str());
    ImGui::Spacing();

    // Third-party code compiled or embedded into this binary. Each licence text ships beside it
    // (the CMake and MSBuild builds copy them; the release checks in CI assert they are there), so
    // this list and the "licenses" folder must name the same set.
    if (ImGui::CollapsingHeader("Third-party"))
    {
        struct Credit { const char* name; const char* licence; const char* folder; };
        static const Credit kCredits[] = {
            { "Dear ImGui (Omar Cornut and contributors)", "MIT", "imgui" },
            { "IPAGothic font, subset (IPA)", "IPA Font License 1.0", "fonts" },
            { "Liberation Sans font (Red Hat)", "SIL Open Font License 1.1", "fonts" },
            { "zlib (Jean-loup Gailly, Mark Adler)", "zlib", "zlib" },
            { "JSON for Modern C++ (Niels Lohmann)", "MIT", "nlohmann-json" },
#if SE_ENABLE_DECOMPILER
            { "Ghidra decompiler and SuperH language spec (NSA), modified", "Apache-2.0", "ghidra-decompiler" },
#endif
        };
        if (ImGui::BeginTable("##credits", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
        {
            for (const Credit& c : kCredits)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(c.name);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s  (licenses/%s)", c.licence, c.folder);
            }
            ImGui::EndTable();
        }
#if SE_ENABLE_DECOMPILER
        // Ghidra's NOTICE asks that its attribution travel with the product.
        ImGui::TextWrapped("This product includes software developed at National Security Agency "
                           "(https://www.nsa.gov). The decompiler engine is modified by the patches listed "
                           "in its VENDOR.md.");
#endif
#if defined(__APPLE__)
        ImGui::TextDisabled("Licence texts: SaturnExplorer.app/Contents/Resources/licenses");
#else
        ImGui::TextDisabled("Licence texts: the \"licenses\" folder beside the executable");
#endif
    }
    ImGui::Spacing();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// "Check for Updates" result. The check runs on a worker thread (UpdateChecker); this modal
// just polls its state each frame and offers a re-check.
void App::DrawUpdateModal(IPlatform& platform)
{
    if (mOpenUpdate)
    {
        ImGui::OpenPopup("Check for Updates");
        mOpenUpdate = false;
    }
    if (!ImGui::BeginPopupModal("Check for Updates", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::Text("This build: %s", UpdateChecker::BuildDescription().c_str());
    ImGui::Separator();

    const UpdateChecker::State st = mUpdateChecker.GetState();
    switch (st)
    {
        case UpdateChecker::State::Checking:
            ImGui::TextUnformatted("Checking GitHub\xe2\x80\xa6");
            break;
        case UpdateChecker::State::UpToDate:
            ImGui::TextColored(ui::Color(ImVec4(0.35f, 0.80f, 0.45f, 1.0f), ImVec4(0.086f,0.459f,0.235f,1.0f)), "Up to date.");
            ImGui::TextWrapped("%s", mUpdateChecker.Message().c_str());
            break;
        case UpdateChecker::State::UpdateAvailable:
            ImGui::TextColored(ui::Color(ImVec4(1.0f, 0.80f, 0.35f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1.0f)), "Update available.");
            ImGui::TextWrapped("%s", mUpdateChecker.Message().c_str());
            break;
        case UpdateChecker::State::NoRelease:
            ImGui::TextUnformatted("No release yet.");
            ImGui::TextWrapped("%s", mUpdateChecker.Message().c_str());
            break;
        case UpdateChecker::State::UnreleasedBuild:
            ImGui::TextUnformatted("Not a release build.");
            ImGui::TextWrapped("%s", mUpdateChecker.Message().c_str());
            break;
        case UpdateChecker::State::Unsupported:
        case UpdateChecker::State::Error:
            ImGui::TextColored(ui::Color(ImVec4(0.90f, 0.45f, 0.40f, 1.0f), ImVec4(0.65f,0.11f,0.14f,1.0f)), "Couldn't check.");
            ImGui::TextWrapped("%s", mUpdateChecker.Message().c_str());
            break;
        case UpdateChecker::State::Idle:
        default:
            ImGui::TextUnformatted("Ready.");
            break;
    }

    ImGui::Separator();
    ImGui::BeginDisabled(mUpdateChecker.Busy());
    if (ImGui::Button("Check Again"))
    {
        mUpdateOpenFailed = false;
        mUpdateChecker.Start(platform);
    }
    ImGui::EndDisabled();
    // The page is built by UpdateChecker from our own repository and a validated tag, never taken from
    // GitHub's reply, so it is safe to hand to the system browser.
    const std::string releaseUrl = mUpdateChecker.LatestUrl();
    if (!releaseUrl.empty() && !mUpdateChecker.Busy())
    {
        ImGui::SameLine();
        if (ImGui::Button("Open Release Page") && !platform.OpenURL(releaseUrl.c_str())) mUpdateOpenFailed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    if (mUpdateOpenFailed && !releaseUrl.empty())
    {
        // A platform with no way to open a browser: give the address to copy instead of a button that does nothing.
        ImGui::TextUnformatted("Couldn't open a browser. The release page is:");
        ImGui::TextDisabled("%s", releaseUrl.c_str());
    }
    ImGui::EndPopup();
}

void App::SaveScreenshot(IPlatform& platform)
{
    WarnIfNotFromDisplayedSnapshot("Screenshot");
    RenderFrameToTexture(platform);   // free when VDP Output already drew this frame
    if (!mbHasData || mFrameBuffer.empty() || mFrameWidth <= 0 || mFrameHeight <= 0)
    {
        mOperationStatus = "No rendered frame is available to capture.";
        mOperationError = true;
        mLog.Error(mOperationStatus);
        return;
    }
    const std::vector<uint8_t> bmp = BuildBmpRgba(mFrameWidth, mFrameHeight, mFrameBuffer);
    ReportSave(platform.SaveFile("saturn-screenshot.bmp", bmp.data(), bmp.size()),
               "saturn-screenshot.bmp", &platform);
}

// Launch Settings: a compact card for each emulator, with the common fields prominent
// and less-used working-directory controls tucked under Advanced. Edits are committed
// only on Save; Test Launch uses the temporary values without changing preferences.
void App::DrawLaunchSettingsModal(IPlatform& platform)
{
    if (mOpenLaunchSettings)
    {
        ImGui::OpenPopup("Launch Settings");
        mOpenLaunchSettings = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
    const ImVec2 modalSize(std::min(1480.0f, work.x * 0.96f),
                           std::min(900.0f, work.y * 0.94f));
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(modalSize, ImGuiCond_Appearing);
    // The rest of the application uses roomy debugger controls. This dense settings
    // surface deliberately uses a compact local scale so both cards and the fixed
    // footer remain usable on short laptop displays and at elevated Windows DPI.
    const ImGuiStyle& baseStyle = ImGui::GetStyle();
    constexpr float compact = 0.88f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(baseStyle.WindowPadding.x * compact, baseStyle.WindowPadding.y * compact));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(baseStyle.FramePadding.x * compact, baseStyle.FramePadding.y * compact));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(baseStyle.ItemSpacing.x * compact, baseStyle.ItemSpacing.y * compact));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,
                        ImVec2(baseStyle.CellPadding.x * compact, baseStyle.CellPadding.y * compact));
    ImGui::PushFont(nullptr, baseStyle.FontSizeBase * 0.92f);
    if (!ImGui::BeginPopupModal("Launch Settings", nullptr, ImGuiWindowFlags_NoTitleBar))
    {
        ImGui::PopFont();
        ImGui::PopStyleVar(4);
        return;
    }

    std::vector<EmulatorSpec>& emus = mLauncher.Emulators();
    if (mLaunchSettingsInit)
    {
        mLaunchEdits.assign(emus.size(), LaunchEdit{});
        for (size_t i = 0; i < emus.size(); ++i)
        {
            std::snprintf(mLaunchEdits[i].exe, sizeof(mLaunchEdits[i].exe), "%s", emus[i].exePath.c_str());
            std::snprintf(mLaunchEdits[i].args, sizeof(mLaunchEdits[i].args), "%s", emus[i].argsTemplate.c_str());
            std::snprintf(mLaunchEdits[i].workDir, sizeof(mLaunchEdits[i].workDir), "%s", emus[i].workDir.c_str());
        }
        mLaunchSelectedEdit = mLauncher.SelectedIndex();
        mLaunchSetDataDirEdit = mLauncher.SetDataDirOnLaunch();
        mLaunchSettingsInit = false;
    }

    const ImVec2 headerStart = ImGui::GetCursorScreenPos();
    const float headerIconSize = 24.0f;
    ImGui::Dummy(ImVec2(headerIconSize, headerIconSize));
    DrawLaunchRocketIcon(ImGui::GetWindowDrawList(),
                         ImVec2(headerStart.x + headerIconSize * 0.5f,
                                headerStart.y + headerIconSize * 0.5f),
                         20.0f, ImGui::GetColorU32(ImGuiCol_Text));
    ImGui::SameLine(0.0f, 10.0f);
    ImGui::PushFont(nullptr, baseStyle.FontSizeBase * 1.28f);
    ImGui::TextUnformatted("Launch Settings");
    ImGui::PopFont();
    const float closeSize = 28.0f;
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - closeSize);
    if (ImGui::Button("X##close_launch_settings", ImVec2(closeSize, closeSize)))
        ImGui::CloseCurrentPopup();

    ImGui::TextWrapped("Configure how each emulator starts. Use {rom} in Arguments Template "
                       "where the selected game's path belongs.");
    ImGui::Spacing();

    const float footerReserve = ImGui::GetFrameHeight() * 2.0f +
                                ImGui::GetStyle().ItemSpacing.y * 6.0f;
    ImGui::BeginChild("##launch_settings_body", ImVec2(0, -footerReserve), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);

    const bool showSidebar = ImGui::GetContentRegionAvail().x >= 1020.0f;
    if (showSidebar)
    {
        ImGui::BeginTable("##launch_columns", 2,
                          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV);
        ImGui::TableSetupColumn("Settings", ImGuiTableColumnFlags_WidthStretch, 4.0f);
        ImGui::TableSetupColumn("Help", ImGuiTableColumnFlags_WidthFixed, 285.0f);
        ImGui::TableNextColumn();
    }

    for (size_t i = 0; i < emus.size() && i < mLaunchEdits.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        const bool mednafen = emus[i].key == "mednafen";
        const float cardHeight = mednafen ? (mLauncher.BundledMednafen().empty() ? 315.0f : 340.0f) : 250.0f;
        if (ImGui::BeginChild("##emulator_card", ImVec2(0, cardHeight), ImGuiChildFlags_Borders))
        {
            DrawLaunchEmulatorIcon(mednafen);
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::PushFont(nullptr, baseStyle.FontSizeBase * 1.14f);
            ImGui::TextUnformatted(emus[i].label.c_str());
            ImGui::PopFont();
            if (mLaunchSelectedEdit == static_cast<int>(i))
            {
                ImGui::SameLine();
                DrawLaunchDefaultBadge();
            }
            const char* defaultLabel = "Use as default launcher";
            const float radioWidth = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                                     ImGui::CalcTextSize(defaultLabel).x;
            const float radioX = ImGui::GetWindowContentRegionMax().x - radioWidth;
            ImGui::SameLine(std::max(ImGui::GetCursorPosX(), radioX));
            if (ImGui::RadioButton(defaultLabel, mLaunchSelectedEdit == static_cast<int>(i)))
                mLaunchSelectedEdit = static_cast<int>(i);

            ImGui::Separator();
            if (ImGui::BeginTable("##emulator_columns", 2,
                                  ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV))
            {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted("Executable");
                ImGui::SetNextItemWidth(-82.0f);
                ImGui::InputText("##executable", mLaunchEdits[i].exe, sizeof(mLaunchEdits[i].exe));
                const bool typingExe = ImGui::IsItemActive();
                ImGui::SameLine();
                if (ImGui::Button("Browse...", ImVec2(74, 0)))
                {
                    std::string p;
                    if (platform.OpenFileDialog(p))
                        std::snprintf(mLaunchEdits[i].exe, sizeof(mLaunchEdits[i].exe), "%s", p.c_str());
                }
                // A mednafen-se folder stands for the Mednafen inside it. Rewritten only once the field is
                // not being typed in: ImGui keeps its own copy of an active buffer, and the user may still be
                // on the way to typing "\mednafen.exe" after the folder.
                if (mednafen && !typingExe)
                {
                    const std::string resolved = ResolveMednafenExe(mLaunchEdits[i].exe);
                    if (resolved != mLaunchEdits[i].exe)
                        std::snprintf(mLaunchEdits[i].exe, sizeof(mLaunchEdits[i].exe), "%s", resolved.c_str());
                }
                // A release says whether the field names the Mednafen it ships, and offers the way back to it:
                // another build may not speak this release's live protocol.
                const std::string& bundledExe = mLauncher.BundledMednafen();
                if (mednafen && !bundledExe.empty())
                {
                    if (bundledExe == mLaunchEdits[i].exe)
                        ImGui::TextDisabled("The Mednafen included with this release.");
                    else
                    {
                        ImGui::TextDisabled("Not the Mednafen included with this release.");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Use included"))
                            std::snprintf(mLaunchEdits[i].exe, sizeof(mLaunchEdits[i].exe), "%s", bundledExe.c_str());
                    }
                }

                ImGui::TextUnformatted("Arguments Template");
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputText("##arguments", mLaunchEdits[i].args, sizeof(mLaunchEdits[i].args));
                ImGui::SetItemTooltip("Use {rom} for the selected game path. Keep it in quotes so paths "
                                      "containing spaces are passed correctly.");

                if (ImGui::TreeNodeEx("Advanced Options", ImGuiTreeNodeFlags_SpanAvailWidth))
                {
                    ImGui::TextUnformatted("Working Directory");
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputTextWithHint("##workingdir", "Leave empty to use the executable's folder",
                                             mLaunchEdits[i].workDir, sizeof(mLaunchEdits[i].workDir));
                    ImGui::TreePop();
                }

                ImGui::TableNextColumn();
                if (mednafen)
                {
                    const std::string exe = mLaunchEdits[i].exe;
                    const std::string base = PathDirectory(exe);
#ifdef _WIN32
                    const char sep = '\\';
#else
                    const char sep = '/';
#endif
                    const std::string firmware = base.empty() ? std::string() : MednafenFirmwareDir(exe) + sep;
                    const char* required[] = {"sega_101.bin", "mpr-17933.bin"};
                    ImGui::TextUnformatted("Firmware");
                    for (const char* name : required)
                    {
                        const bool found = !firmware.empty() && PathExists(firmware + name);
                        DrawLaunchStatusMark(found, name);
                        ImGui::SetItemTooltip("%s", firmware.empty() ? "Set the Mednafen executable first."
                                                                      : (firmware + name).c_str());
                    }
                    ImGui::Spacing();
                }

                ImGui::TextUnformatted("Launch Command (Preview)");
                const std::string preview = BuildLaunchArgs(mLaunchEdits[i].args, mLauncher.Rom(),
                                                            emus[i].biosPath);
                const std::string command = PathBasename(mLaunchEdits[i].exe) +
                                            (preview.empty() ? std::string() : " " + preview);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::Color(ImVec4(0.035f, 0.045f, 0.060f, 1.0f), ImVec4(0.93f,0.95f,0.97f,1.0f)));
                if (ImGui::BeginChild("##command_preview", ImVec2(0, mednafen ? 96.0f : 110.0f),
                                      ImGuiChildFlags_Borders))
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ui::Color(ImVec4(0.55f, 0.82f, 0.58f, 1.0f), ImVec4(0.22f,0.42f,0.16f,1.0f)));
                    ImGui::TextWrapped("%s", command.empty() ? "(not configured)" : command.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();

                const float testWidth = 126.0f;
                const float testHeight = 34.0f;
                ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                             ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - testWidth));
                ImGui::BeginDisabled(mLaunchEdits[i].exe[0] == '\0');
                if (DrawLaunchIconButton("##test_launch", "Test Launch", LaunchGlyph::Play,
                                         ImVec2(testWidth, testHeight)))
                {
                    const char* wd = mLaunchEdits[i].workDir[0] ? mLaunchEdits[i].workDir : nullptr;
                    // A test launch is a launch: it replaces the emulator SE owns (and drops its connection)
                    // and becomes the owned one, so a later Launch stops it instead of starting a second.
                    std::string testError;
                    const bool ok = StopOwnedEmulator(platform) &&
                        platform.LaunchEmulator(
                            mLaunchEdits[i].exe,
                            BuildLaunchArgv(mLaunchEdits[i].args, AbsolutePath(mLauncher.Rom()), AbsolutePath(emus[i].biosPath)),
                            wd, &testError);
                    if (ok) { mbLaunchedEmulator = true; mLog.Info("Test-launched " + emus[i].label); }
                    else    mLog.Error("Failed to test-launch " + std::string(mLaunchEdits[i].exe) +
                                       (testError.empty() ? std::string() : ": " + testError));
                }
                ImGui::EndDisabled();
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();
        ImGui::Spacing();
        ImGui::PopID();
    }

    if (showSidebar)
    {
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##variables", ImVec2(0, 145), ImGuiChildFlags_Borders))
        {
            ImGui::TextUnformatted("Available Variables");
            ImGui::Separator();
            ImGui::TextColored(ui::Color(ImVec4(0.36f, 0.70f, 1.0f, 1.0f), ImVec4(0.12f,0.30f,0.68f,1.0f)), "{rom}");
            ImGui::SameLine(86.0f);
            ImGui::TextWrapped("Full path to the selected ROM file");
        }
        ImGui::EndChild();
        ImGui::Spacing();
        if (ImGui::BeginChild("##launch_about", ImVec2(0, 165), ImGuiChildFlags_Borders))
        {
            ImGui::TextUnformatted("About");
            ImGui::Separator();
            ImGui::TextWrapped("Arguments are passed to the emulator exactly as typed. "
                               "Use variables to insert the selected ROM path.");
            ImGui::Spacing();
            ImGui::TextDisabled("Example:");
            ImGui::SameLine();
            ImGui::TextColored(ui::Color(ImVec4(0.55f, 0.82f, 0.58f, 1.0f), ImVec4(0.22f,0.42f,0.16f,1.0f)), "-a -i \"{rom}\"");
        }
        ImGui::EndChild();
        ImGui::EndTable();
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::Checkbox("##launch_auto_data_dir", &mLaunchSetDataDirEdit);
    ImGui::SetItemTooltip("When launching, initialize an empty Data Directory from the folder "
                          "containing the selected ROM.");
    ImGui::SameLine();
    ImGui::TextUnformatted("Automatically use the selected ROM's folder as the data directory if none is set yet");

    const float cancelWidth = 110.0f;
    const float saveWidth = 110.0f;
    const float footerButtonHeight = 36.0f;
    const float footerWidth = cancelWidth + saveWidth + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(),
                            ImGui::GetWindowContentRegionMax().x - footerWidth));
    if (ImGui::Button("Cancel", ImVec2(cancelWidth, footerButtonHeight)))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (DrawLaunchIconButton("##save_launch_settings", "Save", LaunchGlyph::Save,
                             ImVec2(saveWidth, footerButtonHeight), true))
    {
        for (size_t i = 0; i < emus.size() && i < mLaunchEdits.size(); ++i)
        {
            emus[i].exePath      = emus[i].key == "mednafen" ? ResolveMednafenExe(mLaunchEdits[i].exe)
                                                             : std::string(mLaunchEdits[i].exe);
            emus[i].argsTemplate = mLaunchEdits[i].args;
            emus[i].workDir      = mLaunchEdits[i].workDir;
        }
        mLauncher.Select(mLaunchSelectedEdit);
        mLauncher.SetSetDataDirOnLaunch(mLaunchSetDataDirEdit);
        RefreshLaunchValidation();
        mSettingsDirty = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    ImGui::PopFont();
    ImGui::PopStyleVar(4);
}

// Stop the emulator SE started, if any, and -- when it was the live source -- drop the (now-dead)
// connection so the next launch reconnects to the new game. Shared by Launch and Test Launch, so every
// way of starting an emulator hands ownership over the same way. False, with the reason in the status
// line, when the emulator would not exit: it is still running and still ours, so nothing is torn down and
// the caller must not launch a replacement.
bool App::StopOwnedEmulator(IPlatform& platform)
{
    if (!mbLaunchedEmulator) return true;
    // Disconnect first, releasing held input, so the emulator is not stopped mid-exchange and nothing
    // reconnects to it while it closes. The relaunch re-arms the connection for the new one.
    if (mSource.type == SourceType::Live)
    {
        mController.ClearAll();
        SendInput(0);
        CloseData();
    }
    std::string error;
    if (!platform.StopEmulator(&error))
    {
        mOperationStatus = error;
        mOperationError = true;
        mLog.Error(error);
        return false;
    }
    mbLaunchedEmulator = false;
    return true;
}

// Start the current emulator + ROM: resolve exe + args (+ working dir) and hand them to
// the platform, auto-connecting live so the app latches on once the emulator is up.
bool App::LaunchSession(IPlatform& platform, const std::string& romOverride)
{
    // Revalidate immediately before the side effect as files may have changed
    // since the cached toolbar state was refreshed.
    RefreshLaunchValidation();
    if (!mLaunchValidation.valid)
    {
        mOperationStatus = mLaunchValidation.message;
        mOperationError = true;
        mLog.Error(mLaunchValidation.message);
        return false;
    }
    const EmulatorSpec* sel = mLauncher.Selected();
    if (!sel) return false;
    const std::string rom = romOverride.empty() ? mLauncher.Rom() : romOverride;

    // Relaunch: if SE already started an emulator, stop it before launching again so the new
    // game replaces it instead of leaving the old emulator running beside a second instance.
    const bool replaced = mbLaunchedEmulator;
    if (!StopOwnedEmulator(platform)) return false;

    // The arguments go to the emulator as an argv, never through a shell: the template is split first and
    // the ROM path filled in after, so a title with a quote or a `$` in it is still one argument. The ROM
    // and BIOS are made absolute here, against the directory they were validated in: the emulator starts
    // in its own folder, where a relative "disc.cue" would name a different file.
    std::vector<std::string> argv = BuildLaunchArgv(sel->argsTemplate, AbsolutePath(rom), AbsolutePath(sel->biosPath));
    // Force the Saturn control pad + SE's own key bindings onto Mednafen at launch, so its
    // input matches SE without anyone touching Mednafen's remap UI. Prepended (not baked
    // into the user-editable args template) and passed as command-line setting overrides,
    // which take precedence over mednafen.cfg — so it also survives a config wipe.
    if (sel->key == "mednafen")
    {
        const std::vector<std::string> overrides = SplitCommandLine(mController.MednafenPort1Args());
        argv.insert(argv.begin(), overrides.begin(), overrides.end());
        // Read the BIOS from the folder the launch check looked in. Left alone, macOS/Linux Mednafen
        // reads ~/.mednafen/firmware instead, so a BIOS placed beside the emulator (as a release's
        // mednafen-se/ folder asks) would pass the check and then not be found.
        // Absolute, like the exe the platform launches: a relative "emu/firmware" would be resolved again
        // against Mednafen's own base directory.
        const std::string firmwareDir = MednafenFirmwareDir(AbsolutePath(sel->exePath));
        if (!firmwareDir.empty()) argv.insert(argv.begin(), {"-filesys.path_firmware", firmwareDir});
    }
    const char* wd = sel->workDir.empty() ? nullptr : sel->workDir.c_str();
    std::string launchError;
    const bool ok = platform.LaunchEmulator(sel->exePath.c_str(), argv, wd, &launchError);
    if (!ok)
    {
        mLog.Error("Failed to launch " + sel->exePath + (launchError.empty() ? std::string() : ": " + launchError));
        mOperationStatus = "Failed to launch " + sel->label + "."
                           + (launchError.empty() ? std::string() : " " + launchError);
        mOperationError = true;
        return false;
    }
    mbLaunchedEmulator = true;   // SE owns this emulator process now (for relaunch)
    mLaunchStartedAt = ImGui::GetTime();
    mLog.Info((replaced ? "Closed the running emulator and launched " : "Launched ") + sel->label +
              (rom.empty() ? std::string() : " with " + PathBasename(rom)));
    // Follow the ROM with its containing folder. Data search can then scan companion files
    // as well as the disc image itself.
    if (mLauncher.SetDataDirOnLaunch() && mDataDir.empty() && !rom.empty())
    {
        mDataDir = PathDirectory(rom);
#ifdef SE_ENABLE_LIVE
        ClearLocateResults(std::string());
#endif
        mLog.Info("Data Directory set to the ROM folder: " + mDataDir);
    }
    if (ShouldAutoConnectAfterLaunch(sel->key, mSource.type) &&
        !mbHasData && !mContext)
    {
        // Never replace a loaded dump or an existing live connection automatically.
        // A Mednafen launch arms the background connection poll.
        EnableLiveAutoConnect(nullptr);   // no-op off SE_ENABLE_LIVE
    }
    else if (mSource.type == SourceType::Live && mbLiveSource)
    {
        // The live source is still open, waiting for an emulator on its endpoint (the one it was attached to
        // exited): it attaches to this one by itself.
        mOperationStatus = "Launched " + sel->label + ". The open live connection attaches to it.";
        mOperationError = false;
    }
    else if (ShouldAutoConnectAfterLaunch(sel->key, SourceType::None) && (mbHasData || mContext))
    {
        // Not connecting is deliberate (a launch never displaces what is open), but say so: it
        // otherwise looks like the connection failed.
        mOperationStatus = "Launched " + sel->label + ". A source is open, so it was not replaced: "
                           "use Session > Source > Connect to Emulator (live) to switch.";
        mOperationError = false;
        mLog.Info(mOperationStatus);
    }
    else
    {
        mOperationStatus = "Launched " + sel->label + ".";
        mOperationError = false;
    }
    mSettingsDirty = true;
    return true;
}

// Resolve a command's palette (CLUT for LUT-16, else the CRAM sub-palette for bank
// modes). Returns SE_ERR_UNSUPPORTED for direct RGB555 (no palette). Shared by the
// Palette Viewer and texture export.
se_result App::PaletteOf(const se_command& cmd, se_palette* pal)
{
    if (cmd.color_mode == SE_COLOR_RGB555)
        return SE_ERR_UNSUPPORTED;
    if (cmd.color_mode == SE_COLOR_LUT_16)
        return se_decode_palette(mContext, cmd.clut_address, pal);
    return se_decode_bank_palette(mContext, cmd.palette_bank, cmd.color_mode, pal);
}

// Draw a grid of palette swatches with per-swatch hover (index / raw / RGB), and a
// double-click that reveals the palette's bytes in Memory and, for bank palettes, Color RAM.
// Swatch size adapts so a 256-colour bank still fits.
void App::DrawPaletteSwatches(const se_palette& pal, uint32_t baseAddress)
{
    if (pal.count == 0)
    {
        ImGui::TextDisabled("  (empty)");
        return;
    }
    const int cols = (pal.count <= 16) ? 8 : 16;
    const float sw = (pal.count <= 16) ? 26.0f : (pal.count <= 64 ? 18.0f : 12.0f);
    const int rows = (pal.count + cols - 1) / cols;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    for (uint16_t i = 0; i < pal.count; ++i)
    {
        const int cx = i % cols;
        const int cy = i / cols;
        const ImVec2 a(origin.x + cx * sw, origin.y + cy * sw);
        const ImVec2 b(a.x + sw - 2.0f, a.y + sw - 2.0f);
        const se_palette_entry& e = pal.entries[i];
        dl->AddRectFilled(a, b, IM_COL32(e.r, e.g, e.b, 255));
        dl->AddRect(a, b, IM_COL32(0, 0, 0, 110));
    }

    // Reserve the grid area so a hovered swatch can show its details.
    ImGui::InvisibleButton("swatches", ImVec2(cols * sw, rows * sw));
    if (ImGui::IsItemHovered())
    {
        const ImVec2 m = ImGui::GetMousePos();
        const int cx = static_cast<int>((m.x - origin.x) / sw);
        const int cy = static_cast<int>((m.y - origin.y) / sw);
        const int idx = cy * cols + cx;
        if (cx >= 0 && cx < cols && idx >= 0 && idx < pal.count)
        {
            const se_palette_entry& e = pal.entries[idx];
            ImGui::BeginTooltip();
            ImGui::Text("#%d   raw 0x%04X", idx, e.raw);
            ImGui::Text("RGB  %d, %d, %d", e.r, e.g, e.b);
            if (baseAddress != 0)
                ImGui::Text("Double-click to view this palette at 0x%08X in %s.",
                            baseAddress,
                            baseAddress >= kCramBase && baseAddress < kCramBase + kCramSize
                                ? "Memory and Color RAM" : "the Memory panel");
            ImGui::EndTooltip();
        }

        // Match the Texture Viewer's double-click navigation. The grid is one item, not one
        // per swatch, so this targets the palette itself rather than the entry under the
        // cursor. Show the panel as well as jumping: several older call sites only call
        // GoTo, and the jump is invisible when the user has closed the Memory window.
        if (baseAddress != 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            mHexEditor.GoTo(baseAddress);
            mPanels.hexEditor = true;
            if (baseAddress >= kCramBase && baseAddress < kCramBase + kCramSize)
            {
                mCramPaletteOffset = baseAddress - kCramBase;
                mCramPaletteCount = pal.count;
                mNavigateToCramPalette = true;
                mPanels.colorRam = true;
            }
        }
    }
}

void App::DrawPaletteViewer()
{
    if (ImGui::Begin("Palette Viewer"))
    {
        se_command cmd;
        const bool haveCmd = mbHasData && mSelectedCommand >= 0 &&
            se_get_command(mContext, static_cast<size_t>(mSelectedCommand), &cmd) == SE_OK;

        if (!haveCmd)
        {
            ImGui::TextDisabled("Select a sprite to view its palette.");
        }
        else if (cmd.color_mode == SE_COLOR_RGB555)
        {
            ImGui::TextDisabled("Command #%u is direct RGB555 — no palette.", cmd.index);
        }
        else
        {
            se_palette pal = {};
            const se_result r = PaletteOf(cmd, &pal);
            if (r == SE_OK)
            {
                if (cmd.color_mode == SE_COLOR_LUT_16)
                    ImGui::Text("CLUT @0x%06X  —  %u entries", pal.clut_address, pal.count);
                else
                    ImGui::Text("CRAM bank 0x%X  —  %s  —  %u entries",
                                cmd.palette_bank, ColorModeName(cmd.color_mode), pal.count);
            }

            if (r == SE_OK)
            {
                // pal.clut_address is an offset into whichever memory the palette was
                // decoded from, so the region base depends on the colour mode. GoTo picks
                // the Memory panel's tab from the resulting bus address on its own.
                const uint32_t base = (cmd.color_mode == SE_COLOR_LUT_16)
                                          ? kVdp1VramBase + pal.clut_address
                                          : kCramBase + pal.clut_address;
                DrawPaletteSwatches(pal, base);
            }
            else
            {
                ImGui::TextDisabled("Palette decode failed (%d).", r);
            }
        }
    }
    ImGui::End();
}

static const char* VramKindName(se_vram_region_kind k)
{
    switch (k)
    {
    case SE_VRAM_TEXTURE:   return "Texture";
    case SE_VRAM_CLUT:      return "CLUT";
    case SE_VRAM_CMD_TABLE: return "Command Table";
    case SE_VRAM_GOURAUD:   return "Gouraud Table";
    default:                return "Other";
    }
}

void App::DrawVramMap()
{
    if (ImGui::Begin("VRAM Map (VDP1)"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded.");
        }
        else
        {
            const uint32_t kVramSize = 0x80000;   // 512 KiB
            const size_t count = se_vram_region_count(mContext);

            // Colour by region kind; legend mirrors these. Each block also gets a
            // dark outline (below) so abutting same-kind regions read as separate
            // items rather than one merged run.
            const ImU32 kOtherCol = IM_COL32(0x8A, 0x84, 0x50, 0xFF);  // olive
            auto kindColor = [&](se_vram_region_kind k) -> ImU32
            {
                switch (k)
                {
                case SE_VRAM_TEXTURE:   return ui::VramTexture();
                case SE_VRAM_CLUT:      return ui::VramClut();
                case SE_VRAM_CMD_TABLE: return ui::VramCmdTable();
                case SE_VRAM_GOURAUD:   return ui::VramGouraud();
                case SE_VRAM_OTHER:     return kOtherCol;
                default:                return ui::VramUnused();
                }
            };
            const ImU32 kBorderCol = ui::Color(IM_COL32(15, 15, 18, 255), IM_COL32(104,115,134,255));

            // Pre-pass: bytes referenced by active commands, as the union of all
            // classified regions. Regions arrive sorted by address, so a running
            // "covered up to" watermark counts overlapping blocks (shared textures,
            // abutting tables) once instead of double-counting their sizes.
            uint32_t usedBytes = 0, coverEnd = 0;
            for (size_t i = 0; i < count; ++i)
            {
                se_vram_region reg;
                if (se_get_vram_region(mContext, i, &reg) != SE_OK) continue;
                const uint32_t rStart = reg.address < kVramSize ? reg.address : kVramSize;
                const uint32_t rEnd = (reg.address + reg.size < kVramSize)
                                    ? reg.address + reg.size : kVramSize;
                if (rEnd > coverEnd)
                {
                    usedBytes += rEnd - (rStart > coverEnd ? rStart : coverEnd);
                    coverEnd = rEnd;
                }
            }
            const float usedPct = 100.0f * static_cast<float>(usedBytes) / kVramSize;
            ImGui::TextDisabled("%zu regions   -   %u bytes used  (%.1f%% of 512 KiB)",
                                count, usedBytes, usedPct);

            // --- Layout: the map fills all remaining space above a wrapping legend,
            // so it scales with the panel. A left gutter holds address labels. ---
            struct LegendItem { const char* name; se_vram_region_kind kind; };
            const LegendItem legend[] = {
                { "Texture", SE_VRAM_TEXTURE }, { "CLUT", SE_VRAM_CLUT },
                { "Cmd Table", SE_VRAM_CMD_TABLE }, { "Gouraud", SE_VRAM_GOURAUD },
                { "Unused", SE_VRAM_UNUSED }, { "Other", SE_VRAM_OTHER },
            };
            const float lineH   = ImGui::GetTextLineHeightWithSpacing();
            const float textH   = ImGui::GetTextLineHeight();
            const float swSize  = textH;               // swatch is one glyph tall
            const float itemGap = 14.0f;
            auto itemWidth = [&](const char* n)
            { return swSize + 6.0f + ImGui::CalcTextSize(n).x + itemGap; };

            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float fullW = avail.x;

            // How many rows the legend needs at this width (greedy pack).
            int legendRows = 1;
            {
                float lx = 0.0f;
                for (const LegendItem& it : legend)
                {
                    const float w = itemWidth(it.name);
                    if (lx > 0.0f && lx + w > fullW) { ++legendRows; lx = 0.0f; }
                    lx += w;
                }
            }
            const float legendH = legendRows * lineH;

            const float gutterW = ImGui::CalcTextSize("80000").x + 8.0f;
            const int   rows = 16;                       // each row = 32 KiB
            const uint32_t perRow = kVramSize / rows;
            const float mapW = fullW - gutterW;
            float mapH = avail.y - legendH - ImGui::GetStyle().ItemSpacing.y;
            if (mapH < 48.0f) mapH = 48.0f;              // stay usable in a tiny panel
            const float rowH = mapH / rows;

            const ImVec2 gut = ImGui::GetCursorScreenPos();     // gutter top-left
            const ImVec2 origin(gut.x + gutterW, gut.y);        // map top-left

            // One interactive item spanning the whole map+gutter block.
            ImGui::InvisibleButton("vrammap", ImVec2(fullW, mapH));
            const bool mapHovered = ImGui::IsItemHovered();
            const bool mapClicked = ImGui::IsItemClicked();

            // Byte address under the cursor (only when over the map, not the gutter).
            uint32_t hoverAddr = 0;
            bool hoverValid = false;
            if (mapHovered)
            {
                const ImVec2 m = ImGui::GetMousePos();
                const int row = static_cast<int>((m.y - origin.y) / rowH);
                if (m.x >= origin.x && row >= 0 && row < rows)
                {
                    float fx = (m.x - origin.x) / mapW;
                    if (fx < 0.0f) fx = 0.0f;
                    if (fx > 0.999f) fx = 0.999f;
                    hoverAddr = static_cast<uint32_t>(row * perRow + fx * perRow);
                    hoverValid = true;
                }
            }

            ImDrawList* dl = ImGui::GetWindowDrawList();
            // Background = the Unused colour, so gaps read as the "Unused" swatch.
            dl->AddRectFilled(origin, ImVec2(origin.x + mapW, origin.y + mapH),
                              kindColor(SE_VRAM_UNUSED));

            se_vram_region hoveredReg = {};
            bool haveHover = false;
            // Nearest command-owning region to the cursor, for a forgiving click:
            // texture blocks can be sub-pixel, so an exact hit is often impossible.
            uint32_t nearestRef = 0xFFFFFFFFu;
            uint32_t nearestDist = 0xFFFFFFFFu;
            // Row-slice rects (x0,y0,x1,y1) of the currently-selected command's
            // region(s), drawn on top after the fill pass so the selection outline
            // isn't overpainted.
            std::vector<ImVec4> selRects;
            for (size_t i = 0; i < count; ++i)
            {
                se_vram_region reg;
                if (se_get_vram_region(mContext, i, &reg) != SE_OK)
                {
                    continue;
                }
                const uint32_t end = reg.address + (reg.size ? reg.size : 1);
                const ImU32 col = kindColor(reg.kind);
                const bool isSelected = IsSelected(static_cast<int>(reg.ref_index));
                // A region can straddle rows; paint it row by row, outlining each
                // slice so neighbouring same-kind blocks read as distinct items.
                uint32_t a = reg.address;
                while (a < end && a < kVramSize)
                {
                    const int row = static_cast<int>(a / perRow);
                    const uint32_t rowEnd = (row + 1) * perRow;
                    const uint32_t b = end < rowEnd ? end : rowEnd;
                    const float x0 = origin.x + (a % perRow) / static_cast<float>(perRow) * mapW;
                    const float x1 = origin.x + ((b - 1) % perRow + 1) / static_cast<float>(perRow) * mapW;
                    const float y0 = origin.y + row * rowH;
                    const ImVec2 p0(x0, y0);
                    const ImVec2 p1(x1, y0 + rowH - 1.0f);
                    dl->AddRectFilled(p0, p1, col);
                    dl->AddRect(p0, p1, kBorderCol, 0.0f, 0, 1.0f);
                    if (isSelected)
                    {
                        selRects.push_back(ImVec4(p0.x, p0.y, p1.x, p1.y));
                    }
                    a = b;
                }
                if (hoverValid && !haveHover && hoverAddr >= reg.address && hoverAddr < end)
                {
                    hoveredReg = reg;
                    haveHover = true;
                }
                if (hoverValid && reg.ref_index != 0xFFFFFFFFu)
                {
                    const uint32_t dist = (hoverAddr < reg.address) ? reg.address - hoverAddr
                                        : (hoverAddr >= end)        ? hoverAddr - (end - 1)
                                                                    : 0u;
                    if (dist < nearestDist)
                    {
                        nearestDist = dist;
                        nearestRef = reg.ref_index;
                    }
                }
            }

            // Address labels + faint boundary lines every 128 KiB (0..0x80000).
            const ImU32 kLabelCol = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            const ImU32 kGridCol  = ui::Color(IM_COL32(255, 255, 255, 18), IM_COL32(36,43,54,28));
            for (uint32_t addr = 0; addr <= kVramSize; addr += 0x20000)
            {
                const float y = origin.y + (addr / static_cast<float>(kVramSize)) * mapH;
                dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + mapW, y), kGridCol, 1.0f);
                float ty = y - textH * 0.5f;
                if (addr == 0)         ty = y;
                if (addr == kVramSize) ty = y - textH;
                char lbl[12];
                std::snprintf(lbl, sizeof(lbl), "%05X", addr);
                dl->AddText(ImVec2(gut.x, ty), kLabelCol, lbl);
            }

            // Selection highlight: a bright, slightly-inflated outline so the block
            // for the sprite selected in VDP Output / the command list clearly pops.
            for (const ImVec4& r : selRects)
            {
                dl->AddRect(ImVec2(r.x - 1.0f, r.y - 1.0f),
                            ImVec2(r.z + 1.0f, r.w + 1.0f),
                            ui::SelectionOutline(), 0.0f, 0, 2.0f);
            }

            if (haveHover)
            {
                ImGui::BeginTooltip();
                ImGui::Text("0x%05X   (%u bytes)", hoveredReg.address, hoveredReg.size);
                ImGui::TextUnformatted(VramKindName(hoveredReg.kind));
                if (hoveredReg.ref_index != 0xFFFFFFFFu)
                {
                    ImGui::Text("Command #%u  (click to select in VDP Output)",
                                hoveredReg.ref_index);
                }
                ImGui::EndTooltip();
            }
            // Clicking anywhere in the map selects the nearest texture/command block,
            // which the VDP Output panel then highlights (via mSelectedCommand).
            if (mapClicked && nearestRef != 0xFFFFFFFFu)
            {
                SelectCommand(static_cast<int>(nearestRef), ImGui::GetIO().KeyShift);
                RevealSelectionInTables();
            }

            // Legend, wrapping to fit the panel width.
            auto swatch = [&](const char* name, se_vram_region_kind k)
            {
                ImDrawList* d = ImGui::GetWindowDrawList();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                d->AddRectFilled(p, ImVec2(p.x + swSize, p.y + swSize), kindColor(k));
                d->AddRect(p, ImVec2(p.x + swSize, p.y + swSize), kBorderCol, 0.0f, 0, 1.0f);
                ImGui::Dummy(ImVec2(swSize + 4.0f, swSize));
                ImGui::SameLine();
                ImGui::TextUnformatted(name);
            };
            float lx = 0.0f;
            for (size_t i = 0; i < IM_ARRAYSIZE(legend); ++i)
            {
                const float w = itemWidth(legend[i].name);
                if (i > 0)
                {
                    if (lx + w <= fullW) ImGui::SameLine(0.0f, itemGap);
                    else                 lx = 0.0f;   // wrap to a new row
                }
                swatch(legend[i].name, legend[i].kind);
                lx += w;
            }
        }
    }
    ImGui::End();
}

// One scrollable, click-to-select table of sprite references (used for both the
// texture and palette reference lists). Clicking a row selects that command.
void App::DrawReferenceList(const char* id, const std::vector<se_reference>& refs)
{
    if (refs.empty())
    {
        ImGui::TextDisabled("  (none)");
        return;
    }
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY;
    const size_t visRows = refs.size() < 8 ? refs.size() + 1 : 8;
    const ImVec2 size(0.0f, ImGui::GetTextLineHeightWithSpacing() * visRows);
    if (ImGui::BeginTable(id, 4, flags, size))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Cmd");
        ImGui::TableSetupColumn("Obj");
        ImGui::TableSetupColumn("Pos");
        ImGui::TableSetupColumn("Size");
        ImGui::TableHeadersRow();

        for (const se_reference& r : refs)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char label[24];
            std::snprintf(label, sizeof(label), "%u", r.command_index);
            const bool selected = IsSelected(static_cast<int>(r.command_index));
            if (ImGui::Selectable(label, selected, RowSelectableFlags(false)))
            {
                SelectCommand(static_cast<int>(r.command_index), ImGui::GetIO().KeyShift);
                RevealSelectionInTables();
            }
            ImGui::TableNextColumn();
            ImGui::Text("%u", r.object_number);
            ImGui::TableNextColumn();
            ImGui::Text("(%d, %d)", r.x, r.y);
            ImGui::TableNextColumn();
            ImGui::Text("%u x %u", r.width, r.height);
        }
        ImGui::EndTable();
    }
}

void App::DrawReferences()
{
    if (ImGui::Begin("References"))
    {
        se_command cmd;
        if (!mbHasData || mSelectedCommand < 0 ||
            se_get_command(mContext, static_cast<size_t>(mSelectedCommand), &cmd) != SE_OK)
        {
            ImGui::TextDisabled("Select a sprite to see what shares its texture or palette.");
        }
        else
        {
            // Sprites sharing this texture.
            const se_texture_ref ref = TextureRefOf(cmd);
            const size_t texTotal = se_references_of_texture(mContext, &ref, nullptr, 0);
            std::vector<se_reference> texRefs(texTotal);
            if (texTotal > 0)
            {
                se_references_of_texture(mContext, &ref, texRefs.data(), texRefs.size());
            }
            ImGui::SeparatorText("Shares this texture");
            ImGui::Text("Texture @0x%06X  —  %zu sprite(s)", cmd.texture_address, texTotal);
            DrawReferenceList("texrefs", texRefs);

            // Sprites sharing this palette (LUT mode only; bank palettes have no CLUT).
            if (cmd.color_mode == SE_COLOR_LUT_16)
            {
                const size_t palTotal = se_references_of_palette(mContext, cmd.clut_address, nullptr, 0);
                std::vector<se_reference> palRefs(palTotal);
                if (palTotal > 0)
                {
                    se_references_of_palette(mContext, cmd.clut_address, palRefs.data(), palRefs.size());
                }
                ImGui::SeparatorText("Shares this palette");
                ImGui::Text("CLUT @0x%06X  —  %zu sprite(s)", cmd.clut_address, palTotal);
                DrawReferenceList("palrefs", palRefs);
            }
        }
    }
    ImGui::End();
}

namespace
{
struct RegInfo { uint32_t off; const char* name; const char* desc; };

// Curated VDP2 registers (hardware byte offset -> name + one-line meaning). Covers display,
// layer enable, character/pattern control, plane/map, scroll, priorities, and color offsets —
// the fields a background-layer investigation reaches for.
const RegInfo kVdp2Regs[] = {
    {0x000,"TVMD",  "TV mode: display on/off, resolution, interlace."},
    {0x002,"EXTEN", "External signal enable (ext sync / latch)."},
    {0x004,"TVSTAT","TV status: field, blank, external-latch flags."},
    {0x006,"VRSIZE","VRAM size and VDP2 version."},
    {0x00E,"RAMCTL","VRAM/Color-RAM mode and bank partitioning."},
    {0x020,"BGON",  "Layer enable: which NBG/RBG backgrounds display."},
    {0x028,"CHCTLA","Character control for NBG0/NBG1 (colors, cell size, bitmap)."},
    {0x02A,"CHCTLB","Character control for NBG2/NBG3/RBG0."},
    {0x030,"PNCN0", "Pattern-name control for NBG0 (word size, flip, palette bits)."},
    {0x032,"PNCN1", "Pattern-name control for NBG1."},
    {0x034,"PNCN2", "Pattern-name control for NBG2."},
    {0x036,"PNCN3", "Pattern-name control for NBG3."},
    {0x03A,"PLSZ",  "Plane size for each background."},
    {0x03C,"MPOFN", "Map-address upper bits for NBG0-3."},
    {0x03E,"MPOFR", "Map-address upper bits for RBG0/RBG1."},
    {0x040,"MPABN0","NBG0 plane A/B map numbers."},
    {0x042,"MPCDN0","NBG0 plane C/D map numbers."},
    {0x044,"MPABN1","NBG1 plane A/B map numbers."},
    {0x046,"MPCDN1","NBG1 plane C/D map numbers."},
    {0x048,"MPABN2","NBG2 plane A/B map numbers."},
    {0x04A,"MPCDN2","NBG2 plane C/D map numbers."},
    {0x04C,"MPABN3","NBG3 plane A/B map numbers."},
    {0x04E,"MPCDN3","NBG3 plane C/D map numbers."},
    {0x070,"SCXIN0","NBG0 horizontal scroll (integer part)."},
    {0x074,"SCYIN0","NBG0 vertical scroll (integer part)."},
    {0x080,"SCXIN1","NBG1 horizontal scroll (integer part)."},
    {0x084,"SCYIN1","NBG1 vertical scroll (integer part)."},
    {0x090,"SCXN2", "NBG2 horizontal scroll."},
    {0x092,"SCYN2", "NBG2 vertical scroll."},
    {0x094,"SCXN3", "NBG3 horizontal scroll."},
    {0x096,"SCYN3", "NBG3 vertical scroll."},
    {0x0C0,"WPSX0", "Window 0 start X."},
    {0x0C2,"WPSY0", "Window 0 start Y."},
    {0x0C4,"WPEX0", "Window 0 end X."},
    {0x0C6,"WPEY0", "Window 0 end Y."},
    {0x0C8,"WPSX1", "Window 1 start X."},
    {0x0CA,"WPSY1", "Window 1 start Y."},
    {0x0CC,"WPEX1", "Window 1 end X."},
    {0x0CE,"WPEY1", "Window 1 end Y."},
    {0x0D0,"WCTLA", "Window control for NBG0/NBG1."},
    {0x0D2,"WCTLB", "Window control for NBG2/NBG3."},
    {0x0D4,"WCTLC", "Window control for RBG0 and sprites."},
    {0x0D6,"WCTLD", "Window control for rotation-param and color calc."},
    {0x0D8,"LWTA0U","Line-window table address, window 0 (upper)."},
    {0x0DA,"LWTA0L","Line-window table address, window 0 (lower)."},
    {0x0DC,"LWTA1U","Line-window table address, window 1 (upper)."},
    {0x0DE,"LWTA1L","Line-window table address, window 1 (lower)."},
    {0x0E0,"SPCTL", "Sprite control: sprite type, palette, priority source."},
    {0x0E4,"CRAOFA","Color-RAM address offset for NBG0-3."},
    {0x0E6,"CRAOFB","Color-RAM address offset for RBG0 and sprites."},
    {0x0EC,"CCCTL", "Color-calculation control: which layers blend."},
    {0x0F0,"PRISA", "Sprite priority for register pairs 0/1."},
    {0x0F2,"PRISB", "Sprite priority for register pairs 2/3."},
    {0x0F4,"PRISC", "Sprite priority for register pairs 4/5."},
    {0x0F6,"PRISD", "Sprite priority for register pairs 6/7."},
    {0x0F8,"PRINA", "Priority for NBG0 and NBG1."},
    {0x0FA,"PRINB", "Priority for NBG2 and NBG3."},
    {0x0FC,"PRIR",  "Priority for RBG0."},
    {0x100,"CCRSA", "Color-calc ratio for sprites (0/1)."},
    {0x108,"CCRNA", "Color-calc ratio for NBG0/NBG1."},
    {0x10A,"CCRNB", "Color-calc ratio for NBG2/NBG3."},
};

// VDP1 control/status registers.
const RegInfo kVdp1Regs[] = {
    {0x00,"TVMR", "TV mode: VDP1 resolution and bit depth."},
    {0x02,"FBCR", "Frame-buffer change mode and access."},
    {0x04,"PTMR", "Plot trigger: when a draw pass starts."},
    {0x06,"EWDR", "Erase/write data — the framebuffer erase fill color."},
    {0x08,"EWLR", "Erase/write upper-left coordinate."},
    {0x0A,"EWRR", "Erase/write lower-right coordinate."},
    {0x0C,"ENDR", "Force-terminate the current draw."},
    {0x10,"EDSR", "Draw-end status (current/last pass done)."},
    {0x12,"LOPR", "Address of the last processed command."},
    {0x14,"COPR", "Address of the command being processed now."},
    {0x16,"MODR", "Mode / version status."},
};

const char* ColorNumName(uint32_t c)
{
    switch (c)
    {
    case 0:  return "16 colors";
    case 1:  return "256 colors";
    case 2:  return "2048 colors";
    case 3:  return "32,768 (RGB555)";
    default: return "16.7M (RGB888)";
    }
}

// Comma-join the names of the bits set in [base, base+count) of v, or "(none)". Used by the
// layer-enable (BGON) and color-calculation (CCCTL) register decoders.
std::string JoinFlags(uint16_t v, int base, int count, const char* const* names)
{
    std::string s;
    for (int i = 0; i < count; ++i)
        if (v & (1u << (base + i))) { if (!s.empty()) s += ", "; s += names[i]; }
    return s.empty() ? std::string("(none)") : s;
}

// Append a newline-separated "<name> priority: N" line (marking 0 as hidden). For PRINA/B/R.
void AppendPriority(std::string& s, const char* name, unsigned pr)
{
    char b[64];
    std::snprintf(b, sizeof b, "%s%s priority: %u%s",
                  s.empty() ? "" : "\n", name, pr, pr ? "" : "  (hidden)");
    s += b;
}

// A raw 16-bit-in-nibbles line, always appended so hovering any value shows the bit pattern.
std::string BitsLine(uint16_t v)
{
    char s[24];
    int p = 0;
    for (int i = 15; i >= 0; --i)
    {
        s[p++] = (v >> i) & 1 ? '1' : '0';
        if (i && (i % 4) == 0) s[p++] = ' ';
    }
    s[p] = '\0';
    return std::string("Bits: ") + s;
}

// Decode a VDP2 register value into the effect it currently has. Field extraction matches the
// Core compositor (Vdp2Compositor.cpp / Context.h) so the tooltip agrees with what SE renders.
// Returns "" for registers without a specific decoder (caller then shows just the bit pattern).
std::string DecodeVdp2RegValue(uint32_t off, uint16_t v)
{
    char b[320];
    switch (off)
    {
    case 0x000: {   // TVMD
        const uint32_t hres = v & 0x7;
        int w = (hres & 0x1) ? 352 : 320; if (hres & 0x2) w *= 2;
        static const int vr[4] = { 224, 240, 256, 256 };
        int h = vr[(v >> 4) & 0x3];
        const int lsmd = (v >> 6) & 0x3;
        const char* il = lsmd == 0 ? "non-interlace" : lsmd == 2 ? "single-density interlace"
                        : lsmd == 3 ? "double-density interlace" : "(reserved)";
        std::snprintf(b, sizeof b,
            "Display: %s\nResolution: %dx%d\nInterlace: %s",
            (v & 0x8000) ? "ON" : "OFF (blanked)", w, h, il);
        return b;
    }
    case 0x00E: {   // RAMCTL
        const int crmd = (v >> 12) & 0x3;
        const char* cm = crmd == 1 ? "RGB555, 2048 colors"
                       : crmd == 2 ? "RGB888, 1024 colors" : "RGB555, 1024 colors";
        std::snprintf(b, sizeof b, "Color RAM mode: %s", cm);
        return b;
    }
    case 0x020: {   // BGON
        static const char* names[6] = { "NBG0", "NBG1", "NBG2", "NBG3", "RBG0", "RBG1" };
        std::string s = "Layers enabled: " + JoinFlags(v, 0, 6, names);
        if (v & 0x1F00)   // any NnTPON bit (8-12): transparent-code-shown layers
            s += "\nTransparent code shown (opaque) on: " + JoinFlags(v, 8, 5, names);
        return s;
    }
    case 0x028:     // CHCTLA (NBG0 / NBG1)
        std::snprintf(b, sizeof b,
            "NBG0: %s, %s, %s\nNBG1: %s, %s, %s",
            ColorNumName((v & 0x0070) >> 4), (v & 0x0002) ? "bitmap" : "tiles",
            (v & 0x0001) ? "2x2-cell chars" : "1x1-cell chars",
            ColorNumName((v & 0x3000) >> 12), (v & 0x0200) ? "bitmap" : "tiles",
            (v & 0x0100) ? "2x2-cell chars" : "1x1-cell chars");
        return b;
    case 0x02A:     // CHCTLB (NBG2 / NBG3 / RBG0)
        std::snprintf(b, sizeof b,
            "NBG2: %s, %s\nNBG3: %s, %s\nRBG0: %s",
            (v & 0x0002) ? "256 colors" : "16 colors", (v & 0x0001) ? "2x2-cell" : "1x1-cell",
            (v & 0x0020) ? "256 colors" : "16 colors", (v & 0x0010) ? "2x2-cell" : "1x1-cell",
            ColorNumName((v & 0x7000) >> 12));
        return b;
    case 0x03A: {   // PLSZ
        static const char* sz[4] = { "1x1 page", "2x1 pages", "(reserved)", "2x2 pages" };
        std::snprintf(b, sizeof b, "NBG0 plane: %s\nNBG1 plane: %s\nNBG2 plane: %s\nNBG3 plane: %s",
            sz[v & 3], sz[(v >> 2) & 3], sz[(v >> 4) & 3], sz[(v >> 6) & 3]);
        return b;
    }
    case 0x0E0:     // SPCTL
        std::snprintf(b, sizeof b, "Sprite type: %u\nSprite color: %s",
            v & 0xF, (v & 0x0020) ? "RGB (direct)" : "palette");
        return b;
    case 0x0EC: {   // CCCTL
        static const char* names[6] = { "NBG0", "NBG1", "NBG2", "NBG3", "RBG0", "sprite" };
        std::string s = "Color calculation on: " + JoinFlags(v, 0, 6, names);
        s += (v & 0x0100) ? "\nMode: additive blend" : "\nMode: ratio blend";
        return s;
    }
    case 0x0F8: {   // PRINA
        std::string s; AppendPriority(s, "NBG0", v & 0x7); AppendPriority(s, "NBG1", (v >> 8) & 0x7);
        return s;
    }
    case 0x0FA: {   // PRINB
        std::string s; AppendPriority(s, "NBG2", v & 0x7); AppendPriority(s, "NBG3", (v >> 8) & 0x7);
        return s;
    }
    case 0x0FC: {   // PRIR
        std::string s; AppendPriority(s, "RBG0", v & 0x7);
        return s;
    }
    case 0x070: case 0x080: case 0x090: case 0x094:   // SCX* (X scroll, integer part)
        std::snprintf(b, sizeof b, "Horizontal scroll: %u px", v & 0x7FF);
        return b;
    case 0x074: case 0x084: case 0x092: case 0x096:   // SCY* (Y scroll, integer part)
        std::snprintf(b, sizeof b, "Vertical scroll: %u px", v & 0x7FF);
        return b;
    default:
        return "";
    }
}

// Decode a VDP1 control/status register value. VDP1 draw state lives in the command table;
// these registers configure the framebuffer + plot engine. Fields per the Sega VDP1 manual.
std::string DecodeVdp1RegValue(uint32_t off, uint16_t v)
{
    char b[320];
    switch (off)
    {
    case 0x00:      // TVMR
        std::snprintf(b, sizeof b,
            "Frame buffer: %s\nRotation: %s\nTV standard: %s\nV-Blank erase (VBE): %s",
            (v & 0x1) ? "8 bits/pixel" : "16 bits/pixel",
            (v & 0x2) ? "enabled" : "off",
            (v & 0x4) ? "HDTV (31 kHz)" : "normal TV",
            (v & 0x8) ? "on" : "off");
        return b;
    case 0x02: {    // FBCR
        static const char* chg[4] = { "automatic (1-cycle)", "manual erase",
                                      "manual change", "manual erase & change" };
        std::snprintf(b, sizeof b, "Frame-buffer change: %s", chg[v & 0x3]);
        return b;
    }
    case 0x04: {    // PTMR
        static const char* ptm[4] = { "idle (no automatic draw)",
                                      "start on frame change (V-Blank)",
                                      "start immediately", "(reserved)" };
        std::snprintf(b, sizeof b, "Plot trigger: %s", ptm[v & 0x3]);
        return b;
    }
    case 0x10:      // EDSR
        std::snprintf(b, sizeof b,
            "Current frame draw ended (CEF): %s\nPrevious frame draw ended (BEF): %s",
            (v & 0x2) ? "yes" : "no", (v & 0x1) ? "yes" : "no");
        return b;
    case 0x12:      // LOPR
        std::snprintf(b, sizeof b, "Last processed command @ 0x%05X in VDP1 VRAM",
                      static_cast<unsigned>(v) * 8u);
        return b;
    case 0x14:      // COPR
        std::snprintf(b, sizeof b, "Command being processed @ 0x%05X in VDP1 VRAM",
                      static_cast<unsigned>(v) * 8u);
        return b;
    case 0x16:      // MODR
        std::snprintf(b, sizeof b, "VDP1 version: %u", (v >> 12) & 0xF);
        return b;
    default:
        return "";
    }
}

void DrawRegTable(const char* id, const RegInfo* regs, size_t count,
                  uint16_t (*read)(se_context*, uint32_t), se_context* ctx,
                  std::string (*decode)(uint32_t, uint16_t))
{
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable(id, 3, flags, ImVec2(0, 0)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Reg");
        ImGui::TableSetupColumn("Addr");
        ImGui::TableSetupColumn("Value");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < count; ++i)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(regs[i].name);
            HoverHelp(regs[i].desc);   // what the register is for
            ImGui::TableNextColumn();
            ImGui::Text("0x%03X", regs[i].off);
            ImGui::TableNextColumn();
            const uint16_t value = read(ctx, regs[i].off);
            ImGui::Text("0x%04X", value);
            // Value tooltip: what this value currently does (decoded fields), plus the raw bits.
            // Built only for the hovered row, so the per-value strings never allocate otherwise.
            if (g_tooltipsEnabled && ImGui::IsItemHovered())
            {
                std::string decoded = decode(regs[i].off, value);
                if (!decoded.empty()) decoded += "\n\n";
                decoded += BitsLine(value);
                ImGui::SetTooltip("%s", decoded.c_str());
            }
        }
        ImGui::EndTable();
    }
}
}  // namespace

// The "SH-2" tab of the Registers panel: one CPU's whole register file. Read-only -- the
// host ABI exposes se_get_sh2_regs but no write path, so unlike the Memory panel there is
// nothing to type over here. Values are actionable instead: the context menu sends one to
// the Memory or Assembly panel, which is what you actually want from R15 or an argument
// register holding a pointer.
void App::DrawSh2Registers()
{
    const char* kCpus[] = { "Master SH-2", "Slave SH-2" };
    ImGui::SetNextItemWidth(140.0f);
    ImGui::Combo("##sh2regcpu", &mRegSh2Cpu, kCpus, 2);

    se_sh2_regs regs = {};
    if (!mContext || se_get_sh2_regs(mContext, mRegSh2Cpu, &regs) != SE_OK)
    {
        ImGui::TextDisabled("No registers for this CPU.");
        return;
    }

    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("sh2regs", 3, flags, ImVec2(0, 0))) return;

    // The fixed columns' starting widths come from the text they hold, not from pixels: a pixel
    // width sized for one font clips "0x0605E108" under a larger font or a UI scale. The
    // user can still drag them wider or narrower (Resizable); ImGui keeps that width.
    const Sh2RegField* table = Sh2RegTable();
    float regWidth = ImGui::CalcTextSize("Reg").x;
    for (int i = 0; i < kSh2RegCount; ++i)
        regWidth = std::max(regWidth, ImGui::CalcTextSize(table[i].name).x);
    const float valueWidth = std::max(ImGui::CalcTextSize("0x00000000").x, ImGui::CalcTextSize("Value").x);
    const float cellPad = ImGui::GetStyle().CellPadding.x * 2.0f;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Reg", ImGuiTableColumnFlags_WidthFixed, regWidth + cellPad);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, valueWidth + cellPad);
    ImGui::TableSetupColumn("Notes", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (int i = 0; i < kSh2RegCount; ++i)
    {
        const uint32_t value = Sh2RegValue(regs, i);
        ImGui::TableNextRow();
        ImGui::PushID(i);

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(table[i].name);
        HoverHelp(table[i].desc);

        ImGui::TableNextColumn();
        ImGui::Text("0x%08X", value);
        // The value cell carries the context menu, so right-clicking the number acts on
        // that number rather than on whatever the row as a whole would mean. There is no
        // row Selectable here, so none of the AllowOverlap care the Command List needs
        // applies (PanelWidgets.h); both facts are pinned in PanelInteractionTests.
        if (ImGui::BeginPopupContextItem("regmenu"))
        {
            if (ImGui::MenuItem("View in Memory"))
            { mHexEditor.GoTo(value); mPanels.hexEditor = true; }
            if (ImGui::MenuItem("Go to in Disassembly"))
            { mAssemblyPanel.GoTo(mRegSh2Cpu, value); mPanels.assembly = true; }
#if SE_ENABLE_DECOMPILER
            if (i == kSh2RegPc && ImGui::MenuItem("Decompile"))
            {
                mDecompilerPanel.ShowFunctionContaining(mRegSh2Cpu, value);
                mPanels.decompiler = true;
            }
#endif
            if (ImGui::MenuItem("Add to Watch"))
                AddAddressWatch(table[i].name, value, WatchType::Pointer);
            ImGui::EndPopup();
        }

        // Notes: SR gets its flags; anything landing in captured memory is almost always a
        // pointer, so name the region; otherwise show the signed value, which is what a
        // counter or an index actually is. MACH/MACL are arithmetic results that can hold
        // any bit pattern, so they are never read as pointers however they happen to land.
        ImGui::TableNextColumn();
        const bool neverPointer = (i == kSh2RegSr || i == kSh2RegMach || i == kSh2RegMacl);
        const char* region = neverPointer ? nullptr : SaturnRegionName(value);
        if (i == kSh2RegSr)
        {
            ImGui::TextUnformatted(Sh2SrSummary(value).c_str());
            if (g_tooltipsEnabled && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Sh2SrDetail(value).c_str());
        }
        else if (region)
        {
            ImGui::TextDisabled("-> %s", region);
        }
        else
        {
            ImGui::Text("%d", static_cast<int32_t>(value));
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void App::DrawRegisters()
{
    // Same one-shot as the Call Stack's: a halt asked for this panel, so bring it to the
    // front of its tab group once, then let the user move off it freely.
    if (mFocusRegisters) ImGui::SetNextWindowFocus();
    mFocusRegisters = false;
    if (ImGui::Begin("Registers"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded.");
        }
        else if (ImGui::BeginTabBar("regtabs"))
        {
            if (ImGui::BeginTabItem("VDP2"))
            {
                if (se_has_vdp2_registers(mContext))
                {
                    DrawRegTable("vdp2regs", kVdp2Regs,
                                 sizeof(kVdp2Regs) / sizeof(kVdp2Regs[0]),
                                 se_get_vdp2_register, mContext, DecodeVdp2RegValue);
                }
                else
                {
                    ImGui::TextDisabled("This source doesn't provide VDP2 registers.");
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("VDP1"))
            {
                if (se_has_vdp1_registers(mContext))
                {
                    DrawRegTable("vdp1regs", kVdp1Regs,
                                 sizeof(kVdp1Regs) / sizeof(kVdp1Regs[0]),
                                 se_get_vdp1_register, mContext, DecodeVdp1RegValue);
                }
                else
                {
                    ImGui::TextDisabled("This source doesn't provide VDP1 registers");
                    ImGui::TextDisabled("(most VDP1 draw state lives in the command table).");
                }
                ImGui::EndTabItem();
            }
            // SH-2 sits alongside the VDP register tabs: same panel, same read-only
            // "what does the hardware hold right now" job, different chip.
            // Consumed whether or not the tab opens, so a halt selects it once and the
            // user's own tab choice sticks for the rest of the halt.
            const ImGuiTabItemFlags sh2Flags =
                mSelectSh2RegTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            mSelectSh2RegTab = false;
            if (ImGui::BeginTabItem("SH-2", nullptr, sh2Flags))
            {
                if (se_has_sh2_regs(mContext))
                {
                    DrawSh2Registers();
                }
                else
                {
                    ImGui::TextDisabled("This source doesn't provide SH-2 registers.");
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

// The "Sound (SCSP)" panel: one row per SCSP voice, showing what's playing (envelope phase +
// level), the sample (format, addresses, loop), pitch, volume and pan. Fed by the live driver's
// decoded 32-slot block (v14); empty on savestates / a server without the sound tap. Per-voice
// Play/Export land in later stages. Each SA cell cross-links to the Sound RAM hex tab.
// Decode a voice's sample from sound RAM into 16-bit mono PCM. LEA is 16-bit, so a voice is
// at most 65535 samples. Returns the frame count and the voice's natural rate.
int App::DecodeSlotSample(int slot, std::vector<int16_t>& out, uint32_t& rate)
{
    out.assign(65536, 0);
    rate = 44100;
    int frames = se_decode_scsp_sample(mContext, slot, out.data(),
                                       static_cast<int>(out.size()), &rate);
    if (frames < 0) frames = 0;
    out.resize(static_cast<size_t>(frames));
    // The natural rate is kept as is, even where it is outside what an audio device accepts
    // (OCT/FNS spans about 1 kHz to 350 kHz): export and the frame mix need the true pitch.
    // Only a failed decode has no rate, and PlaySound resamples for the device.
    if (rate == 0) rate = 44100;
    return frames;
}

// Decode a voice's sample and save it as a .wav via the platform save dialog.
void App::ExportSound(IPlatform& platform, int slot)
{
    std::vector<int16_t> pcm;
    uint32_t rate = 44100;
    const int frames = DecodeSlotSample(slot, pcm, rate);
    if (frames <= 0)
    {
        return;
    }
    const std::vector<uint8_t> wav =
        BuildWav(pcm.data(), static_cast<size_t>(frames), static_cast<int>(rate), 1);
    char name[32];
    std::snprintf(name, sizeof(name), "sound_slot%02d.wav", slot);
    if (!ReportSave(platform.SaveFile(name, wav.data(), wav.size()), name, &platform))
    {
        return;   // nothing on disk, so nothing to describe
    }
    // The .wav itself cannot carry the caveat, and the tooltip is gone by the time the file is
    // in a folder, so the log keeps the record of what was exported.
    char note[224];
    std::snprintf(note, sizeof(note),
                  "Exported voice %d as %s: %d frames at %u Hz. Sound RAM read as PCM; envelope "
                  "and effects not applied, and not bit-accurate for a noise/zero or SBCTL voice.",
                  slot, name, frames, rate);
    mLog.Info(note);
}

// Decode a voice's sample and preview it through the platform's audio output (at its natural
// pitch). No-op when the build has no audio backend.
// Add a watch on 'addr' named "<prefix>_<addr>" and bring the Watch panel forward. The
// three places that offer this (RAM search hits, a call-stack frame's stack pointer, an
// SH-2 register) all want the same expression spelling, so it lives in one place.
void App::AddAddressWatch(const char* prefix, uint32_t addr, WatchType type)
{
    char name[48];
    std::snprintf(name, sizeof name, "%s_%08X", prefix, addr);
    char expr[16];
    std::snprintf(expr, sizeof expr, "%08X", addr);
    mWatchPanel.AddWatch(name, expr, type);
    mPanels.watch = true;
}

void App::PlaySound(IPlatform& platform, int slot)
{
    std::vector<int16_t> pcm;
    uint32_t rate = 44100;
    const int frames = DecodeSlotSample(slot, pcm, rate);
    if (frames <= 0) return;
    if (rate >= static_cast<uint32_t>(kAudioMinRate) &&
        rate <= static_cast<uint32_t>(kAudioMaxRate))
    {
        platform.PlayAudio(pcm.data(), static_cast<size_t>(frames), static_cast<int>(rate), 1);
        return;
    }
    // A valid pitch the device cannot take directly: resample, which keeps pitch and length.
    std::vector<int16_t> dev;
    ScspResampleMono(pcm.data(), static_cast<size_t>(frames), rate, 44100, dev);
    if (!dev.empty()) platform.PlayAudio(dev.data(), dev.size(), 44100, 1);
}

// Mix every voice sounding this frame into one stereo preview and play it. The per-voice
// Play answers "what is this sample"; this answers "what is this moment made of" -- which
// voices are carrying the music, which are effects, how they sit against each other.
// Static reconstruction, not the emulator's output: see ScspMix.h.
void App::PlaySoundFrame(IPlatform& platform)
{
    se_scsp_slot slots[SE_SCSP_SLOT_COUNT];
    const int n = mbHasData ? se_get_scsp_slots(mContext, slots) : 0;
    if (n <= 0) return;

    // ScspMixVoice only points at its samples, so the decoded buffers have to outlive the
    // mix. They are collected first and the pointers bound afterwards (below), so nothing
    // depends on the vector never reallocating.
    std::vector<std::vector<int16_t>> pcm;
    std::vector<ScspMixVoice> mix;
    pcm.reserve(static_cast<size_t>(n));
    mix.reserve(static_cast<size_t>(n));

    for (int i = 0; i < n; ++i)
    {
        const se_scsp_slot& s = slots[i];
        if (!s.active || s.loop_end == 0) continue;

        std::vector<int16_t> samples;
        uint32_t rate = 44100;
        const int frames = DecodeSlotSample(i, samples, rate);
        if (frames <= 0) continue;

        pcm.push_back(std::move(samples));
        ScspMixVoice v;
        v.frames = pcm.back().size();
        v.rate = rate;
        v.egLevel = s.eg_level;
        v.totalLevel = s.total_level;
        v.directLevel = s.direct_level;
        v.directPan = s.direct_pan;
        v.loopMode = s.loop_mode;
        v.loopStart = s.loop_start;
        v.loopEnd = s.loop_end;
        mix.push_back(v);
    }
    if (mix.empty())
    {
        mLog.Info("Play Frame: nothing audible on this frame.");
        return;
    }

    // pcm is final now, so its buffers will not move again.
    for (size_t i = 0; i < mix.size(); ++i) mix[i].pcm = pcm[i].data();

    std::vector<int16_t> out;
    int peak = 0;
    const size_t frames = ScspMixVoices(mix.data(), mix.size(), kFrameMixRate,
                                        kFrameMixMaxFrames, out, &peak);
    if (frames == 0) return;

    // The mix is normalised, so report the frame's true level separately -- that is what
    // says whether this was a loud moment or a near-silent one, which the preview itself no
    // longer tells you.
    char msg[160];
    std::snprintf(msg, sizeof msg,
                  "Play Frame: %zu voice(s), %u ms, level %.1f%% of full scale%s",
                  mix.size(), static_cast<unsigned>(frames * 1000u / kFrameMixRate),
                  peak * 100.0 / 32767.0,
                  peak == 0 ? " (silent: every voice fully attenuated)" : "");
    mLog.Info(msg);
    if (peak == 0) return;   // nothing to play; the log says why

    if (!platform.PlayAudio(out.data(), frames, kFrameMixRate, 2))
        mLog.Warn("Play Frame: the audio device rejected the mix.");
}

// What a voice preview or export actually is. Shown on the panel and on both buttons, because
// "Export .wav" reads as "here is the sound", and for an effect voice it is not (MEDIA-01).
static const char* const kScspPreviewCaveat =
    "Reads the voice's bytes from sound RAM as PCM at its current pitch, with the envelope and\n"
    "the DSP effect path not applied. That is the sample as stored, which is what tone and music\n"
    "playback uses.\n\n"
    "It is not bit-accurate for a voice whose source is the noise generator or zero (SSCTL), or\n"
    "one played through sample-bit inversion (SBCTL) -- for those the hardware does not read\n"
    "sound RAM the way this does. Both are rare and effect-only, and the slot state the emulator\n"
    "sends does not include those two fields, so this cannot tell you which voices they are.";

void App::DrawSound(IPlatform& platform)
{
    if (!ImGui::Begin("Sound (SCSP)"))
    {
        ImGui::End();
        return;
    }

    se_scsp_slot slots[SE_SCSP_SLOT_COUNT];
    const int n = mbHasData ? se_get_scsp_slots(mContext, slots) : 0;
    if (n <= 0)
    {
        ImGui::TextWrapped(
            "No SCSP voice data. Connect to a live emulator built with the v14 sound tap "
            "(the Mednafen patcher wires this automatically). "
            "Savestates don't carry live voice state.");
        ImGui::End();
        return;
    }

    int active = 0;
    for (int i = 0; i < n; ++i)
        if (slots[i].active) ++active;
    ImGui::Text("%d / %d voices sounding", active, n);
    ImGui::SameLine();
    // Sits with the voice count rather than in the table: it acts on the frame as a whole,
    // not on any one row.
    ImGui::BeginDisabled(active == 0 || !platform.HasAudio());
    if (ImGui::SmallButton("Play Frame")) PlaySoundFrame(platform);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
    {
        if (!platform.HasAudio())
            ImGui::SetTooltip("Audio output not available in this build");
        else if (active == 0)
            ImGui::SetTooltip("No voices are sounding on this frame");
        else
            ImGui::SetTooltip(
                "Play all %d sounding voices together, panned and balanced as the\n"
                "SCSP would mix them. Normalised to a usable listening level -- the\n"
                "Log reports the frame's true level.\n\n"
                "A static reconstruction, not the emulator's output: each voice plays\n"
                "from the start of its sample with its envelope frozen at this frame,\n"
                "and the DSP effect path is not modelled.", active);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(each voice is a mono channel; stereo comes from pan)");
    // Say what the preview is, where the buttons that produce it are. The decode reads the
    // voice's bytes out of sound RAM as PCM, which is right for tone and music playback and is
    // not what the hardware does for a voice whose source is the noise generator or zero, or one
    // playing through SBCTL's sign mangling -- and nothing in the slot state the emulator sends
    // says which those are, so this cannot flag the individual rows. See MEDIA-01.
    ImGui::TextDisabled("(i)");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kScspPreviewCaveat);
    ImGui::Separator();

    static const char* kPhase[] = { "ATK", "DEC1", "DEC2", "REL" };
    static const char* kLoop[]  = { "none", "fwd", "rev", "alt" };

    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                  ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("scspslots", 15, flags))
    {
        ImGui::TableSetupScrollFreeze(1, 1);
        const char* cols[] = { "#", "On", "Phase", "EG", "Fmt", "Freq", "TL",
                               "Pan", "Dir", "FX", "Loop", "SA", "LSA", "LEA", "Sample" };
        for (const char* c : cols) ImGui::TableSetupColumn(c);
        ImGui::TableHeadersRow();

        for (int i = 0; i < n; ++i)
        {
            const se_scsp_slot& s = slots[i];
            const bool dim = !s.active;
            if (dim)
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%d", i);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Envelope  AR %u  D1R %u  D2R %u  RR %u  DL %u\n"
                                  "Effect pan %c%d\nCurrent addr %05X",
                                  s.ar, s.d1r, s.d2r, s.rr, s.dl,
                                  PanSide(s.effect_pan), s.effect_pan & 0x0F,
                                  s.cur_addr);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(s.key_on ? "on" : "-");
            ImGui::TableNextColumn(); ImGui::TextUnformatted(kPhase[s.eg_phase & 3]);
            ImGui::TableNextColumn(); ImGui::Text("%u", s.eg_level);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(s.format ? "8-bit" : "16-bit");
            ImGui::TableNextColumn();
            {
                ImGui::Text("%.0f", se_scsp_voice_hz(&s));
            }
            ImGui::TableNextColumn(); ImGui::Text("%.1f", -0.375 * s.total_level);
            ImGui::TableNextColumn();
            {
                const int amt = s.direct_pan & 0x0F;
                if (amt == 0) ImGui::TextUnformatted("C");
                else ImGui::Text("%c%d", PanSide(s.direct_pan), amt);
            }
            ImGui::TableNextColumn(); ImGui::Text("%u", s.direct_level);
            ImGui::TableNextColumn(); ImGui::Text("%u", s.effect_level);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(kLoop[s.loop_mode & 3]);
            ImGui::TableNextColumn();
            {
                char lbl[24];
                std::snprintf(lbl, sizeof(lbl), "%05X##sa%d", s.start_addr, i);
                if (ImGui::Selectable(lbl))
                {
                    mHexEditor.GoTo(0x05A00000u + s.start_addr);
                    mPanels.hexEditor = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Jump to this voice's sample in the Sound RAM tab");
            }
            ImGui::TableNextColumn(); ImGui::Text("%X", s.loop_start);
            ImGui::TableNextColumn(); ImGui::Text("%X", s.loop_end);

            // Preview / export the voice's sample.
            ImGui::TableNextColumn();
            if (dim) ImGui::PopStyleColor();   // draw the buttons at normal contrast
            ImGui::PushID(i);
            const bool hasSample = s.loop_end != 0;
            ImGui::BeginDisabled(!hasSample || !platform.HasAudio());
            if (ImGui::SmallButton("Play")) PlaySound(platform, i);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(platform.HasAudio() ? kScspPreviewCaveat
                                                      : "Audio output not available in this build");
            ImGui::SameLine();
            ImGui::BeginDisabled(!hasSample);
            if (ImGui::SmallButton("Export")) ExportSound(platform, i);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered() && hasSample)
                ImGui::SetTooltip("Save this voice's sample as a .wav.\n\n%s", kScspPreviewCaveat);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void App::DrawColorRam()
{
    // Palette Viewer is submitted after this window, so apply its request next frame.
    // Focusing before Begin also surfaces an inactive dock tab.
    if (mNavigateToCramPalette) ImGui::SetNextWindowFocus();
    if (ImGui::Begin("Color RAM"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded.");
        }
        else
        {
            mCramColors.resize(2048);
            const size_t n = se_read_cram_colors(mContext, 0,
                                                 static_cast<uint16_t>(mCramColors.size()),
                                                 mCramColors.data());
            const se_cram_mode mode = se_get_cram_mode(mContext);
            const bool rgb888 = (mode == SE_CRAM_RGB888_1024);
            const uint32_t entryBytes = rgb888 ? 4u : 2u;
            ImGui::Text("%zu CRAM entries  (%s)", n,
                        rgb888 ? "RGB888" : "RGB555");
            const int cols = 32;
            const float sw = 12.0f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const size_t paletteStart = mCramPaletteOffset / entryBytes;
            const bool havePalette = mCramPaletteCount != 0 && paletteStart < n;
            if (mNavigateToCramPalette)
            {
                if (havePalette)
                    // SetScrollFromPosY expects a position relative to the window,
                    // including the current scroll displacement. GetCursorPosY()
                    // removes that displacement, causing repeated jumps to overshoot.
                    // ImGui clamps to the bottom if the row cannot reach the top.
                    ImGui::SetScrollFromPosY(ImGui::GetCursorScreenPos().y - ImGui::GetWindowPos().y +
                        static_cast<float>(paletteStart / cols) * sw, 0.0f);
                mNavigateToCramPalette = false;
            }
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            for (size_t i = 0; i < n; ++i)
            {
                const int cx = static_cast<int>(i) % cols;
                const int cy = static_cast<int>(i) / cols;
                const ImVec2 a(origin.x + cx * sw, origin.y + cy * sw);
                const ImVec2 b(a.x + sw - 1.0f, a.y + sw - 1.0f);
                const se_palette_entry& e = mCramColors[i];
                dl->AddRectFilled(a, b, IM_COL32(e.r, e.g, e.b, 255));
                // Match the decoder's wrapping when a palette crosses the end of CRAM.
                if (havePalette && (i + n - paletteStart) % n < mCramPaletteCount)
                    dl->AddRect(a, b, ui::SelectionOutline());
            }
            const int rows = (static_cast<int>(n) + cols - 1) / cols;
            ImGui::InvisibleButton("cram", ImVec2(cols * sw, rows * sw));
            if (ImGui::IsItemHovered())
            {
                const ImVec2 m = ImGui::GetMousePos();
                const int cx = static_cast<int>((m.x - origin.x) / sw);
                const int cy = static_cast<int>((m.y - origin.y) / sw);
                const int idx = cy * cols + cx;
                if (cx >= 0 && cx < cols && idx >= 0 && idx < static_cast<int>(n))
                {
                    const se_palette_entry& e = mCramColors[idx];
                    ImGui::BeginTooltip();
                    // RGB888 packs 24 bits, which won't fit e.raw (16-bit); show the
                    // reconstructed color instead of a misleading 0x0000.
                    if (rgb888)
                    {
                        ImGui::Text("CRAM #%d   RGB888 0x%06X", idx,
                                    (e.r << 16) | (e.g << 8) | e.b);
                    }
                    else
                    {
                        ImGui::Text("CRAM #%d   raw 0x%04X", idx, e.raw);
                    }
                    ImGui::Text("RGB  %d, %d, %d", e.r, e.g, e.b);
                    ImGui::Text("Address  0x%08X", kCramBase +
                                static_cast<uint32_t>(idx) * entryBytes);
                    ImGui::EndTooltip();
                }
            }
        }
    }
    ImGui::End();
}

void App::DrawVdp1Table()
{
    if (ImGui::Begin("VDP1 Table"))
    {
        if (!mbHasData)
        {
            ImGui::TextDisabled("No data loaded.");
        }
        else
        {
            const size_t count = se_command_count(mContext);
            ImGui::Text("%zu command tables (15 words each: CMDCTRL - GRDA)", count);
            // One real column per command-table word, so the hex values line up under their
            // field names instead of running together in a single string.
            static const char* kWordNames[15] = {
                "CMDCTRL", "LINK", "PMOD", "COLR", "SRCA", "SIZE",
                "XA", "YA", "XB", "YB", "XC", "YC", "XD", "YD", "GRDA"
            };
            static const char* kWordDesc[15] = {
                "Control word: command type, jump mode, end bit.",
                "Address of the next command (word address x8).",
                "Draw mode: color mode, transparency, blend flags.",
                "Color data: palette bank, or LUT/color address.",
                "Source (texture) data address (word address x8).",
                "Character size: width in 8-dot units, height in lines.",
                "Vertex A X (also the anchor for normal/scaled sprites).",
                "Vertex A Y.",
                "Vertex B X (scaled: opposite corner; distorted: corner B).",
                "Vertex B Y.",
                "Vertex C X (distorted/polygon corner C).",
                "Vertex C Y.",
                "Vertex D X (distorted/polygon corner D).",
                "Vertex D Y.",
                "Gouraud shading table address (word address x8).",
            };
            const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX;
            if (ImGui::BeginTable("vdp1table", 2 + 15, flags))
            {
                ImGui::TableSetupScrollFreeze(2, 1);   // keep # and Addr pinned while scrolling X
                ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("Addr", ImGuiTableColumnFlags_WidthFixed);
                for (const char* name : kWordNames)
                    ImGui::TableSetupColumn(name, ImGuiTableColumnFlags_WidthFixed);
                // Header row, built by hand so each field name can carry a hover tooltip.
                ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                const int cols = 2 + 15;
                for (int col = 0; col < cols; ++col)
                {
                    ImGui::TableSetColumnIndex(col);
                    const char* name = ImGui::TableGetColumnName(col);
                    CenterInCell(ImGui::CalcTextSize(name).x);
                    ImGui::TableHeader(name);
                    if (col >= 2) HoverHelp(kWordDesc[col - 2]);   // # and Addr have no help
                }

                // Scroll+surface the selected row once when another panel asks (e.g.
                // a double-click in the Command List).
                const bool doScroll = mScrollVdp1TableToSelection;
                mScrollVdp1TableToSelection = false;

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(count));
                if (doScroll && mSelectedCommand >= 0 &&
                    mSelectedCommand < static_cast<int>(count))
                {
                    clipper.IncludeItemByIndex(mSelectedCommand);
                }
                while (clipper.Step())
                {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                    {
                        se_command cmd;
                        if (se_get_command(mContext, static_cast<size_t>(row), &cmd) != SE_OK)
                        {
                            continue;
                        }
                        uint8_t raw[0x20] = {};
                        se_read_vram(mContext, SE_VRAM_KIND_VDP1_VRAM, cmd.table_address,
                                     raw, sizeof(raw));
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        char rowlabel[32];
                        std::snprintf(rowlabel, sizeof(rowlabel), "%d##vt%d", row, row);
                        if (RowSelectable(rowlabel, IsSelected(row), false,
                                          ImGuiSelectableFlags_SelectOnNav))
                        {
                            SelectCommand(row, ImGui::GetIO().KeyShift);
                            mScrollCommandListToSelection = true;   // reveal in the Command List
                        }
                        // Double-click: jump the Hex Editor to this table entry and
                        // select+surface the same command in the Command List.
                        if (ImGui::IsItemHovered() &&
                            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                        {
                            SelectCommand(row, false);
                            mHexEditor.GoTo(kVdp1VramBase + cmd.table_address);
                            mScrollCommandListToSelection = true;
                        }
                        if (doScroll && row == mSelectedCommand)
                        {
                            ImGui::SetScrollHereY(0.5f);
                        }
                        ImGui::TableNextColumn();
                        ImGui::Text("0x%05X", cmd.table_address);
                        for (int w = 0; w < 15; ++w)
                        {
                            const uint16_t v = static_cast<uint16_t>((raw[w * 2] << 8) | raw[w * 2 + 1]);
                            ImGui::TableNextColumn();
                            ImGui::Text("%04X", v);
                        }
                    }
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}

void App::DrawVdp2Table()
{
    if (ImGui::Begin("VDP2 Table"))
    {
        if (!mbHasData || !se_has_vdp2_registers(mContext))
        {
            ImGui::TextDisabled("No VDP2 register data loaded.");
        }
        else
        {
            auto R = [&](uint32_t hw) { return se_get_vdp2_register(mContext, hw); };
            const uint16_t bgon = R(0x020);
            const uint16_t cha = R(0x028);
            const uint16_t chb = R(0x02A);
            const uint16_t prina = R(0x0F8);
            const uint16_t prinb = R(0x0FA);

            // NBG color counts max out at 32K (N0CHCN=3); higher codes are
            // reserved for NBG, so they read as unknown rather than a real depth.
            const char* colorName[8] = { "16", "256", "2048", "32K", "?", "?", "?", "?" };
            const uint32_t colorNum[4] = {
                (cha & 0x0070u) >> 4, (cha & 0x3000u) >> 12,
                (chb & 0x0002u) >> 1, (chb & 0x0020u) >> 5 };
            const uint32_t priority[4] = {
                prina & 0x7u, (prina >> 8) & 0x7u, prinb & 0x7u, (prinb >> 8) & 0x7u };
            const uint16_t scrollX[4] = {
                uint16_t(R(0x070) & 0x7FF), uint16_t(R(0x080) & 0x7FF),
                uint16_t(R(0x090) & 0x7FF), uint16_t(R(0x094) & 0x7FF) };
            const uint16_t scrollY[4] = {
                uint16_t(R(0x074) & 0x7FF), uint16_t(R(0x084) & 0x7FF),
                uint16_t(R(0x092) & 0x7FF), uint16_t(R(0x096) & 0x7FF) };

            ImGui::TextDisabled("Decoded normal-background (NBG) configuration:");
            const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
            if (ImGui::BeginTable("vdp2table", 5, flags))
            {
                ImGui::TableSetupColumn("Layer");
                ImGui::TableSetupColumn("On");
                ImGui::TableSetupColumn("Colors");
                ImGui::TableSetupColumn("Priority");
                ImGui::TableSetupColumn("Scroll (X, Y)");
                ImGui::TableHeadersRow();
                for (int n = 0; n < 4; ++n)
                {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::Text("NBG%d", n);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted((bgon & (1u << n)) ? "yes" : "no");
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(colorName[colorNum[n] & 7]);
                    ImGui::TableNextColumn(); ImGui::Text("%u", priority[n]);
                    ImGui::TableNextColumn(); ImGui::Text("(%u, %u)", scrollX[n], scrollY[n]);
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}

// Panels whose content lands in a later milestone: an empty dock slot with a
// note. One helper instead of seven near-identical functions.
void App::DrawPlaceholder(const char* title, const char* note)
{
    if (ImGui::Begin(title))
    {
        ImGui::TextDisabled("%s", note);
    }
    ImGui::End();
}

}  // namespace sfe
