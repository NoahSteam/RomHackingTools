// IPlatform — Seam C: the abstraction between the portable frontend and the
// OS / GPU backend. The portable app + panels depend only on this interface
// (plus ImGui and the core's Seam B), so porting the frontend to a new platform
// means implementing IPlatform and providing an entry point. See ARCHITECTURE.md.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "imgui.h"  // ImTextureID — ImGui is portable and shared by all platforms.
#include "CommandLine.h"  // JoinWindowsCommandLine: LaunchEmulator's default
#include "NativeMenu.h"  // NativeMenuState / NativeMenuAction (native OS menu bar bridge)

namespace sfe
{

// What came of a save. Saved and Cancelled are both "nothing is wrong"; only Failed is worth
// an error. See IPlatform::SaveFile.
enum class SaveOutcome
{
    Saved,
    Cancelled,   // the user dismissed the dialog; nothing was written and nothing is broken
    Failed       // the bytes did not reach the disk
};

struct PlatformConfig
{
    const char* mTitle  = "Saturn Explorer";
    int         mWidth  = 1600;
    int         mHeight = 900;
};

// GPU texture the panels draw with ImGui::Image. 0 means "no texture".
using TextureHandle = ImTextureID;

// Sensible bounds for an audio sample rate. Clamped before opening a device so a
// garbage slot pitch (or an odd emulator value) can't ask the backend for an
// absurd rate. Shared by the decode path and every PlayAudio implementation.
constexpr int kAudioMinRate = 2000;
constexpr int kAudioMaxRate = 192000;

class IPlatform
{
public:
    virtual ~IPlatform() = default;

    virtual bool Initialize(const PlatformConfig& config) = 0;
    virtual void Shutdown() = 0;

    // Pump the OS event queue. Returns false once the user asks to quit.
    virtual bool PumpEvents() = 0;

    // Window-close veto (used by the Patch feature's unsaved-changes guard). When the user
    // requests to close the window, a backend that supports this keeps PumpEvents() returning
    // true while CloseRequested() is true, so the app can render a confirmation prompt instead
    // of exiting immediately. The app then either AcknowledgeClose() (proceed — the next
    // PumpEvents() returns false) or CancelClose() (dismiss the request and keep running).
    // Backends that don't override these close immediately as before (CloseRequested() stays
    // false, so the app never defers).
    virtual bool CloseRequested() { return false; }
    virtual void AcknowledgeClose() {}
    virtual void CancelClose() {}

    // Start a new ImGui frame (renderer + platform NewFrame, then ImGui::NewFrame).
    virtual void BeginFrame() = 0;
    // Render ImGui draw data and present the frame.
    virtual void EndFrame() = 0;

    // --- GPU texture bridge for se_image (RGBA8888). The core decodes pixels;
    // the platform owns the GPU upload so panels stay platform-agnostic. ---
    virtual TextureHandle CreateTexture(int width, int height) = 0;
    virtual void UpdateTexture(TextureHandle handle, const void* rgba,
                               int width, int height) = 0;
    virtual void DestroyTexture(TextureHandle handle) = 0;

    // Native "open file" dialog. Returns false if cancelled or unsupported.
    virtual bool OpenFileDialog(std::string& outPath) = 0;

    // Save a blob to disk. 'suggestedName' seeds the save dialog / download name.
    // Windows shows a Save-As dialog; the web build triggers a browser download;
    // the native desktop build asks the OS chooser and falls back to the current directory.
    //
    // The result is three-valued on purpose. It used to be a bool, which made "the user
    // changed their mind" and "the disk is full" the same answer -- so callers either stayed
    // silent about both (reporting a success that never happened) or shouted about both
    // (an error box for pressing Cancel). Every caller now says which it was.
    //
    // An implementation must report Failed for anything that stopped the bytes reaching the
    // disk, INCLUDING a failure at close: a write smaller than the stdio buffer does not
    // touch the device until the flush inside fclose, so an unchecked close reports success
    // for a file that was never written. FileWrite.h does this correctly; use it.
    virtual SaveOutcome SaveFile(const char* suggestedName, const void* data, size_t size) = 0;

    // Where the last SaveFile that returned Saved put the file: the path the user chose in the
    // dialog, which need not be the suggested name. Empty when there is no such path to name (a
    // browser download, a test stub); callers then fall back to the suggested name.
    virtual std::string LastSavedPath() const { return std::string(); }

    // --- Optional capabilities (default: unsupported). Used by the game-data
    // search: pick the data folder, and reveal a found file in the OS file
    // manager. Not pure-virtual so a backend that can't offer them (e.g. the web
    // build, with no host filesystem) simply inherits the "false" default. ---

    // Native "choose folder" dialog. Returns false if cancelled or unsupported.
    virtual bool PickDirectory(std::string& outPath) { (void)outPath; return false; }

    // Open-file dialog filtered to a file type (e.g. Saturn disc images for the ROM
    // picker). `filterLabel` names the group ("Saturn discs"); `extCsv` is a
    // comma-separated extension list without dots ("cue,chd,iso"). The base falls back
    // to the unfiltered OpenFileDialog so a platform that can't filter still works.
    virtual bool OpenFileDialogFiltered(std::string& outPath, const char* filterLabel,
                                        const char* extCsv)
    {
        (void)filterLabel;
        (void)extCsv;
        return OpenFileDialog(outPath);
    }

    // Whether this build can write to a host filesystem the user can actually reach.
    // SaveFile covers a single artifact everywhere (the web build turns it into a browser
    // download), but a multi-file export — the per-layer viewers write a folder of images
    // plus a CSV — needs a real directory. The browser has none, so it answers false and
    // the feature says so instead of writing into a filesystem nobody can open.
    virtual bool HasHostFilesystem() { return false; }

    // Open the OS file manager with `path` selected/highlighted (Explorer on
    // Windows, Finder on macOS, the file manager on Linux). Returns false if
    // unsupported or the path doesn't exist.
    virtual bool RevealPath(const char* path) { (void)path; return false; }

    // Open a URL in the user's default web browser (e.g. the online hardware guides).
    // Returns false if unsupported. The default no-ops so a headless backend is fine.
    virtual bool OpenURL(const char* url) { (void)url; return false; }

    // Launch an executable (e.g. the patched Mednafen/Yabause recorded at install
    // time), non-blocking, with an optional command-line `args` string (NULL/"" = none;
    // e.g. the ROM to boot) and optional `workingDir` (NULL = the exe's folder, so an
    // emulator finds its config/saves). `args` is a single command-line string parsed by
    // the OS/shell, so callers quote paths with spaces themselves. Returns false if
    // unsupported or launch failed. The web build has no host process control and
    // inherits the default.
    virtual bool LaunchProcess(const char* path, const char* args, const char* workingDir)
    {
        (void)path;
        (void)args;
        (void)workingDir;
        return false;
    }

    // Start the emulator, the process this app OWNS: it is remembered, so TerminateLaunchedProcess can stop
    // it before a relaunch, and at most one is owned at a time -- starting another stops the previous
    // one first. `args` are the emulator's arguments, one literal value each (see LaunchTool): a ROM
    // called  Game$(x).cue  or  it's.cue  arrives unchanged, which a command-line string cannot promise.
    // A NULL workingDir is the exe's folder, and MEDNAFEN_HOME is pointed at it. `path` is resolved against
    // the current directory BEFORE the working directory is applied. Returns false, with the reason in
    // `error` (when given), when nothing started.
    //
    // The default forwards to the string form of LaunchProcess with the arguments quoted for the Windows
    // command-line parser, which is what that platform consumes; a POSIX backend overrides this.
    virtual bool LaunchEmulator(const char* path, const std::vector<std::string>& args,
                                const char* workingDir, std::string* error)
    {
        const std::string line = sfe::JoinWindowsCommandLine(args);
        if (LaunchProcess(path, line.empty() ? nullptr : line.c_str(), workingDir)) return true;
        if (error) *error = std::string("Could not start ") + (path ? path : "(no program)") + ".";
        return false;
    }

    // Start an auxiliary program (a diff tool) and leave it alone: unlike LaunchProcess the child
    // is not remembered, so TerminateLaunchedProcess never stops it and starting one never
    // forgets the emulator. `args` are the program's arguments, one literal value each -- nothing
    // is parsed, split or expanded by a shell, so a path holding spaces, quotes or `$` arrives
    // unchanged. A NULL workingDir is the exe's folder. On macOS `path` may be an application
    // bundle (Foo.app). Returns false if unsupported or it did not start, with the reason in
    // `error` (when given) -- a missing program, a permission failure, an unusable working
    // directory -- rather than reporting success for a launch that never happened.
    virtual bool LaunchTool(const char* path, const std::vector<std::string>& args,
                            const char* workingDir, std::string* error)
    {
        (void)path;
        (void)args;
        (void)workingDir;
        if (error) *error = "This build cannot start other programs.";
        return false;
    }

    // Stop the emulator most recently started by LaunchEmulator/LaunchProcess, if it is still running.
    // Bounded: a process that ignores the polite request is forced down after a short grace period, and
    // a hung one cannot hold the UI thread.
    // Used to *relaunch* — start a fresh emulator with a different game rather than leaving
    // the old one running and stacking a second instance. Only affects a process this app
    // launched (a user-started emulator is never touched). No-op if none was launched, it
    // already exited, or the backend has no process control (web/headless).
    virtual void TerminateLaunchedProcess() {}

    // Whether the emulator LaunchEmulator started is still running: 1 yes, 0 it has exited, -1 this backend
    // cannot tell (or holds no handle to it). App drops its ownership on 0, so an emulator the user closed by
    // hand is not mistaken for one Launch can replace -- the live source reattaches to whatever starts next,
    // possibly an emulator the app did not start.
    virtual int LaunchedEmulatorRunning() { return -1; }

    // Stop the owned emulator and say whether it is GONE. False, with the reason in `error`, when it would
    // not exit: it is still running and still owned, so the caller must not start a replacement (two
    // emulators, the old one still holding the live endpoint). The default stops it the way
    // TerminateLaunchedProcess does and reports success.
    virtual bool StopEmulator(std::string* error)
    {
        (void)error;
        TerminateLaunchedProcess();
        return true;
    }

    // --- HTTPS GET (Seam C, optional). The one network primitive the portable app
    // needs — currently only the update check (UpdateChecker) uses it. Kept minimal and
    // synchronous on purpose: the caller runs it on a worker thread, so each platform only
    // has to implement a blocking "fetch this URL" (Windows: WinHTTP; native desktop /
    // macOS: libcurl; browser: unsupported — the web build is always the freshest). ---
    struct HttpResponse
    {
        bool        ok = false;   // transport succeeded (a reply was received)
        long        status = 0;   // HTTP status code (200, 404, …) when ok
        std::string body;         // response body when ok
        std::string error;        // human-readable reason when !ok
    };

    // Blocking HTTPS GET of 'url' with the given User-Agent (GitHub's API requires one).
    // Returns false with out.error set on any transport failure or if unsupported by this
    // platform (the default). MUST be called off the UI thread — it blocks until the
    // request completes or times out.
    virtual bool HttpsGet(const std::string& url, const std::string& userAgent,
                          HttpResponse& out)
    {
        (void)url;
        (void)userAgent;
        out.ok = false;
        out.error = "Online update check is not available in this build.";
        return false;
    }

    // --- Audio output (optional). The Sound panel's per-voice Play uses this to preview an
    // SCSP sample. Fire-and-forget playback of one short interleaved 16-bit PCM buffer on the
    // default output device; a new Play replaces the previous one. Base is a no-op so a build
    // with no audio backend simply can't preview (HasAudio() gates the button). ---
    virtual bool HasAudio() { return false; }
    virtual bool PlayAudio(const int16_t* pcm, size_t frames, int sampleRate, int channels)
    {
        (void)pcm; (void)frames; (void)sampleRate; (void)channels;
        return false;   // no audio output in this build
    }

    // --- Native OS menu bar (optional). A backend with a real window menu (Win32 HMENU)
    // mirrors the ImGui top toolbar as an OS menu attached to the window: App hands it the
    // per-frame NativeMenuState (SyncNativeMenu) and drains selections (DrainNativeMenu) back
    // into the same TopBarCommand path, so every side effect still runs through App. The SDL2
    // backends have no OS menu-bar API, so they inherit these no-ops and keep the ImGui toolbar.
    // App only uses these under the compile-time SE_NATIVE_MENUBAR (the Win32 build). ---
    virtual void SyncNativeMenu(const NativeMenuState& state) { (void)state; }
    virtual void DrainNativeMenu(std::vector<NativeMenuAction>& out) { (void)out; }
};

// Recreate 'tex' when the target size changes, destroying the old one; updates the cached
// width/height and returns the (possibly new) handle. Every panel that shows a core-decoded
// image needs this same lifetime rule, so it lives beside the texture bridge it uses.
inline TextureHandle EnsureTexture(IPlatform& platform, TextureHandle tex, int& curW,
                                   int& curH, int w, int h)
{
    if (w == curW && h == curH && tex != 0)
    {
        return tex;
    }
    if (tex != 0) platform.DestroyTexture(tex);
    curW = w;
    curH = h;
    return platform.CreateTexture(w, h);
}

}  // namespace sfe
