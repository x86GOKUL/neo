// Interface between the shared Win32 + Direct3D 11 platform layer
// (platform_win32.cpp) and an app. Each app implements these.

#pragma once

const wchar_t* AppWindowTitle();
// After ImGui::CreateContext, before the first frame. argv holds the command line.
void AppInit(float dpiScale, int argc, char** argv);
void AppFrame();               // between ImGui::NewFrame and ImGui::Render
void AppAfterFrame();          // after rendering: slow work that must not block the UI
void AppShutdown();
float AppBackgroundColor(int channel);  // 0..2 = r, g, b of the clear color

// Provided by the platform layer, for apps that want them.
// compact = true: a normal window of the given client size (physical pixels),
// in the top-right corner of its monitor, optionally always on top.
// compact = false: back to a maximized, normal window.
void PlatformSetWindowMode(bool compact, int clientW, int clientH, bool topmost);
void PlatformSetTopmost(bool topmost);

// Called every loop iteration, even while the window is minimized or hidden in
// the tray (AppFrame isn't): for background work such as logging and alerts.
void AppTick();

// Notification-area (tray) icon. Once enabled, minimizing hides the window to
// the tray; clicking the icon brings it back. Text is UTF-8.
void PlatformTrayEnable();
void PlatformTraySetTip(const char* text);
void PlatformNotify(const char* title, const char* text);  // a Windows notification
