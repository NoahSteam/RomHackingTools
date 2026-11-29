// TopBar -- state and commands shared by the top toolbar renderer and App.
// The renderer emits commands; App owns all side effects (dialogs, files,
// launching, and live-protocol calls).
#pragma once

#include <cstdint>
#include <string>

namespace sfe
{

enum class SourceType
{
    None,
    Dump,
    Live
};

struct SourceState
{
    SourceType  type = SourceType::None;
    std::string label;
    std::string path;
    std::string endpoint;
};

enum class TopBarCommandType
{
    None,
    LoadYabauseState,
    LoadMednafenState,
    LoadRawDump,
    ConnectLive,
    DisconnectLive,
    CloseSource,
    StartRecording,
    StopRecording,
    OpenRecordingSettings,
    SelectEmulator,
    SelectRecentRom,
    BrowseRom,
    ClearRom,
    RevealRom,
    Launch,
    OpenLaunchSettings,
    TogglePause,
    StepFrame,
    // Save states (live only). 'index' carries the slot.
    SaveState,
    LoadState,
    // Load one of the emulator's OWN save slots (it performs the load). 'index' is the slot.
    LoadEmulatorState,
    // Have the emulator save to one of its OWN slots (it writes the file). 'index' is the slot.
    SaveEmulatorState,
    DumpMemory,
    // Write one layer's textures to the export folder. 'index' carries the LayerId
    // (sfe::kLayerVdp1 or an se_vdp2_layer); the same export the layer viewer's own
    // Export button produces.
    DumpTextures,
    DumpSh2,          // the Assembly listing as text; opens its options dialog
    SetDataDirectory,
    ToggleWindow,
    ShowWindow,
    ResetLayout,
    SaveLayout,
    TakeScreenshot,
    OpenDiffSettings,   // the external diff tool dialog
    OpenHelp,
    OpenAbout,
    OpenGuides,
    OpenPanelReference,   // a panel's reference page on the guides site; index into PanelGuideList
    CheckForUpdates,
    // Patch feature (desktop only)
    ApplyChangesToDisc,
    SaveProject,
    OpenProject,
    ManageLocations,
    // Rebuild the game disc image from the Data Directory (desktop only)
    OpenBuildDiscImage
};

struct TopBarCommand
{
    TopBarCommandType type = TopBarCommandType::None;
    int               index = -1;
    std::string       value;

    TopBarCommand() = default;
    explicit TopBarCommand(TopBarCommandType t) : type(t) {}
    TopBarCommand(TopBarCommandType t, int i) : type(t), index(i) {}
    TopBarCommand(TopBarCommandType t, const std::string& v) : type(t), value(v) {}
};

struct TopBarViewModel
{
    SourceType source = SourceType::None;
    bool connected = false;
    bool recording = false;
    bool paused = false;
    bool frameControl = false;
    // The emulator build has its frame gate, so a pause or a frame step takes effect. Resuming does
    // not need it: a breakpoint halt is released by the same command, gate or not.
    bool canPause = true;
    bool launchValid = false;
    // Connected to a live emulator this app did not start. Launch would start a second one beside it:
    // a relaunch stops only the emulator the app owns, and Mednafen refuses a second instance on the
    // same base directory. Cleared by a disconnect or by that emulator exiting (the connection closes).
    bool liveEmulatorNotOwned = false;
    // A launch has started and its emulator has not connected yet. Launch is not offered again until it
    // settles, so repeated presses cannot stack relaunches that each stop the one before.
    bool launchInFlight = false;
    bool operationBusy = false;
    // A savestate has been received and the emulator can restore one, so the save-state
    // slots are usable. False when rewind support is missing from the emulator build.
    bool canSaveState = false;
    // The emulator can restore a state. Needs no state received: a slot carries its own.
    bool canLoadState = false;
    // The emulator reports its own numbered save slots, so they can be offered too.
    bool hasEmulatorStates = false;
    // The emulator can write its own slots (v25, SE_LIVE_CAP_EMU_SAVE).
    bool canSaveEmulatorState = false;
    std::string launchValidationMessage;
    // Patch feature (desktop only): the number of recorded patch locations and whether a Data
    // Directory is set. Both the ImGui Patch menu and the native menu bar read these through
    // TopBarCommandEnabled so the two front ends share one enablement policy.
    int  patchLocationCount = 0;
    bool hasDataDir = false;
};

// Pure enablement policy matching the specification's state table.
bool TopBarCommandEnabled(TopBarCommandType command, const TopBarViewModel& state);

// Why Launch is unavailable, for the line under the disabled item; empty when it is available.
std::string LaunchDisabledReason(const TopBarViewModel& state);

// A Mednafen launch attaches automatically; other emulators are wired up with the
// manual Connect command. Auto-connect never replaces a dump or an existing live
// source.
bool ShouldAutoConnectAfterLaunch(const std::string& emulatorKey, SourceType source);

// Whether a finished live connection attempt may become the source. With nothing open, always.
// With something open, only a user's Connect may replace it -- that is what they asked for -- and
// only if the source is still the one open when they asked ('sourceSerial' counts source changes):
// a file opened during the attempt was chosen later, so it wins. Auto-connect never replaces.
bool LiveOpenMayAttach(bool sourceOpen, bool userRequested, uint64_t serialAtRequest, uint64_t serialNow);

}  // namespace sfe
