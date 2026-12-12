// Neo demo: every neo widget on Dear ImGui (Win32 + DirectX 11 backend).
// The platform setup below follows ImGui's own example_win32_directx11.
//
// Run with --dark to start in the dark theme.

#define NOMINMAX
#include <d3d11.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "neo/neo_imgui.h"

namespace ui = neo::imgui;

// ---------------------------------------------------------------------------
// Direct3D boilerplate (from ImGui's example)
// ---------------------------------------------------------------------------

static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static IDXGISwapChain* g_pSwapChain = nullptr;
static bool g_SwapChainOccluded = false;
static UINT g_ResizeWidth = 0, g_ResizeHeight = 0;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

static void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
}

static void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

static bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                                D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice,
                                                &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                            D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice,
                                            &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK) return false;
    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}

static ImFont* LoadFontIfPresent(const char* path) {
    if (::GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path);
}

// ---------------------------------------------------------------------------
// Demo UI
// ---------------------------------------------------------------------------

struct DemoState {
    bool dark = false;
    int clicks = 0;
    bool notifications = true;
    bool newsletter = false;
    bool termsAccepted = true;
    int plan = 1;
    bool wifi = true;
    bool bluetooth = false;
    bool disableDemo = false;
    float volume = 64.0f;
    int quality = 3;
    std::string name = "Ada Lovelace";
    char email[128] = "";
    float progress = 0.35f;
    bool running = true;
    // Native ImGui widgets, to show they blend in.
    bool nativeCheck = true;
    float nativeSlider = 0.5f;
    int nativeCombo = 0;
};

static void ApplyTheme(const DemoState& s, float dpiScale) {
    neo::Theme base = s.dark ? neo::Theme::dark() : neo::Theme::light();
    ui::SetTheme(base.scaled(dpiScale));
}

static void DrawDemo(DemoState& s, float dpiScale) {
    const neo::Theme& t = ui::GetTheme();
    ImGuiIO& io = ImGui::GetIO();

    if (s.running) {
        s.progress += io.DeltaTime * 0.12f;
        if (s.progress > 1.0f) s.progress = 0.0f;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36.0f * dpiScale, 28.0f * dpiScale));
    ImGui::Begin("Neo demo", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);

    // Header -----------------------------------------------------------------
    ui::Heading("NEO", t.primary);
    ImGui::SameLine(0, t.spacing * 1.5f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + t.headingSize * 0.3f);
    ui::Badge("v0.1", t.accent);
    ImGui::SameLine(0, t.spacing);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + t.headingSize * 0.3f);
    ui::Badge("Dear ImGui adapter", t.secondary);

    ImGui::TextColored(ui::ToImVec4(t.textMuted),
                       "Neo-brutalist widgets: thick borders, hard shadows, loud colors.");
    if (ui::Toggle("Dark theme", &s.dark, t.secondary)) ApplyTheme(s, dpiScale);
    ui::Divider();

    // Two columns of cards -----------------------------------------------------
    float gap = t.spacing * 2.0f;
    float colW = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
    float cardW = colW - std::round(t.shadowOffset * 1.6f);

    ImGui::BeginGroup();
    {
        ui::BeginCard("Buttons", cardW);
        if (ui::Button("Click me")) ++s.clicks;
        ImGui::SameLine();
        if (ui::Button("Secondary", t.secondary)) ++s.clicks;
        ImGui::SameLine();
        if (ui::Button("Pink", t.accent)) ++s.clicks;

        if (ui::Button("Reset counter", t.danger)) s.clicks = 0;
        ImGui::SameLine();
        ui::BeginDisabled();
        ui::Button("Disabled");
        ui::EndDisabled();

        char buf[64];
        std::snprintf(buf, sizeof buf, "Clicked %d times", s.clicks);
        ui::Badge(buf, s.clicks > 0 ? t.success : t.track);
        ImGui::Spacing();
        ui::Button("Full width button", t.success, ImVec2(-1, 0));
        ui::EndCard();

        ui::BeginCard("Choices", cardW, t.accent);
        ui::Checkbox("Email notifications", &s.notifications);
        ui::Checkbox("Weekly newsletter", &s.newsletter);
        ui::Checkbox("I accept the terms", &s.termsAccepted);
        ui::Divider();
        ui::RadioButton("Free", &s.plan, 0);
        ImGui::SameLine(0, t.spacing * 1.5f);
        ui::RadioButton("Pro", &s.plan, 1);
        ImGui::SameLine(0, t.spacing * 1.5f);
        ui::RadioButton("Team", &s.plan, 2);
        ui::Divider();
        ui::Toggle("Wi-Fi", &s.wifi);
        ImGui::SameLine(0, t.spacing * 2.0f);
        ui::Toggle("Bluetooth", &s.bluetooth, t.secondary);
        ui::EndCard();
    }
    ImGui::EndGroup();

    ImGui::SameLine(0, gap);

    ImGui::BeginGroup();
    {
        ui::BeginCard("Inputs", cardW, t.secondary);
        ui::InputText("Name", &s.name, "Your name");
        ui::InputText("Email", s.email, sizeof s.email, "you@example.com");
        ui::SliderFloat("Volume", &s.volume, 0.0f, 100.0f, "%.0f%%");
        ui::SliderInt("Quality", &s.quality, 1, 5, "%d / 5");
        ui::ProgressBar(s.progress);
        if (ui::Button(s.running ? "Pause" : "Resume", t.warning)) s.running = !s.running;
        ui::EndCard();

        ui::BeginCard("Mixed with native ImGui widgets", cardW, t.success);
        ImGui::TextWrapped("These are ImGui's own widgets. SetTheme() restyles them to match.");
        ImGui::Checkbox("ImGui::Checkbox", &s.nativeCheck);
        ImGui::SetNextItemWidth(cardW * 0.6f);
        ImGui::SliderFloat("ImGui::SliderFloat", &s.nativeSlider, 0.0f, 1.0f);
        const char* items[] = {"Combo item A", "Combo item B", "Combo item C"};
        ImGui::SetNextItemWidth(cardW * 0.6f);
        ImGui::Combo("ImGui::Combo", &s.nativeCombo, items, IM_ARRAYSIZE(items));
        ImGui::Button("ImGui::Button");
        ui::EndCard();
    }
    ImGui::EndGroup();

    ImGui::End();
}

// ---------------------------------------------------------------------------

int main(int argc, char** argv) {
    DemoState state;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--dark") == 0) state.dark = true;

    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, GetModuleHandle(nullptr), nullptr,
                      nullptr, nullptr, nullptr, L"NeoDemo", nullptr};
    ::RegisterClassExW(&wc);
    // Fit the window inside the primary monitor's work area.
    RECT work{};
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int winW = (int)(1240 * scale), winH = (int)(900 * scale);
    winW = std::min(winW, (int)(work.right - work.left) - 40);
    winH = std::min(winH, (int)(work.bottom - work.top) - 40);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"Neo demo (Dear ImGui)", WS_OVERLAPPEDWINDOW,
                                work.left + 20, work.top + 20, winW, winH, nullptr, nullptr,
                                wc.hInstance, nullptr);
    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    // Fonts: bold system fonts suit the style. Falls back to ImGui's default.
    ImFont* body = LoadFontIfPresent("C:\\Windows\\Fonts\\segoeuib.ttf");
    ImFont* heading = LoadFontIfPresent("C:\\Windows\\Fonts\\seguibl.ttf");
    ui::SetFonts(body, heading ? heading : body);

    ImGuiStyle& style = ImGui::GetStyle();
    style.FontSizeBase = neo::Theme::light().fontSize;  // unscaled; DPI applied below
    style.FontScaleDpi = scale;
    ApplyTheme(state, scale);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    bool done = false;
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10);
            continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawDemo(state, scale);
        ImGui::Render();

        ImVec4 bg = ui::ToImVec4(ui::GetTheme().background);
        const float clear[4] = {bg.x, bg.y, bg.z, 1.0f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
