#include <cstring>
#include <iostream>

#include "LayerExport.h"   // LayerId, which the Dump Textures menu ids carry
#include "Launcher.h"
#include "NativeMenu.h"
#include "Settings.h"
#ifndef _WIN32
#include <unistd.h>   // getcwd, for the AbsolutePath case
#endif
#include "TopBar.h"
#include "saturnexplorer/SeTypes.h"

using namespace sfe;

namespace
{
int gFailures = 0;

void Check(bool condition, const char* expression, int line)
{
    if (condition) return;
    std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
    ++gFailures;
}
}  // namespace

#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

static void TestEnablementMatrix()
{
    TopBarViewModel state;
    CHECK(TopBarCommandEnabled(TopBarCommandType::ConnectLive, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::DisconnectLive, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::StartRecording, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::TogglePause, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::DumpMemory, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::DumpSh2, state));

    state.source = SourceType::Dump;
    CHECK(TopBarCommandEnabled(TopBarCommandType::ConnectLive, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::DumpMemory, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::DumpSh2, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::TogglePause, state));

    state.source = SourceType::Live;
    state.connected = true;
    state.frameControl = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::ConnectLive, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::DisconnectLive, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::StartRecording, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::TogglePause, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::StepFrame, state));

    state.paused = true;
    CHECK(TopBarCommandEnabled(TopBarCommandType::StepFrame, state));
    state.recording = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::StartRecording, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::StopRecording, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::LoadRawDump, state));
}

static void TestLaunchModel()
{
    CHECK(BuildLaunchArgs("-a -i \"{rom}\"", "C:\\Games\\Saturn Disc.cue") ==
          "-a -i \"C:\\Games\\Saturn Disc.cue\"");
    CHECK(BuildLaunchArgs("--bios {bios} \"{rom}\"", "game.cue", "") == "--bios \"game.cue\"");

    // A relative ROM is resolved against this program's directory (where it was validated), not left for
    // the emulator to resolve against its own.
#ifndef _WIN32
    {
        char cwd[4096] = {};
        CHECK(getcwd(cwd, sizeof(cwd)) != nullptr);
        CHECK(AbsolutePath("disc.cue") == std::string(cwd) + "/disc.cue");
        CHECK(AbsolutePath("games/a b.cue") == std::string(cwd) + "/games/a b.cue");
        CHECK(AbsolutePath("/abs/disc.cue") == "/abs/disc.cue");
        // Not Windows path syntax: on POSIX these are ordinary relative filenames.
        CHECK(AbsolutePath("\\disc.cue") == std::string(cwd) + "/\\disc.cue");
        CHECK(AbsolutePath("C:disc.cue") == std::string(cwd) + "/C:disc.cue");
        CHECK(AbsolutePath("C:\\Games\\x.cue") == std::string(cwd) + "/C:\\Games\\x.cue");
        CHECK(AbsolutePath("").empty());
    }
#endif

    // The argv form: the template is split first and the ROM filled in after, so what a ROM's name
    // holds can neither end an argument early nor reach a shell.
    {
        const std::vector<std::string> plain = BuildLaunchArgv("-a -i \"{rom}\"", "C:\\Games\\Saturn Disc.cue");
        CHECK(plain.size() == 3 && plain[0] == "-a" && plain[1] == "-i" && plain[2] == "C:\\Games\\Saturn Disc.cue");
        for (const char* nasty : { "Game$(printf x > marker).cue", "`id`.cue", "it's \"quoted\".cue", "a;b&c|d.cue", "$HOME/x.cue", "two  spaces.cue" })
        {
            const std::vector<std::string> v = BuildLaunchArgv("\"{rom}\"", nasty);
            CHECK(v.size() == 1 && v[0] == nasty);
        }
        CHECK(BuildLaunchArgv("\"{rom}\"", "").empty());                       // no ROM: launch bare
        const std::vector<std::string> bios = BuildLaunchArgv("--bios {bios} \"{rom}\"", "game.cue", "");
        CHECK(bios.size() == 2 && bios[0] == "--bios" && bios[1] == "game.cue");   // an empty {bios} vanishes
        const std::vector<std::string> both = BuildLaunchArgv("--bios=\"{bios}\" {rom}", "g.cue", "/b i/os.bin");
        CHECK(both.size() == 2 && both[0] == "--bios=/b i/os.bin" && both[1] == "g.cue");
        // A path that spells a token is not expanded a second time.
        const std::vector<std::string> self = BuildLaunchArgv("{bios} {rom}", "{bios}.cue", "/x");
        CHECK(self.size() == 2 && self[0] == "/x" && self[1] == "{bios}.cue");
    }
    CHECK(PathBasename("C:\\Games\\disc.cue") == "disc.cue");

    Settings settings;
    settings.Set("emulators", "mednafen", "definitely-missing-mednafen.exe");
    settings.Set("launch", "emulator", "mednafen");
    settings.Set("launch", "rom", "definitely-missing-game.cue");
    Launcher launcher;
    launcher.Load(settings);
    const LaunchValidation validation = launcher.Validate();
    CHECK(!validation.valid);
    CHECK(validation.message.find("executable") != std::string::npos);

    launcher.SetRom("a.cue");
    launcher.SetRom("b.cue");
    launcher.SetRom("a.cue");
    CHECK(launcher.Recent().size() == 2);
    CHECK(launcher.Recent()[0] == "a.cue");

    CHECK(ShouldAutoConnectAfterLaunch("mednafen", SourceType::None));
    CHECK(!ShouldAutoConnectAfterLaunch("yabause", SourceType::None));
    CHECK(!ShouldAutoConnectAfterLaunch("mednafen", SourceType::Dump));
    CHECK(!ShouldAutoConnectAfterLaunch("mednafen", SourceType::Live));
}

// A user's Connect replaces the open savestate (it used to be refused and reported as "No compatible
// live emulator endpoint"); auto-connect never does; a source opened during the attempt is kept.
static void TestLiveOpenMayAttach()
{
    CHECK(LiveOpenMayAttach(false, false, 0, 7));    // nothing open: even auto-connect attaches
    CHECK(LiveOpenMayAttach(false, true, 3, 7));
    CHECK(LiveOpenMayAttach(true, true, 5, 5));      // Connect with a savestate open: replace it
    CHECK(!LiveOpenMayAttach(true, false, 5, 5));    // auto-connect never displaces
    CHECK(!LiveOpenMayAttach(true, true, 5, 6));     // a file opened mid-attempt wins
}

// Launch replaces an emulator the app started (it closes it, then launches and connects to a new one), so it
// stays enabled while connected to one. An emulator the app did not start cannot be closed by it, and a second
// one beside it would be refused (Mednafen: one base directory, one instance): Launch is disabled then, with a
// reason, until the connection is gone. While a launch waits for its emulator to connect, repeated presses are
// not offered, so relaunches cannot stack.
static void TestLaunchWhileConnected()
{
    TopBarViewModel state;
    state.launchValid = true;
    CHECK(TopBarCommandEnabled(TopBarCommandType::Launch, state));
    CHECK(LaunchDisabledReason(state).empty());

    state.connected = true;
    state.source = SourceType::Live;
    state.liveEmulatorNotOwned = true;   // connected to one the user started
    CHECK(!TopBarCommandEnabled(TopBarCommandType::Launch, state));
    CHECK(LaunchDisabledReason(state).find("did not start") != std::string::npos);

    state.liveEmulatorNotOwned = false;  // the app started it: Launch relaunches
    CHECK(TopBarCommandEnabled(TopBarCommandType::Launch, state));

    // Just launched, not connected yet: settle first.
    state.connected = false;
    state.source = SourceType::None;
    state.launchInFlight = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::Launch, state));
    CHECK(LaunchDisabledReason(state).find("waiting") != std::string::npos);
    state.launchInFlight = false;
    CHECK(TopBarCommandEnabled(TopBarCommandType::Launch, state));
    state.connected = true;
    state.source = SourceType::Live;

    // Disconnected, or the emulator exited: the connection is gone, and the flag with it (App derives it
    // from the live connection every frame).
    state.connected = false;
    state.source = SourceType::None;
    state.liveEmulatorNotOwned = false;
    CHECK(TopBarCommandEnabled(TopBarCommandType::Launch, state));

    // An invalid configuration still says its own reason first.
    state.launchValid = false;
    state.launchValidationMessage = "Choose an emulator.";
    state.liveEmulatorNotOwned = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::Launch, state));
    CHECK(LaunchDisabledReason(state) == "Choose an emulator.");
}

// Patch items are enabled through the same policy as everything else (finding #2): Apply / Manage
// / Save need a recorded location, Build Disc Image needs a Data Directory, Open Project is always
// available.
static void TestPatchEnablement()
{
    TopBarViewModel state;   // no locations, no data dir
    CHECK(!TopBarCommandEnabled(TopBarCommandType::ApplyChangesToDisc, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::ManageLocations, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveProject, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::OpenBuildDiscImage, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::OpenProject, state));

    state.patchLocationCount = 1;
    CHECK(TopBarCommandEnabled(TopBarCommandType::ApplyChangesToDisc, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::ManageLocations, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::SaveProject, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::OpenBuildDiscImage, state));

    state.hasDataDir = true;
    CHECK(TopBarCommandEnabled(TopBarCommandType::OpenBuildDiscImage, state));
}

// The rebuild fingerprint is stable while only enable/check/visibility flags change, and changes
// the moment a dynamic list (emulators / recent ROMs / panels) does — so the platform rebuilds the
// HMENU exactly when the structure moved, not on every flag flip.
static void TestNativeMenuStructureKey()
{
    NativeMenuState st;
    NativeMenuState::EmulatorItem emu; emu.label = "mednafen"; emu.selected = true;
    st.emulators.push_back(emu);
    NativeMenuState::RecentRomItem rom; rom.label = "game.cue"; rom.current = true;
    st.recentRoms.push_back(rom);
    NativeMenuState::PanelItem panel; panel.category = "Graphics"; panel.label = "VDP Output";
    st.panels.push_back(panel);

    const std::string key = BuildNativeMenuStructureKey(st);
    CHECK(BuildNativeMenuStructureKey(st) == key);                 // deterministic

    // Enable/check/visibility flags are excluded from the key.
    st.emulators[0].selected = false;
    st.recentRoms[0].current = false;
    st.panels[0].visible = true;
    st.launchEnabled = st.paused = st.dumpEnabled = true;
    CHECK(BuildNativeMenuStructureKey(st) == key);

    // Any list content change moves the key.
    NativeMenuState added = st;
    NativeMenuState::RecentRomItem rom2; rom2.label = "other.cue";
    added.recentRoms.push_back(rom2);
    CHECK(BuildNativeMenuStructureKey(added) != key);

    NativeMenuState renamed = st;
    renamed.panels[0].label = "VDP Output (2)";
    CHECK(BuildNativeMenuStructureKey(renamed) != key);

    NativeMenuState recat = st;
    recat.panels[0].category = "Debugger";
    CHECK(BuildNativeMenuStructureKey(recat) != key);
}

// A menu selection maps to exactly the TopBarCommand the toolbar would emit (finding #5). Indexed
// items carry their index through; the view-only toggles are reported as "not a command" so App
// runs them inline.
static void TestNativeMenuActionMapping()
{
    TopBarCommand cmd;

    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::Launch), cmd));
    CHECK(cmd.type == TopBarCommandType::Launch);

    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::SelectEmulator, 3), cmd));
    CHECK(cmd.type == TopBarCommandType::SelectEmulator && cmd.index == 3);

    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::SelectRecentRom, 5), cmd));
    CHECK(cmd.type == TopBarCommandType::SelectRecentRom && cmd.index == 5);

    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::DumpTextures, kLayerRbg0), cmd));
    CHECK(cmd.type == TopBarCommandType::DumpTextures && cmd.index == kLayerRbg0);
    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ToggleWindow, 12), cmd));
    CHECK(cmd.type == TopBarCommandType::ToggleWindow && cmd.index == 12);

    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::OpenBuildDiscImage), cmd));
    CHECK(cmd.type == TopBarCommandType::OpenBuildDiscImage);

    // Input Settings routes to the controller panel by its shared name, not a raw literal.
    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ShowInputSettings), cmd));
    CHECK(cmd.type == TopBarCommandType::ShowWindow && cmd.value == kControllerPanel);

    // Settings > Diff... opens the external diff tool dialog.
    CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::OpenDiffSettings), cmd));
    CHECK(cmd.type == TopBarCommandType::OpenDiffSettings);

    // View-only toggles are not command-backed.
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ThemeLight), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ThemeDark), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::LayerToggle, NM_LAYER_NBG0), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ToggleTooltips), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::ToggleRewind), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::DemoToggle), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::DemoNext), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::DemoPrev), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::DemoToggleAuto), cmd));
    CHECK(!NativeMenuActionToCommand(NativeMenuAction(MenuCommand::None), cmd));
}

// The NM_LAYER_* index selects the right se_render_opts field to flip, and flips only that one.
static void TestLayerToggle()
{
    se_render_opts opts{};
    ToggleRenderLayer(opts, NM_LAYER_SPRITES);
    CHECK(opts.show_vdp1_sprites == 1);
    ToggleRenderLayer(opts, NM_LAYER_SPRITES);
    CHECK(opts.show_vdp1_sprites == 0);

    ToggleRenderLayer(opts, NM_LAYER_NBG1);
    CHECK(opts.show_layer[SE_LAYER_NBG1] == 1);
    CHECK(opts.show_layer[SE_LAYER_NBG0] == 0);   // neighbours untouched
    CHECK(opts.show_layer[SE_LAYER_NBG2] == 0);

    ToggleRenderLayer(opts, NM_LAYER_RBG0);
    CHECK(opts.show_layer[SE_LAYER_RBG0] == 1);

    ToggleRenderLayer(opts, NM_LAYER_SHADOW);
    CHECK(opts.show_shadow_highlight == 1);

    // Out-of-range index is a no-op (doesn't corrupt any field).
    const se_render_opts before = opts;
    ToggleRenderLayer(opts, NM_LAYER_COUNT);
    ToggleRenderLayer(opts, -1);
    CHECK(std::memcmp(&before, &opts, sizeof(opts)) == 0);
}

// The Windows-menu category order keeps the preferred categories first (even when empty), then
// appends any category a panel uses that isn't preferred, in first-seen order and without repeats —
// so a PanelList category addition/rename can't drop its panels from the menu.
static void TestMenuCategoryOrder()
{
    const std::vector<std::string> preferred = {"Graphics", "Debugger"};
    auto mk = [](const char* cat, const char* label) {
        NativeMenuState::PanelItem p; p.category = cat; p.label = label; return p;
    };
    std::vector<NativeMenuState::PanelItem> panels = {
        mk("Graphics", "A"), mk("Debugger", "B"),
        mk("Audio", "C"), mk("Audio", "D"),   // unknown category, seen twice -> appended once
        mk("Files", "E"),                      // second unknown -> appended after Audio
    };
    const std::vector<std::string> order = OrderedMenuCategories(panels, preferred);
    CHECK(order.size() == 4);
    CHECK(order[0] == "Graphics" && order[1] == "Debugger");   // preferred kept, in order
    CHECK(order[2] == "Audio" && order[3] == "Files");         // unknowns appended in first-seen order

    // Preferred categories survive even when no panel uses them (empty submenus still shown).
    const std::vector<std::string> empty = OrderedMenuCategories({}, preferred);
    CHECK(empty == preferred);
}

static void TestSaveStateEnablement()
{
    // Save needs a live connection *and* a state actually received -- an emulator built without
    // rewind support streams none, so canSaveState stays false and Save must not look usable.
    TopBarViewModel state;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveState, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::LoadState, state));

    state.canSaveState = true;      // a state arrived, but nothing is connected
    state.canLoadState = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveState, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::LoadState, state));

    state.source = SourceType::Live;
    state.connected = true;
    state.canSaveState = false;     // connected, but no state yet (or rewind unsupported)
    state.canLoadState = false;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveState, state));
    CHECK(!TopBarCommandEnabled(TopBarCommandType::LoadState, state));

    // Just restarted: nothing streamed yet, but the emulator can restore a state. A slot saved
    // in the earlier run carries its own state, so Load must not wait for one to arrive.
    state.canLoadState = true;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveState, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::LoadState, state));

    state.canSaveState = true;
    CHECK(TopBarCommandEnabled(TopBarCommandType::SaveState, state));
    CHECK(TopBarCommandEnabled(TopBarCommandType::LoadState, state));

    // Unlike Step, save states do not require the emulator to be paused.
    CHECK(!state.paused);
    CHECK(TopBarCommandEnabled(TopBarCommandType::SaveState, state));

    // Saving to the emulator's own slot needs only the emulator's say-so, not a streamed state.
    state.canSaveState = false;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveEmulatorState, state));
    state.canSaveEmulatorState = true;
    CHECK(TopBarCommandEnabled(TopBarCommandType::SaveEmulatorState, state));
    state.connected = false;
    CHECK(!TopBarCommandEnabled(TopBarCommandType::SaveEmulatorState, state));
}

static void TestNativeMenuIdDecoding()
{
    // Each indexed group decodes to its command and its index within the group.
    NativeMenuAction a;
    CHECK(NativeMenuDecodeIndexedId(kMenuIdSaveStateBase + 3, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::SaveState && a.index == 3);
    CHECK(NativeMenuDecodeIndexedId(kMenuIdLoadStateBase + 0, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::LoadState && a.index == 0);
    CHECK(NativeMenuDecodeIndexedId(kMenuIdEmuLoadBase + 9, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::LoadEmulatorState && a.index == 9);
    CHECK(NativeMenuDecodeIndexedId(kMenuIdLayerBase + NM_LAYER_RBG0, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::LayerToggle && a.index == NM_LAYER_RBG0);
    // Dump Textures: the index is the LayerId itself, not the item's position in the submenu
    // (the sprite layer is listed first but is the LAST LayerId), so the platform bars are free
    // to order the items however they display best.
    CHECK(NativeMenuDecodeIndexedId(kMenuIdDumpTexBase + kLayerVdp1, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::DumpTextures && a.index == kLayerVdp1);
    CHECK(NativeMenuDecodeIndexedId(kMenuIdDumpTexBase + kLayerNbg2, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::DumpTextures && a.index == kLayerNbg2);
    CHECK(!NativeMenuDecodeIndexedId(kMenuIdDumpTexBase + kNativeMenuTextureLayers, 2, 2, 2, a));
    // Help > ... Reference (web): one id per guide page, carrying its PanelGuideList index through
    // to the command that opens it. The range ends with the table.
    CHECK(kMenuIdDumpTexBase + kNativeMenuTextureLayers <= kMenuIdGuideBase);
    CHECK(NativeMenuDecodeIndexedId(kMenuIdGuideBase + 1, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::OpenPanelReference && a.index == 1);
    CHECK(!NativeMenuDecodeIndexedId(kMenuIdGuideBase + kPanelGuideCount, 2, 2, 2, a));
    {
        TopBarCommand c;
        CHECK(NativeMenuActionToCommand(NativeMenuAction(MenuCommand::OpenPanelReference, 1), c));
        CHECK(c.type == TopBarCommandType::OpenPanelReference && c.index == 1);
        CHECK(std::string(PanelGuideList()[0].page) == "profiler-reference.html");
        CHECK(std::string(PanelGuideList()[1].page) == "sh2-reference.html");
        CHECK(std::string(PanelGuideList()[2].page) == "decompiler-reference.html");
        CHECK(std::string(PanelGuideList()[3].page) == "memory-reference.html");
        CHECK(std::string(PanelGuideList()[4].page) == "debugging-reference.html");
        CHECK(std::string(PanelGuideList()[5].page) == "memory-tools-reference.html");
        CHECK(std::string(PanelGuideList()[6].page) == "input-and-rewind-reference.html");
    }

    // The list counts bound the variable-length groups, so an id past the end of a list
    // decodes as nothing rather than as the next group's command.
    CHECK(NativeMenuDecodeIndexedId(kMenuIdEmulatorBase + 1, 2, 0, 0, a));
    CHECK(a.command == MenuCommand::SelectEmulator && a.index == 1);
    CHECK(!NativeMenuDecodeIndexedId(kMenuIdEmulatorBase + 2, 2, 0, 0, a));
    CHECK(!NativeMenuDecodeIndexedId(kMenuIdPanelBase, 2, 2, 0, a));

    // A fixed (non-indexed) id is left for the platform's own switch.
    CHECK(!NativeMenuDecodeIndexedId(0x1000, 4, 4, 4, a));
    CHECK(!NativeMenuDecodeIndexedId(kMenuIdEmuLoadBase + kNativeStateSlots, 4, 4, 4, a));
    CHECK(NativeMenuDecodeIndexedId(kMenuIdEmuSaveBase + 3, 2, 2, 2, a));
    CHECK(a.command == MenuCommand::SaveEmulatorState && a.index == 3);

    // No two indexed groups overlap, and no group reaches the Win32 placeholder range (0xEF00)
    // or the system SC_* range (0xF000). The placeholder ids are deliberately NOT decoded, so an
    // overlap would silently turn a disabled caption into a real command.
    const int kBases[] = { kMenuIdLayerBase, kMenuIdEmulatorBase, kMenuIdRecentRomBase,
                           kMenuIdPanelBase, kMenuIdSaveStateBase, kMenuIdLoadStateBase,
                           kMenuIdEmuLoadBase, kMenuIdEmuSaveBase, kMenuIdDumpTexBase };
    const int kCounts[] = { NM_LAYER_COUNT, 64, 64, 128, kNativeStateSlots, kNativeStateSlots,
                            kNativeStateSlots, kNativeStateSlots, kNativeMenuTextureLayers };
    for (size_t i = 0; i < sizeof(kBases) / sizeof(kBases[0]); ++i)
    {
        CHECK(kBases[i] + kCounts[i] <= 0xEF00);
        for (size_t j = i + 1; j < sizeof(kBases) / sizeof(kBases[0]); ++j)
            CHECK(kBases[i] + kCounts[i] <= kBases[j] || kBases[j] + kCounts[j] <= kBases[i]);
    }
}

// The Dump Textures submenu table: every LayerId appears exactly once, so no layer is
// unreachable from the menu and none is listed twice under different labels.
static void TestDumpTextureLayerTable()
{
    const NativeMenuTextureLayer* layers = NativeMenuTextureLayerList();
    bool seen[kLayerCount] = {};
    for (int i = 0; i < kNativeMenuTextureLayers; ++i)
    {
        CHECK(layers[i].label != nullptr && layers[i].label[0] != '\0');
        CHECK(layers[i].layer >= 0 && layers[i].layer < kLayerCount);
        CHECK(!seen[layers[i].layer]);
        seen[layers[i].layer] = true;
    }
    for (int i = 0; i < kLayerCount; ++i) CHECK(seen[i]);
}

int main()
{
    TestEnablementMatrix();
    TestSaveStateEnablement();
    TestNativeMenuIdDecoding();
    TestDumpTextureLayerTable();
    TestLaunchModel();
    TestLiveOpenMayAttach();
    TestLaunchWhileConnected();
    TestPatchEnablement();
    TestNativeMenuStructureKey();
    TestNativeMenuActionMapping();
    TestLayerToggle();
    TestMenuCategoryOrder();
    if (gFailures != 0)
    {
        std::cerr << gFailures << " top-bar model check(s) failed\n";
        return 1;
    }
    std::cout << "Top-bar model tests passed\n";
    return 0;
}
