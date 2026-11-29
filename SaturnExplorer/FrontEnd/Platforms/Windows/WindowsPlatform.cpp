#include "WindowsPlatform.h"

#include <commdlg.h>
#include <ole2.h>       // OleInitialize (required by the modern folder picker)
#include <shlobj.h>     // SHBrowseForFolder (PickDirectory)
#include <shellapi.h>   // ShellExecute (RevealPath)
#include <winhttp.h>    // HttpsGet (update check)
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <tchar.h>

#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx11.h"

#include "FileWrite.h"   // checked, staged writes -- see the SaveFile contract
#include "Platform/CommandLine.h"   // LaunchTool: arguments -> one correctly quoted command line
#include "Theme.h"
#include "Resource.h"

// Forward declared in the Win32 backend; handles ImGui's own input messages.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                             WPARAM wParam, LPARAM lParam);

namespace sfe
{

WindowsPlatform* WindowsPlatform::sInstance = nullptr;

bool WindowsPlatform::Initialize(const PlatformConfig& config)
{
    sInstance = this;

    // BIF_NEWDIALOGSTYLE requires COM/OLE to be initialized on the calling thread.
    // Without this, SHBrowseForFolder can hang while dismissing the dialog on some
    // Windows versions—the apparent freeze after setting the Data Directory.
    mOleInitialized = SUCCEEDED(::OleInitialize(nullptr));

    // Make the process DPI-aware BEFORE creating the window. Without this,
    // Windows renders the app at 96 DPI and bitmap-stretches it up on a
    // high-DPI display — the cause of the blur. Now the app draws at native
    // resolution and we scale the UI ourselves (below) so it stays crisp.
    ImGui_ImplWin32_EnableDpiAwareness();

    const HINSTANCE module = ::GetModuleHandleW(nullptr);
    const HICON appIcon = static_cast<HICON>(::LoadImageW(
        module, MAKEINTRESOURCEW(IDI_SATURN_EXPLORER), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), LR_SHARED));
    const HICON appIconSmall = static_cast<HICON>(::LoadImageW(
        module, MAKEINTRESOURCEW(IDI_SATURN_EXPLORER), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_SHARED));

    mWindowClass = { sizeof(mWindowClass), CS_CLASSDC, WndProc, 0L, 0L,
                     module, appIcon, nullptr, nullptr, nullptr,
                     L"SaturnExplorerWindow", appIconSmall };
    ::RegisterClassExW(&mWindowClass);

    mHwnd = ::CreateWindowW(mWindowClass.lpszClassName, L"Saturn Explorer",
                            WS_OVERLAPPEDWINDOW, 100, 100, config.mWidth, config.mHeight,
                            nullptr, nullptr, mWindowClass.hInstance, nullptr);
    if (!mHwnd)
    {
        ::UnregisterClassW(mWindowClass.lpszClassName, mWindowClass.hInstance);
        if (mOleInitialized) { ::OleUninitialize(); mOleInitialized = false; }
        return false;
    }

    if (!CreateDeviceD3D())
    {
        CleanupDeviceD3D();
        ::DestroyWindow(mHwnd);
        ::UnregisterClassW(mWindowClass.lpszClassName, mWindowClass.hInstance);
        if (mOleInitialized) { ::OleUninitialize(); mOleInitialized = false; }
        return false;
    }

    // Attach the native menu bar to the window. It stays empty until App's first
    // SyncNativeMenu() builds it from the current state.
    mMenuBar.Attach(mHwnd);

    ::ShowWindow(mHwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(mHwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.ConfigDpiScaleFonts = true;
    io.ConfigDpiScaleViewports = true;

    sfe::ApplyTheme(ImGui::GetStyle());   // Saturn Explorer theme (shared, portable)
    sfe::LoadFonts(io);                   // embedded proportional UI font

    // Scale the whole UI to the window's DPI so it is both crisp and the right
    // physical size. FontScaleDpi is the per-monitor factor; FontScaleMain remains
    // the user/application scale and must not also receive the DPI value.
    const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(mHwnd);
    if (dpiScale > 0.0f)
    {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(dpiScale);
        style.FontScaleDpi = dpiScale;
    }

    ImGui_ImplWin32_Init(mHwnd);
    ImGui_ImplDX11_Init(mDevice, mDeviceContext);
    return true;
}

void WindowsPlatform::Shutdown()
{
    StopAudio();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    if (mHwnd)
    {
        mMenuBar.Detach();
        ::DestroyWindow(mHwnd);
        mHwnd = nullptr;
    }
    ::UnregisterClassW(mWindowClass.lpszClassName, mWindowClass.hInstance);
    if (mOleInitialized)
    {
        ::OleUninitialize();
        mOleInitialized = false;
    }
    sInstance = nullptr;
}

void WindowsPlatform::AcknowledgeClose()
{
    // The app confirmed the close: actually destroy the window now, which posts WM_QUIT and
    // ends the message loop on the next PumpEvents().
    mCloseRequested = false;
    if (mHwnd) ::DestroyWindow(mHwnd);
}

bool WindowsPlatform::PumpEvents()
{
    MSG msg;
    while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE))
    {
        ::TranslateMessage(&msg);
        ::DispatchMessage(&msg);
        if (msg.message == WM_QUIT)
        {
            return false;
        }
    }
    return true;
}

void WindowsPlatform::BeginFrame()
{
    // Handle a pending resize requested from WndProc.
    if (mResizeWidth != 0 && mResizeHeight != 0)
    {
        CleanupRenderTarget();
        mSwapChain->ResizeBuffers(0, mResizeWidth, mResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
        mResizeWidth = 0;
        mResizeHeight = 0;
        CreateRenderTarget();
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

void WindowsPlatform::EndFrame()
{
    ImGui::Render();

    const ImVec4 bg = sfe::ui::AppBackground();
    const float clearColor[4] = { bg.x, bg.y, bg.z, bg.w };
    mDeviceContext->OMSetRenderTargets(1, &mRenderTargetView, nullptr);
    mDeviceContext->ClearRenderTargetView(mRenderTargetView, clearColor);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    // Multi-viewport (undocked panels dragged outside the main window).
    ImGuiIO& io = ImGui::GetIO();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }

    HRESULT hr = mSwapChain->Present(1, 0);  // vsync
    mbSwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
}

TextureHandle WindowsPlatform::CreateTexture(int width, int height)
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    ID3D11Texture2D* texture = nullptr;
    if (FAILED(mDevice->CreateTexture2D(&desc, nullptr, &texture)))
    {
        return 0;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;

    ID3D11ShaderResourceView* srv = nullptr;
    HRESULT hr = mDevice->CreateShaderResourceView(texture, &srvDesc, &srv);
    texture->Release();  // the SRV keeps the resource alive
    if (FAILED(hr))
    {
        return 0;
    }
    // Match ImGui's idiom (via intptr_t) so this is correct on 32-bit too.
    return (TextureHandle)(intptr_t)srv;
}

void WindowsPlatform::UpdateTexture(TextureHandle handle, const void* rgba,
                                    int width, int height)
{
    if (!handle || !rgba)
    {
        return;
    }

    ID3D11ShaderResourceView* srv = (ID3D11ShaderResourceView*)(intptr_t)handle;
    ID3D11Resource* resource = nullptr;
    srv->GetResource(&resource);

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(mDeviceContext->Map(resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        const uint8_t* src = static_cast<const uint8_t*>(rgba);
        uint8_t* dst = static_cast<uint8_t*>(mapped.pData);
        const size_t rowBytes = static_cast<size_t>(width) * 4;
        for (int y = 0; y < height; ++y)
        {
            std::memcpy(dst + y * mapped.RowPitch, src + y * rowBytes, rowBytes);
        }
        mDeviceContext->Unmap(resource, 0);
    }
    resource->Release();
}

void WindowsPlatform::DestroyTexture(TextureHandle handle)
{
    if (!handle)
    {
        return;
    }
    ((ID3D11ShaderResourceView*)(intptr_t)handle)->Release();
}

bool WindowsPlatform::OpenFileDialog(std::string& outPath)
{
    char file[MAX_PATH] = {};
    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mHwnd;
    ofn.lpstrFilter = "All Files\0*.*\0Memory Dumps\0*.bin;*.dump;*.sav\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;

    if (!::GetOpenFileNameA(&ofn))
    {
        return false;
    }
    outPath = file;
    return true;
}

bool WindowsPlatform::OpenFileDialogFiltered(std::string& outPath, const char* filterLabel,
                                             const char* extCsv)
{
    // Build a double-NUL-terminated GetOpenFileName filter: "<label>\0*.a;*.b\0All Files\0*.*\0".
    // extCsv is "cue,chd,iso"; turn it into "*.cue;*.chd;*.iso".
    std::string pats;
    for (const char* p = extCsv ? extCsv : ""; *p; )
    {
        const char* comma = std::strchr(p, ',');
        const size_t len = comma ? static_cast<size_t>(comma - p) : std::strlen(p);
        if (len)
        {
            if (!pats.empty()) pats += ';';
            pats += "*.";
            pats.append(p, len);
        }
        p += len;
        if (comma) ++p;
    }
    std::string filter = (filterLabel ? filterLabel : "Files");
    filter.push_back('\0');
    filter += pats;
    filter.push_back('\0');
    filter += "All Files";
    filter.push_back('\0');
    filter += "*.*";
    filter.push_back('\0');
    filter.push_back('\0');

    char file[MAX_PATH] = {};
    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mHwnd;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!::GetOpenFileNameA(&ofn))
    {
        return false;
    }
    outPath = file;
    return true;
}

SaveOutcome WindowsPlatform::SaveFile(const char* suggestedName, const void* data, size_t size)
{
    char file[MAX_PATH] = {};
    if (suggestedName)
    {
        std::strncpy(file, suggestedName, MAX_PATH - 1);
    }
    // Generic saver: the caller's 'suggestedName' carries the extension, so this
    // stays format-agnostic (no dump-specific filter baked into the platform seam).
    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mHwnd;
    ofn.lpstrFilter = "All Files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;

    // GetSaveFileName returning zero is a dismissed dialog unless CommDlg has an error to
    // report, which is the one case here that is not the user's choice.
    if (!::GetSaveFileNameA(&ofn))
    {
        return (::CommDlgExtendedError() == 0) ? SaveOutcome::Cancelled : SaveOutcome::Failed;
    }
    // Staged and close-checked by WriteFileAtomically, so a save that runs out of disk
    // reports it and leaves whatever was at that path intact.
    std::string error;
    if (!WriteFileAtomically(file, data, size, error)) return SaveOutcome::Failed;
    mLastSavedPath = file;
    return SaveOutcome::Saved;
}

bool WindowsPlatform::PickDirectory(std::string& outPath)
{
    // SHBrowseForFolder: a folder picker with no COM init required.
    char display[MAX_PATH] = {};
    BROWSEINFOA bi = {};
    bi.hwndOwner = mHwnd;
    bi.pszDisplayName = display;
    bi.lpszTitle = "Select the game's data directory";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

    LPITEMIDLIST pidl = ::SHBrowseForFolderA(&bi);
    if (!pidl)
    {
        return false;   // cancelled
    }
    char path[MAX_PATH] = {};
    const bool ok = ::SHGetPathFromIDListA(pidl, path) != FALSE;
    ::CoTaskMemFree(pidl);
    if (ok)
    {
        outPath = path;
    }
    return ok;
}

bool WindowsPlatform::RevealPath(const char* path)
{
    if (!path || !*path)
    {
        return false;
    }
    // Open Explorer with the file selected: explorer.exe /select,"C:\path\file".
    std::string args = "/select,\"";
    args += path;
    args += "\"";
    const HINSTANCE r = ::ShellExecuteA(nullptr, "open", "explorer.exe",
                                        args.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(r) > 32;   // >32 == success per the API
}

bool WindowsPlatform::OpenURL(const char* url)
{
    if (!url || !*url)
    {
        return false;
    }
    // The shell "open" verb on an http(s):// URL launches the default browser.
    const HINSTANCE r = ::ShellExecuteA(nullptr, "open", url, nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(r) > 32;   // >32 == success per the API
}

bool WindowsPlatform::LaunchProcess(const char* path, const char* args, const char* workingDir)
{
    if (!path || !*path)
    {
        return false;
    }
    // Per the IPlatform contract, a NULL workingDir means "the exe's own folder" so
    // the launched emulator finds its config/saves; derive it from the path.
    std::string derived;
    if (!(workingDir && *workingDir))
    {
        const std::string p = path;
        const size_t slash = p.find_last_of("/\\");
        if (slash != std::string::npos) derived = p.substr(0, slash);
        workingDir = derived.empty() ? nullptr : derived.c_str();
    }
    // Pin Mednafen's base directory (config, firmware/, saves) to the exe's own folder so a
    // launch is deterministic regardless of the ambient environment. Mednafen derives its
    // base from MEDNAFEN_HOME if set, else HOME + "\.mednafen", else the exe's folder (see
    // its drivers/main.cpp GetBaseDirectory). When SE is started from a shell that exports
    // HOME (Git Bash / MSYS2), Mednafen would otherwise root itself at %HOME%\.mednafen — a
    // different tree from the patched checkout, without the Saturn BIOS — and fail to boot
    // the disc. Pointing MEDNAFEN_HOME at the exe's folder puts it on the checkout SE
    // validated (Validate() looks for firmware/ next to the exe, the same place). Derived
    // from the exe path, not workingDir, so a custom working directory can't move the base
    // away from its firmware/config. The child inherits this because ShellExecuteEx uses our
    // environment; it's inert for other emulators, which never read it.
    {
        const std::string exePath = path;
        const size_t slash = exePath.find_last_of("/\\");
        if (slash != std::string::npos)
            ::SetEnvironmentVariableA("MEDNAFEN_HOME", exePath.substr(0, slash).c_str());
    }
    // ShellExecuteEx (not plain ShellExecute) so SEE_MASK_NOCLOSEPROCESS hands back the new
    // process handle — kept so a relaunch can stop the old emulator first. The lpParameters
    // string is parsed by the launched program's CRT, so a quoted "<rom>" survives spaces.
    SHELLEXECUTEINFOA sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = "open";
    sei.lpFile = path;
    sei.lpParameters = (args && *args) ? args : nullptr;
    sei.lpDirectory = workingDir;
    sei.nShow = SW_SHOWNORMAL;
    if (!::ShellExecuteExA(&sei)) return false;
    if (mLaunchedProcess) ::CloseHandle(mLaunchedProcess);   // drop the previous handle
    mLaunchedProcess = sei.hProcess;   // may be NULL if the target reused an existing process
    return true;
}

bool WindowsPlatform::LaunchTool(const char* path, const std::vector<std::string>& args,
                                 const char* workingDir, std::string* error)
{
    if (!path || !*path)
    {
        if (error) *error = "No program was given.";
        return false;
    }
    std::string derived;
    if (!(workingDir && *workingDir))
    {
        const std::string p = path;
        const size_t slash = p.find_last_of("/\\");
        if (slash != std::string::npos) derived = p.substr(0, slash);
        workingDir = derived.empty() ? nullptr : derived.c_str();
    }
    // No SEE_MASK_NOCLOSEPROCESS: the handle is not kept, so the tool is never terminated by a
    // relaunch and the emulator's handle in mLaunchedProcess is not replaced.
    // Each argument is quoted for the Windows command-line parser, so a path arrives as one value.
    const std::string params = sfe::JoinWindowsCommandLine(args);
    SHELLEXECUTEINFOA sei = {};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = "open";
    sei.lpFile = path;
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.lpDirectory = workingDir;
    sei.nShow = SW_SHOWNORMAL;
    if (::ShellExecuteExA(&sei)) return true;
    if (error) *error = std::string(path) + ": ShellExecute failed (error " + std::to_string(::GetLastError()) + ").";
    return false;
}

namespace
{
// Asks every top-level window of process 'pid' to close, as its own close button would: Mednafen then
// exits the normal way, writing its configuration and the game's backup memory.
BOOL CALLBACK CloseWindowOfProcess(HWND hwnd, LPARAM pid)
{
    DWORD owner = 0;
    ::GetWindowThreadProcessId(hwnd, &owner);
    if (owner == static_cast<DWORD>(pid) && ::IsWindowVisible(hwnd)) ::PostMessageA(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}
}  // namespace

bool WindowsPlatform::StopEmulator(std::string* error)
{
    // A polite close, a short grace, then TerminateProcess, as the POSIX backend does with SIGTERM and SIGKILL.
    // Both waits are bounded, so an emulator that ignores the request cannot hold the UI (a relaunch calls this
    // on the UI thread) for more than about 2.5 s. The caller starts a replacement only on true: the old
    // process must be gone, or the new one would find the live endpoint (and Mednafen's base directory) taken.
    if (!mLaunchedProcess) return true;
    if (::WaitForSingleObject(mLaunchedProcess, 0) == WAIT_TIMEOUT)
    {
        ::EnumWindows(CloseWindowOfProcess, static_cast<LPARAM>(::GetProcessId(mLaunchedProcess)));
        if (::WaitForSingleObject(mLaunchedProcess, 1500) == WAIT_TIMEOUT)
        {
            ::TerminateProcess(mLaunchedProcess, 0);
            if (::WaitForSingleObject(mLaunchedProcess, 1000) == WAIT_TIMEOUT)
            {
                // Still running and still owned: keep the handle, so a later attempt can try again.
                if (error) *error = "The running emulator did not exit, so a new one was not started.";
                return false;
            }
        }
    }
    ::CloseHandle(mLaunchedProcess);
    mLaunchedProcess = nullptr;
    return true;
}

void WindowsPlatform::TerminateLaunchedProcess()
{
    if (!mLaunchedProcess) return;
    // Only terminate if it's still running (don't signal a handle whose process already exited).
    if (::WaitForSingleObject(mLaunchedProcess, 0) == WAIT_TIMEOUT)
    {
        ::TerminateProcess(mLaunchedProcess, 0);
    }
    ::CloseHandle(mLaunchedProcess);
    mLaunchedProcess = nullptr;
}

bool WindowsPlatform::CreateDeviceD3D()
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = mHwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createFlags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createFlags, levels, 2,
        D3D11_SDK_VERSION, &sd, &mSwapChain, &mDevice, &featureLevel, &mDeviceContext);
    if (hr == DXGI_ERROR_UNSUPPORTED)
    {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, createFlags, levels, 2,
            D3D11_SDK_VERSION, &sd, &mSwapChain, &mDevice, &featureLevel, &mDeviceContext);
    }
    if (FAILED(hr))
    {
        return false;
    }

    CreateRenderTarget();
    return true;
}

void WindowsPlatform::CleanupDeviceD3D()
{
    CleanupRenderTarget();
    if (mSwapChain)      { mSwapChain->Release(); mSwapChain = nullptr; }
    if (mDeviceContext)  { mDeviceContext->Release(); mDeviceContext = nullptr; }
    if (mDevice)         { mDevice->Release(); mDevice = nullptr; }
}

void WindowsPlatform::CreateRenderTarget()
{
    ID3D11Texture2D* backBuffer = nullptr;
    mSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (backBuffer)
    {
        mDevice->CreateRenderTargetView(backBuffer, nullptr, &mRenderTargetView);
        backBuffer->Release();
    }
}

void WindowsPlatform::CleanupRenderTarget()
{
    if (mRenderTargetView)
    {
        mRenderTargetView->Release();
        mRenderTargetView = nullptr;
    }
}

LRESULT WINAPI WindowsPlatform::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
    {
        return true;
    }

    switch (msg)
    {
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED && sInstance)
        {
            sInstance->mResizeWidth = static_cast<UINT>(LOWORD(lparam));
            sInstance->mResizeHeight = static_cast<UINT>(HIWORD(lparam));
        }
        return 0;
    case WM_DPICHANGED:
        if (sInstance && ImGui::GetCurrentContext())
        {
            const float dpiScale = static_cast<float>(HIWORD(wparam)) / 96.0f;
            if (dpiScale > 0.0f)
            {
                ImGuiStyle& style = ImGui::GetStyle();
                // Reapply base geometry before scaling so repeated monitor changes
                // never compound the previous monitor's scale.
                sfe::ApplyTheme(style, sfe::GetThemeMode());
                style.ScaleAllSizes(dpiScale);
                style.FontScaleDpi = dpiScale;
            }
            const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
            ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                           suggested->right - suggested->left,
                           suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_COMMAND:
        // Native menu selection (no accelerator table, so lParam==0 and HIWORD==0). Forward it
        // to the menu bridge; App drains it into the shared TopBarCommand path next frame.
        if (sInstance && lparam == 0 && HIWORD(wparam) == 0 &&
            sInstance->mMenuBar.OnCommand(LOWORD(wparam)))
        {
            return 0;
        }
        break;
    case WM_INITMENUPOPUP:
        // A menu is about to open: refresh its enable/check/labels from the latest state.
        if (sInstance) { sInstance->mMenuBar.OnInitPopup(); return 0; }
        break;
    case WM_ENTERMENULOOP:
        if (sInstance) sInstance->mMenuBar.OnEnterMenuLoop();
        break;
    case WM_EXITMENULOOP:
        if (sInstance) sInstance->mMenuBar.OnExitMenuLoop();
        break;
    case WM_SYSCOMMAND:
        if ((wparam & 0xfff0) == SC_KEYMENU)  // disable ALT/F10 application-menu activation
        {
            return 0;
        }
        break;
    case WM_CLOSE:
        // Don't destroy the window yet: raise the close-request flag so the app can veto
        // (e.g. warn about unsaved patch changes). The app confirms via AcknowledgeClose(),
        // which calls DestroyWindow -> WM_DESTROY -> PostQuitMessage; CancelClose() clears it.
        if (sInstance) { sInstance->mCloseRequested = true; return 0; }
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

// HTTPS GET via WinHTTP — a system component, so no third-party dependency. Blocking;
// UpdateChecker calls it on a worker thread. Only the update check uses this today.
bool WindowsPlatform::HttpsGet(const std::string& url, const std::string& userAgent,
                               HttpResponse& out)
{
    auto widen = [](const std::string& s) {
        if (s.empty()) return std::wstring();
        int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
        std::wstring w(n, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
        return w;
    };

    const std::wstring wurl = widen(url);
    const std::wstring wagent = widen(userAgent);

    // Split the URL into host + path (and confirm it's HTTPS).
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = _countof(path);
    if (!::WinHttpCrackUrl(wurl.c_str(), (DWORD)wurl.size(), 0, &uc) ||
        uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        out.ok = false; out.error = "Invalid or non-HTTPS URL."; return false;
    }

    HINTERNET session = ::WinHttpOpen(wagent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { out.ok = false; out.error = "WinHttpOpen failed."; return false; }
    // Bound each phase (ms) so a stalled network can't hang the request for WinHTTP's ~60s
    // default — matters because the update check may be left running when the app quits.
    ::WinHttpSetTimeouts(session, 5000, 5000, 8000, 8000);

    bool ok = false;
    HINTERNET connect = ::WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET request = connect
        ? ::WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
        : nullptr;
    if (request &&
        ::WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                             WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        ::WinHttpReceiveResponse(request, nullptr))
    {
        DWORD status = 0, len = sizeof(status);
        ::WinHttpQueryHeaders(request,
                              WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                              WINHTTP_NO_HEADER_INDEX);
        out.status = (long)status;

        std::string body;
        DWORD avail = 0;
        do
        {
            avail = 0;
            if (!::WinHttpQueryDataAvailable(request, &avail)) break;
            if (avail == 0) break;
            std::vector<char> buf(avail);
            DWORD read = 0;
            if (!::WinHttpReadData(request, buf.data(), avail, &read)) break;
            body.append(buf.data(), read);
        } while (avail > 0);

        out.body = std::move(body);
        out.ok = true;
        ok = true;
    }
    else
    {
        out.ok = false;
        out.error = "WinHTTP request failed (no network, or GitHub unreachable).";
    }

    if (request) ::WinHttpCloseHandle(request);
    if (connect) ::WinHttpCloseHandle(connect);
    ::WinHttpCloseHandle(session);
    return ok;
}

// Audio preview via legacy waveOut. Fire-and-forget one PCM16 buffer; StopAudio() (called at
// the start of the next Play and on shutdown) resets and releases the device. The copied PCM
// lives in mWaveBuf so it stays valid for the duration of playback.
bool WindowsPlatform::PlayAudio(const int16_t* pcm, size_t frames, int sampleRate, int channels)
{
    if (!pcm || frames == 0)
    {
        return false;
    }
    if (channels < 1) channels = 1;
    if (sampleRate < kAudioMinRate || sampleRate > kAudioMaxRate) sampleRate = 44100;

    StopAudio();   // release any in-flight buffer/device first
    mWaveBuf.assign(pcm, pcm + frames * static_cast<size_t>(channels));

    WAVEFORMATEX wf = {};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = static_cast<WORD>(channels);
    wf.nSamplesPerSec = static_cast<DWORD>(sampleRate);
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = static_cast<WORD>(channels * 2);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    if (::waveOutOpen(&mWaveOut, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
    {
        mWaveOut = nullptr;
        return false;
    }
    mWaveHdr = WAVEHDR{};
    mWaveHdr.lpData = reinterpret_cast<LPSTR>(mWaveBuf.data());
    mWaveHdr.dwBufferLength = static_cast<DWORD>(mWaveBuf.size() * sizeof(int16_t));
    if (::waveOutPrepareHeader(mWaveOut, &mWaveHdr, sizeof(mWaveHdr)) != MMSYSERR_NOERROR ||
        ::waveOutWrite(mWaveOut, &mWaveHdr, sizeof(mWaveHdr)) != MMSYSERR_NOERROR)
    {
        StopAudio();
        return false;
    }
    return true;
}

void WindowsPlatform::StopAudio()
{
    if (mWaveOut)
    {
        ::waveOutReset(mWaveOut);   // stop playback so the header can be unprepared
        ::waveOutUnprepareHeader(mWaveOut, &mWaveHdr, sizeof(mWaveHdr));
        ::waveOutClose(mWaveOut);
        mWaveOut = nullptr;
        mWaveHdr = WAVEHDR{};
    }
}

}  // namespace sfe
