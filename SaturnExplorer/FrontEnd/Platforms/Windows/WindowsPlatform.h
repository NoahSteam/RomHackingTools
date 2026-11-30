// WindowsPlatform — the Win32 + Direct3D 11 implementation of IPlatform.
// Owns the window, the D3D11 device/swapchain, and the ImGui Win32 + DX11
// backends. This is the only file that touches OS/GPU APIs; the portable app
// depends solely on IPlatform. See ARCHITECTURE.md (Seam C).
#pragma once

#include <windows.h>
#include <mmsystem.h>   // waveOut audio preview (HWAVEOUT / WAVEHDR); link winmm
#include <d3d11.h>

#include <vector>

#include "Platform/IPlatform.h"
#include "Win32MenuBar.h"   // native HMENU menu bar (replaces the ImGui toolbar on Windows)

namespace sfe
{

class WindowsPlatform : public IPlatform
{
public:
    bool Initialize(const PlatformConfig& config) override;
    void Shutdown() override;

    bool PumpEvents() override;
    bool CloseRequested() override { return mCloseRequested; }
    void AcknowledgeClose() override;
    void CancelClose() override { mCloseRequested = false; }
    void BeginFrame() override;
    void EndFrame() override;

    TextureHandle CreateTexture(int width, int height) override;
    void UpdateTexture(TextureHandle handle, const void* rgba,
                       int width, int height) override;
    void DestroyTexture(TextureHandle handle) override;

    bool OpenFileDialog(std::string& outPath) override;
    SaveOutcome SaveFile(const char* suggestedName, const void* data, size_t size) override;
    std::string LastSavedPath() const override { return mLastSavedPath; }
    bool PickDirectory(std::string& outPath) override;
    bool HasHostFilesystem() override { return true; }
    bool OpenFileDialogFiltered(std::string& outPath, const char* filterLabel,
                                const char* extCsv) override;
    bool RevealPath(const char* path) override;
    bool OpenURL(const char* url) override;
    bool LaunchProcess(const char* path, const char* args, const char* workingDir) override;
    bool LaunchTool(const char* path, const std::vector<std::string>& args, const char* workingDir,
                    std::string* error) override;
    void TerminateLaunchedProcess() override;
    bool StopEmulator(std::string* error) override;
    int  LaunchedEmulatorRunning() override
    {
        if (!mLaunchedProcess) return -1;
        return ::WaitForSingleObject(mLaunchedProcess, 0) == WAIT_TIMEOUT ? 1 : 0;
    }
    bool HttpsGet(const std::string& url, const std::string& userAgent,
                  HttpResponse& out) override;

    // Audio preview via legacy waveOut (winmm). Fire-and-forget one PCM16 buffer; a new Play
    // resets the previous. Always available on Windows, so HasAudio() is true.
    bool HasAudio() override { return true; }
    bool PlayAudio(const int16_t* pcm, size_t frames, int sampleRate, int channels) override;

    // Native Win32 menu bar (mirrors the ImGui toolbar; see Win32MenuBar). WndProc feeds it
    // WM_COMMAND / menu-loop messages; App drives it through these two IPlatform hooks.
    void SyncNativeMenu(const NativeMenuState& state) override { mMenuBar.Sync(state); }
    void DrainNativeMenu(std::vector<NativeMenuAction>& out) override { mMenuBar.Drain(out); }

private:
    // Release any in-flight waveOut buffer/device. Called internally by PlayAudio (to
    // reset the previous preview) and Shutdown; not part of the IPlatform contract.
    void StopAudio();

    bool CreateDeviceD3D();
    void CleanupDeviceD3D();
    void CreateRenderTarget();
    void CleanupRenderTarget();

    static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    HWND                    mHwnd = nullptr;
    Win32MenuBar            mMenuBar;                  // native OS menu bar attached to mHwnd
    WNDCLASSEXW             mWindowClass {};
    ID3D11Device*           mDevice = nullptr;
    ID3D11DeviceContext*    mDeviceContext = nullptr;
    IDXGISwapChain*         mSwapChain = nullptr;
    ID3D11RenderTargetView* mRenderTargetView = nullptr;
    bool                    mbSwapChainOccluded = false;
    UINT                    mResizeWidth = 0;
    UINT                    mResizeHeight = 0;
    bool                    mOleInitialized = false;
    bool                    mCloseRequested = false;   // WM_CLOSE seen; awaiting app confirm
    HANDLE                  mLaunchedProcess = nullptr; // emulator we last launched (for relaunch)

    // waveOut audio preview state (the copied PCM must outlive playback, hence a member).
    HWAVEOUT                mWaveOut = nullptr;
    WAVEHDR                 mWaveHdr {};
    std::vector<int16_t>    mWaveBuf;

    static WindowsPlatform* sInstance;  // for the static WndProc
    std::string mLastSavedPath;   // the path the last successful SaveFile wrote (LastSavedPath)
};

}  // namespace sfe
