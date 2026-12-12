// Shared platform layer for the Neo showcase apps: Win32 window + Direct3D 11 +
// Dear ImGui backends. Follows ImGui's example_win32_directx11. The app itself
// (app.h) parses its own command-line flags.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <windows.h>
#include <shellapi.h>

#include <cstring>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

static ID3D11Device* g_device = nullptr;
static ID3D11DeviceContext* g_context = nullptr;
static IDXGISwapChain* g_swapChain = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static bool g_occluded = false;
static UINT g_resizeW = 0, g_resizeH = 0;
static HWND g_hwnd = nullptr;
static int g_minW = 1100, g_minH = 700;  // smaller while the app is in a compact mode

void PlatformSetWindowMode(bool compact, int clientW, int clientH, bool topmost) {
    if (!g_hwnd) return;
    if (!compact) {
        g_minW = 1100;
        g_minH = 700;
        ::SetWindowPos(g_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        ::ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);
        return;
    }
    g_minW = 240;
    g_minH = 160;
    RECT rc = {0, 0, clientW, clientH};
    ::AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    ::ShowWindow(g_hwnd, SW_RESTORE);  // leave the maximized state first
    MONITORINFO mi = {sizeof(mi)};
    ::GetMonitorInfoW(::MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    int margin = (int)(24 * ImGui_ImplWin32_GetDpiScaleForHwnd(g_hwnd));
    int x = mi.rcWork.right - w - margin;
    int y = mi.rcWork.top + margin;
    ::SetWindowPos(g_hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, w, h, SWP_SHOWWINDOW);
}

static NOTIFYICONDATAW g_tray = {};
static bool g_trayOn = false;
constexpr UINT WM_TRAY = WM_APP + 1;

static void Utf8To(const char* s, wchar_t* out, int n) {
    if (::MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) == 0) out[0] = 0;
}

static void ShowFromTray() {
    ::ShowWindow(g_hwnd, SW_SHOW);
    if (::IsIconic(g_hwnd)) ::ShowWindow(g_hwnd, SW_RESTORE);
    ::SetForegroundWindow(g_hwnd);
}

void PlatformTrayEnable() {
    if (g_trayOn || !g_hwnd) return;
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g_hwnd;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    g_tray.uCallbackMessage = WM_TRAY;
    int size = ::GetSystemMetrics(SM_CXSMICON);
    g_tray.hIcon = (HICON)::LoadImageW(::GetModuleHandle(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0);
    ::GetWindowTextW(g_hwnd, g_tray.szTip, ARRAYSIZE(g_tray.szTip));
    g_trayOn = ::Shell_NotifyIconW(NIM_ADD, &g_tray) != FALSE;
    g_tray.uVersion = NOTIFYICON_VERSION_4;
    if (g_trayOn) ::Shell_NotifyIconW(NIM_SETVERSION, &g_tray);
}

void PlatformTraySetTip(const char* text) {
    if (!g_trayOn) return;
    Utf8To(text, g_tray.szTip, ARRAYSIZE(g_tray.szTip));
    g_tray.uFlags = NIF_TIP | NIF_SHOWTIP;
    ::Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

void PlatformNotify(const char* title, const char* text) {
    if (!g_trayOn) return;
    g_tray.uFlags = NIF_INFO;
    Utf8To(title, g_tray.szInfoTitle, ARRAYSIZE(g_tray.szInfoTitle));
    Utf8To(text, g_tray.szInfo, ARRAYSIZE(g_tray.szInfo));
    g_tray.dwInfoFlags = NIIF_WARNING;
    ::Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

void PlatformSetTopmost(bool topmost) {
    if (g_hwnd)
        ::SetWindowPos(g_hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void CreateRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

static void CleanupRenderTarget() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

static bool CreateDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL level;
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                                D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &level, &g_context);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                            D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &level, &g_context);
    if (res != S_OK) return false;
    CreateRenderTarget();
    return true;
}

static void CleanupDevice() {
    CleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            if (g_trayOn) ::ShowWindow(hwnd, SW_HIDE);  // minimize to the tray
            return 0;
        }
        g_resizeW = (UINT)LOWORD(lParam);
        g_resizeH = (UINT)HIWORD(lParam);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = g_minW;
        mmi->ptMinTrackSize.y = g_minH;
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_TRAY:
        switch (LOWORD(lParam)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case NIN_BALLOONUSERCLICK: ShowFromTray(); return 0;
        case WM_CONTEXTMENU: {
            HMENU menu = ::CreatePopupMenu();
            ::AppendMenuW(menu, MF_STRING, 1, L"Show");
            ::AppendMenuW(menu, MF_STRING, 2, L"Exit");
            ::SetForegroundWindow(hwnd);
            int cmd = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                       (short)LOWORD(wParam), (short)HIWORD(wParam), 0, hwnd, nullptr);
            ::DestroyMenu(menu);
            if (cmd == 1) ShowFromTray();
            if (cmd == 2) ::DestroyWindow(hwnd);
            return 0;
        }
        }
        return 0;
    case WM_DESTROY:
        if (g_trayOn) ::Shell_NotifyIconW(NIM_DELETE, &g_tray);
        g_trayOn = false;
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

int main(int argc, char** argv) {
    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    // Each app embeds its logo as icon resource 1 (see apps/*/*.rc). Load the
    // big one for Alt+Tab/taskbar and the small one for the title bar. The
    // process is DPI-aware, so the metrics are already in physical pixels.
    HINSTANCE instance = GetModuleHandle(nullptr);
    auto loadIcon = [&](int metric) {
        int size = ::GetSystemMetrics(metric);
        return (HICON)::LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
    };
    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, instance, loadIcon(SM_CXICON),
                      ::LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"NeoApp", loadIcon(SM_CXSMICON)};
    ::RegisterClassExW(&wc);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, AppWindowTitle(), WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, (int)(1600 * scale), (int)(950 * scale),
                                nullptr, nullptr, wc.hInstance, nullptr);
    g_hwnd = hwnd;
    if (!CreateDevice(hwnd)) {
        CleanupDevice();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ::ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    // Keyboard navigation stays off: the apps use the keyboard for shortcuts.
    AppInit(scale, argc, argv);

    bool done = false;
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        AppTick();
        if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) {  // hidden in the tray or minimized
            ::Sleep(50);
            continue;
        }
        if (g_occluded && g_swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10);
            continue;
        }
        g_occluded = false;
        if (g_resizeW != 0 && g_resizeH != 0) {
            CleanupRenderTarget();
            g_swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        AppFrame();
        ImGui::Render();
        const float clear[4] = {AppBackgroundColor(0), AppBackgroundColor(1), AppBackgroundColor(2), 1.0f};
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        HRESULT hr = g_swapChain->Present(1, 0);
        g_occluded = (hr == DXGI_STATUS_OCCLUDED);
        AppAfterFrame();
    }

    AppShutdown();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDevice();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
