// The window on Windows, drawn with DirectX 11.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "log.h"
#include "setup.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace fs = std::filesystem;
using Files = std::vector<fs::path>;

namespace {

#define WIDE2(x) L##x
#define WIDE(x) WIDE2(x)
constexpr wchar_t kClass[] = WIDE(EDITION_ID);

template <class T> void drop(T*& p) { if (p) p->Release(); p = nullptr; }

fs::path known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

fs::path program() {
    std::wstring s(32768, L'\0');
    s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
    return s;
}

struct Window {
    HWND w = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* chain = nullptr;
    ID3D11RenderTargetView* target = nullptr;
    photo::App* app = nullptr;
    HMONITOR monitor = nullptr;
    Files waiting;                      // came in while a frame or a dialog was going on
    bool drawing = false, resized = false, scaled = false, asked = false;

    bool startCard() {
        DXGI_SWAP_CHAIN_DESC d = {};
        d.BufferCount = 2;
        d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.OutputWindow = w;
        d.SampleDesc.Count = 1;
        d.Windowed = TRUE;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        // a computer without a usable graphics card gets the one Windows brings in software
        for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
            for (DXGI_SWAP_EFFECT effect : {DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_SWAP_EFFECT_DISCARD}) {
                d.SwapEffect = effect;
                if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &d, &chain, &device, nullptr, &context)))
                    return ImGui_ImplDX11_Init(device, context);
            }
        return false;
    }
    void endCard() {
        ImGui_ImplDX11_Shutdown();
        drop(target); drop(chain); drop(context); drop(device);
    }
    void takeProfile() {
        const HMONITOR now = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
        if (now == monitor) return;
        monitor = now;
        MONITORINFOEXW info = {};
        info.cbSize = sizeof info;
        photo::Bytes icc;
        if (GetMonitorInfoW(now, &info))
            if (HDC dc = CreateDCW(info.szDevice, info.szDevice, nullptr, nullptr)) {
                std::wstring name(1024, L'\0');
                DWORD n = DWORD(name.size());
                if (GetICMProfileW(dc, &n, name.data())) {
                    std::ifstream f(fs::path(name.c_str()), std::ios::binary);
                    icc.assign(std::istreambuf_iterator<char>(f), {});
                }
                DeleteDC(dc);
            }
        app->screen(icc);
    }
    void frame() {
        if (drawing || !app || !chain || app->done()) return;
        drawing = true;
        if (!waiting.empty()) app->open(std::exchange(waiting, {}));
        if (std::exchange(asked, false)) app->askToClose();
        if (std::exchange(scaled, false)) photo::App::style(ImGui_ImplWin32_GetDpiScaleForHwnd(w));
        takeProfile();
        if (std::exchange(resized, false)) {
            drop(target);
            chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
        }
        if (!target) {
            ID3D11Texture2D* back = nullptr;
            if (SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)))) device->CreateRenderTargetView(back, nullptr, &target);
            drop(back);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        app->frame();
        ImGui::Render();
        if (target) {
            const float black[4] = {0.04f, 0.04f, 0.05f, 1};
            context->OMSetRenderTargets(1, &target, nullptr);
            context->ClearRenderTargetView(target, black);
        }
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const HRESULT r = chain->Present(1, 0);
        if (r == DXGI_ERROR_DEVICE_REMOVED || r == DXGI_ERROR_DEVICE_RESET) {
            // the driver was updated or gave up: start again with what is there now
            logLine("The window lost its graphics card.");
            endCard();
            startCard();
        }
        SetWindowTextW(w, fs::u8path(app->title()).c_str());
        drawing = false;
    }
} win;

LRESULT CALLBACK happened(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_COPYDATA) {
        // a second photo while this window is open
        const auto* d = reinterpret_cast<const COPYDATASTRUCT*>(b);
        if (!win.app || win.app->done() || !d || d->dwData != 1) return FALSE;
        const std::wstring all(static_cast<const wchar_t*>(d->lpData), d->cbData / sizeof(wchar_t));
        for (size_t i = 0; i < all.size();) {
            const size_t e = std::min(all.find(L'\0', i), all.size());
            if (e > i) win.waiting.push_back(all.substr(i, e - i));
            i = e + 1;
        }
        if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
        SetForegroundWindow(w);
        PostMessageW(w, WM_NULL, 0, 0);
        return TRUE;
    }
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(w, m, a, b)) return TRUE;
    switch (m) {
    case WM_SIZE:
        if (a != SIZE_MINIMIZED) win.resized = true;
        return 0;
    case WM_ENTERSIZEMOVE: SetTimer(w, 1, 15, nullptr); return 0;      // Windows holds the loop while a window is dragged
    case WM_EXITSIZEMOVE: KillTimer(w, 1); return 0;
    case WM_TIMER: win.frame(); return 0;
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<const RECT*>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        win.scaled = true;
        return 0;
    }
    case WM_DISPLAYCHANGE: win.monitor = nullptr; return 0;
    case WM_GETMINMAXINFO: {
        const float s = ImGui_ImplWin32_GetDpiScaleForHwnd(w);
        reinterpret_cast<MINMAXINFO*>(b)->ptMinTrackSize = {LONG(1000 * s), LONG(620 * s)};
        return 0;
    }
    case WM_DROPFILES: {
        const HDROP h = reinterpret_cast<HDROP>(a);
        const UINT n = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; i++) {
            std::wstring s(DragQueryFileW(h, i, nullptr, 0) + 1, L'\0');
            s.resize(DragQueryFileW(h, i, s.data(), UINT(s.size())));
            win.waiting.push_back(s);
        }
        DragFinish(h);
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((a & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_CLOSE: win.asked = true; return 0;
    case WM_QUERYENDSESSION: return TRUE;
    }
    return DefWindowProcW(w, m, a, b);
}

const COMDLG_FILTERSPEC kPhotos[] = {{L"Photos", L"*.tif;*.tiff;*.jpg;*.jpeg;*.png"}};

Files askOpen() {
    Files r;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return r;
    DWORD o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM);
    d->SetFileTypes(1, kPhotos);
    IShellItemArray* all = nullptr;
    if (SUCCEEDED(d->Show(win.w)) && SUCCEEDED(d->GetResults(&all))) {
        DWORD n = 0;
        all->GetCount(&n);
        for (DWORD i = 0; i < n; i++) {
            IShellItem* one = nullptr;
            PWSTR p = nullptr;
            if (SUCCEEDED(all->GetItemAt(i, &one)) && SUCCEEDED(one->GetDisplayName(SIGDN_FILESYSPATH, &p))) r.push_back(p);
            CoTaskMemFree(p);
            drop(one);
        }
    }
    drop(all);
    drop(d);
    return r;
}

fs::path askSave(const fs::path& like) {
    fs::path r;
    IFileSaveDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return r;
    const std::wstring kind = like.extension().wstring(), pattern = L"*" + kind;
    const COMDLG_FILTERSPEC f = {L"Photo", pattern.c_str()};
    d->SetFileTypes(1, &f);
    if (!kind.empty()) d->SetDefaultExtension(kind.c_str() + 1);
    d->SetFileName(like.filename().c_str());
    IShellItem* folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(like.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folder)))) d->SetFolder(folder);
    drop(folder);
    IShellItem* one = nullptr;
    PWSTR p = nullptr;
    if (SUCCEEDED(d->Show(win.w)) && SUCCEEDED(d->GetResult(&one)) && SUCCEEDED(one->GetDisplayName(SIGDN_FILESYSPATH, &p))) r = p;
    CoTaskMemFree(p);
    drop(one);
    drop(d);
    return r;
}

// gives the photos to the window that is already open, if there is one
bool handOver(const Files& files) {
    const HWND w = FindWindowW(kClass, nullptr);
    if (!w) return false;
    std::wstring all;
    for (auto& f : files) all += f.wstring() + L'\0';
    COPYDATASTRUCT d = {1, DWORD(all.size() * sizeof(wchar_t)), all.data()};
    DWORD owner = 0;
    GetWindowThreadProcessId(w, &owner);
    AllowSetForegroundWindow(owner);
    DWORD_PTR took = 0;
    return SendMessageTimeoutW(w, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&d), SMTO_NORMAL, 10000, &took) && took;
}

int run(HINSTANCE self, const Files& files, bool inMenu) {
    const std::wstring once = std::wstring(L"Local\\") + kClass;
    const HANDLE only = CreateMutexW(nullptr, FALSE, once.c_str());
    // the first one may still be opening its window, or closing it
    while (WaitForSingleObject(only, 0) == WAIT_TIMEOUT) {
        if (handOver(files)) return 0;
        Sleep(100);
    }

    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.lpfnWndProc = happened;
    c.hInstance = self;
    c.hIcon = LoadIconW(self, MAKEINTRESOURCEW(1));
    c.hIconSm = static_cast<HICON>(LoadImageW(self, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    c.hbrBackground = CreateSolidBrush(RGB(17, 17, 20));
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    POINT mouse = {};
    GetCursorPos(&mouse);
    const HMONITOR on = MonitorFromPoint(mouse, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info = {};
    info.cbSize = sizeof info;
    GetMonitorInfoW(on, &info);
    const float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(on);
    const RECT& r = info.rcWork;
    const int wide = std::min(int(1440 * scale), int(r.right - r.left)), high = std::min(int(940 * scale), int(r.bottom - r.top));
    win.w = CreateWindowExW(0, kClass, WIDE(PRODUCT_NAME), WS_OVERLAPPEDWINDOW, r.left + (r.right - r.left - wide) / 2, r.top + (r.bottom - r.top - high) / 2,
                            wide, high, nullptr, nullptr, self, nullptr);
    if (!win.w) return 1;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(win.w, 20, &dark, sizeof dark);
    DragAcceptFiles(win.w, TRUE);

    ImGui::CreateContext();
    photo::App::style(scale);
    ImGui_ImplWin32_Init(win.w);
    if (!win.startCard()) {
        MessageBoxW(win.w, L"The window can't be drawn: DirectX 11 is missing. A new graphics driver usually helps.", WIDE(PRODUCT_NAME), MB_ICONERROR);
        return 1;
    }
    {
        photo::System s;
        s.memory = known(FOLDERID_LocalAppData) / PRODUCT_NAME;
        s.resources = program().parent_path() / "Resources";
        s.wake = [w = win.w] { PostMessageW(w, WM_NULL, 0, 0); };
        s.open = askOpen;
        s.saveAs = askSave;
        const photo::Words say = photo::words(inMenu);
        s.how = say.how; s.hint = say.hint;
        photo::App app(s);
        win.app = &app;
        app.open(files);
        ShowWindow(win.w, high >= r.bottom - r.top ? SW_MAXIMIZE : SW_SHOWNORMAL);
        SetForegroundWindow(win.w);
        while (!app.done()) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, app.moving() ? 10 : 500, QS_ALLINPUT);
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            if (IsIconic(win.w) && !app.moving()) continue;
            win.frame();
        }
        ShowWindow(win.w, SW_HIDE);
        win.app = nullptr;
    }
    win.endCard();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    DestroyWindow(win.w);
    ReleaseMutex(only);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE self, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    Files files;
    std::error_code e;
    for (int i = 1; i < n; i++) files.push_back(fs::absolute(a[i], e));
    LocalFree(a);
    const fs::path adobe = known(FOLDERID_RoamingAppData) / "Adobe";
    const std::wstring first = files.empty() ? L"" : files[0].filename().wstring();
    if (first == L"--remove") { if (photo::kForLightroom) photo::removeFromLightroom(adobe); return 0; }
    const bool in = photo::kForLightroom && photo::addToLightroom(adobe, program());
    if (first == L"--setup") return 0;                  // the installer
    return run(self, files, in);
}
