// BRUTE//SYS: a live system monitor built with Neo.
//
// Layout: a header with uptime/battery and refresh controls, five stat tiles
// (CPU, memory, GPU, disk, network) with scrolling history charts, per-thread
// CPU bars, drive usage, and a sortable, filterable process table that can
// end processes (after a confirmation).
//
// Sampling runs on a background thread (sysinfo.cpp); the UI copies the
// latest snapshot each frame and animates toward it.

#include "app.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "imgui.h"
#include "neo/neo_imgui.h"
#include "sysinfo.h"

namespace ui = neo::imgui;
using neo::Color;
using neo::Rect;
using neo::Vec2;

namespace {

const Color kRed = Color::hex(0xFF5C5C);
const Color kYellow = Color::hex(0xFFD23F);
const Color kPink = Color::hex(0xFF6B9D);
const Color kBlue = Color::hex(0x74B9FF);
const Color kGreen = Color::hex(0x7BE495);
const Color kOrange = Color::hex(0xFFA552);
const Color kPurple = Color::hex(0xB28DFF);

constexpr int kIntervals[3] = {500, 1000, 2000};
const char* const kIntervalNames[3] = {"0.5S", "1S", "2S"};
constexpr int kChartSamples = 48;  // bars visible in a tile chart

enum class SortKey { Name, Pid, Cpu, Memory, Gpu, Io, Threads };

struct AppState {
    sys::Sampler sampler;
    sys::Snapshot snap;
    double snapTime = 0.0;  // ImGui time when `snap` arrived

    float dpi = 1.0f;
    bool dark = false;
    bool paused = false;
    int interval = 1;  // index into kIntervals

    // Smoothed values for bars.
    std::vector<float> shownCores;

    // Process table.
    std::string filter;
    bool group = false;
    SortKey sort = SortKey::Cpu;
    bool descending = true;
    std::uint32_t selPid = 0;
    std::string selName;  // lower-case; used when grouped
    bool scrollToSel = false;
    bool focusSearch = false;
    std::vector<sys::ProcessInfo> rows;

    // End-task confirmation.
    bool openConfirm = false;
    sys::ProcessInfo confirm;
    bool confirmGroup = false;

    // Tile selectors: which GPU (-1 = follow the busiest) and which network direction.
    int gpuChoice = -1;
    bool netShowUp = false;

    // Right-click menu on a process row (or a group of same-named processes).
    bool openMenu = false;
    sys::ProcessInfo menuProc;
    std::vector<std::uint32_t> menuPids;  // every pid the menu acts on
    std::string menuPath;
    sys::Priority menuPriority = sys::Priority::Unknown;

    // Mini mode: just the telemetry, in a small always-on-top window.
    bool mini = false;
    bool pinned = true;  // always on top while in mini mode
    bool openSensors = false;

    // CSV log of every sample, and alert state (armed = may fire again).
    std::FILE* log = nullptr;
    std::string logName;
    bool trayReady = false;
    bool hotArmed = true, batteryArmed = true, memArmed = true, cpuArmed = true;
    int cpuBusySamples = 0;

    std::string toast;
    double toastTime = -100.0;
};

AppState* g = nullptr;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

float S(float v) { return std::round(v * g->dpi); }
const neo::Theme& T() { return ui::GetTheme(); }
float lift() { return T().hoverLift; }
float shadow() { return T().shadowOffset; }
float cardShadow() { return std::round(T().shadowOffset * 1.6f); }
float smallSize() { return std::round(T().fontSize * 0.78f); }
float rowTextSize() { return std::round(T().fontSize * 0.88f); }

neo::Theme makeTheme(bool dark, float scale) {
    neo::Theme t = dark ? neo::Theme::dark() : neo::Theme::light();
    t.fontSize = 16;
    t.headingSize = 32;
    t.controlHeight = 36;
    t.checkSize = 24;
    t.paddingX = 14;
    t.paddingY = 8;
    t.spacing = 10;
    t.borderWidth = 3;
    t.shadowOffset = 4;
    t.hoverLift = 2;
    return t.scaled(scale);
}

void applyTheme() {
    ui::SetTheme(makeTheme(g->dark, g->dpi));
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScrollbarSize = S(14);
    style.GrabMinSize = S(28);  // a scrollbar grab you can actually hit
}

void toast(const std::string& msg) {
    g->toast = msg;
    g->toastTime = ImGui::GetTime();
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string withCommas(std::uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return s;
}

void eraseAll(std::string& s, const char* what) {
    size_t n = std::strlen(what);
    for (size_t p; (p = s.find(what)) != std::string::npos;) s.erase(p, n);
}

std::string collapseSpaces(std::string s) {
    std::string out;
    for (char c : s)
        if (!(c == ' ' && (out.empty() || out.back() == ' '))) out += c;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// "AMD Ryzen 7 7840HS w/ Radeon 780M Graphics" -> "AMD Ryzen 7 7840HS"
// "Intel(R) Core(TM) i7-10750H CPU @ 2.60GHz"  -> "Intel Core i7-10750H"
std::string shortCpuName(std::string s) {
    eraseAll(s, "(R)");
    eraseAll(s, "(TM)");
    eraseAll(s, "(tm)");
    for (const char* cut : {" w/ ", " with ", " @ ", " CPU", " Processor"}) {
        size_t p = s.find(cut);
        if (p != std::string::npos) s.erase(p);
    }
    return collapseSpaces(s);
}

std::string shortGpuName(std::string s) {
    eraseAll(s, "NVIDIA ");
    eraseAll(s, "(R)");
    eraseAll(s, "(TM)");
    return collapseSpaces(s);
}

void textAt(ui::ImGuiPainter& p, float x, float y, const char* s, Color c, float size,
            neo::FontRole role = neo::FontRole::Body) {
    p.text({std::round(x), std::round(y)}, s, nullptr, c, size, role);
}

Vec2 measure(ui::ImGuiPainter& p, const char* s, float size, neo::FontRole role = neo::FontRole::Body) {
    return p.measureText(s, nullptr, size, role);
}

// Largest font size <= size at which `s` fits in maxW.
float fitSize(ui::ImGuiPainter& p, const char* s, float size, float maxW, neo::FontRole role) {
    float minSize = size * 0.5f;
    while (size > minSize && measure(p, s, size, role).x > maxW) size = std::floor(size * 0.93f);
    return size;
}

Color loadColor(float pct) {
    const neo::Theme& t = T();
    return pct >= 85.0f ? t.danger : (pct >= 60.0f ? t.warning : t.success);
}

// Next "nice" ceiling for a byte rate: a power of two times 1, 1024, 1024^2...
double niceCeil(double v, double minimum) {
    double x = std::max(v * 1.15, minimum);
    double n = 1.0;
    while (n < x) n *= 2.0;
    return n;
}

// Height a card takes up for a given content height (see neo::imgui::EndCard).
float cardOuterHeight(float contentH, bool titled) {
    const neo::Theme& t = T();
    float chrome = 2.0f * t.borderWidth + 3.2f * t.paddingY;
    if (titled) chrome += neo::cardHeaderHeight(t) + t.borderWidth;
    return std::round(chrome + contentH) + cardShadow();
}

float contentWidth(float cardW) { return cardW - 2.0f * (T().borderWidth + T().paddingX); }

// Places items left to right on one row, centering each vertically.
struct RowLayout {
    float x0, x, y, h, gap;
    RowLayout(float height, float gapPx) {
        ImVec2 c = ImGui::GetCursorScreenPos();
        x0 = x = c.x;
        y = c.y;
        h = height;
        gap = gapPx;
    }
    void place(float w, float ih) {
        ImGui::SetCursorScreenPos(ImVec2(x, y + std::round((h - ih) * 0.5f)));
        x += w + gap;
    }
    void end(float width) {
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::Dummy(ImVec2(width, h));
    }
};

float buttonItemW(float w) { return w + lift() + shadow(); }
float buttonItemH() { return T().controlHeight + lift() + shadow(); }

bool rowButton(RowLayout& row, const char* label, Color fill, float w) {
    row.place(buttonItemW(w), buttonItemH());
    return ui::Button(label, fill, ImVec2(w, T().controlHeight));
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void setInterval(int i) {
    g->interval = i;
    g->sampler.setInterval(kIntervals[i]);
}

// "BATTERY 97%  CHARGING 7.6 W" / "BATTERY 64%  USING 12.3 W"
std::string batteryText() {
    const sys::Snapshot& s = g->snap;
    char buf[96];
    int n = std::snprintf(buf, sizeof buf, "BATTERY %d%%", s.batteryPercent);
    if (s.hasBatteryRate && std::fabs(s.batteryWatts) >= 0.05f)
        std::snprintf(buf + n, sizeof buf - static_cast<size_t>(n), "  %s %.1f W",
                      s.batteryWatts > 0.0f ? "CHARGING" : "USING", std::fabs(s.batteryWatts));
    else if (s.charging)
        std::snprintf(buf + n, sizeof buf - static_cast<size_t>(n), "  PLUGGED IN");
    return buf;
}

Color batteryColor() {
    const sys::Snapshot& s = g->snap;
    if (s.batteryPercent <= 20 && !s.charging) return T().danger;
    return s.hasBatteryRate && s.batteryWatts < 0.0f ? T().warning : kGreen;
}

// Mini mode layout, in design pixels (scaled with S()).
constexpr float kMiniW = 470.0f, kMiniPad = 14.0f, kMiniBarH = 44.0f, kMiniRowH = 86.0f, kMiniGap = 10.0f;
constexpr int kMiniRows = 5;

ImVec2 miniClientSize() {
    float h = 2 * S(kMiniPad) + S(kMiniBarH) + S(kMiniGap) + kMiniRows * (S(kMiniRowH) + shadow()) +
              (kMiniRows - 1) * S(kMiniGap);
    return ImVec2(S(kMiniW), h);
}

void setMini(bool on) {
    g->mini = on;
    if (on) {
        ImVec2 size = miniClientSize();
        PlatformSetWindowMode(true, static_cast<int>(size.x), static_cast<int>(size.y), g->pinned);
    } else {
        PlatformSetWindowMode(false, 0, 0, false);
    }
}

void togglePinned() {
    g->pinned = !g->pinned;
    PlatformSetTopmost(g->pinned);
    toast(g->pinned ? "Always on top" : "Not on top any more");
}

void toggleLog() {
    if (g->log) {
        std::fclose(g->log);
        g->log = nullptr;
        toast("Log saved: " + g->logName);
        return;
    }
    wchar_t exe[MAX_PATH];
    DWORD n = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    char name[64];
    std::snprintf(name, sizeof name, "brute_sys_%04d-%02d-%02d_%02d%02d%02d.csv", st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond);
    std::wstring path = dir + std::wstring(name, name + std::strlen(name));
    g->log = _wfopen(path.c_str(), L"w");
    if (!g->log) {
        toast("Could not create the log file next to brute_sys.exe");
        return;
    }
    g->logName = name;
    std::fputs("time,cpu_pct,ram_pct,ram_used_bytes,gpu_pct,gpu_mem_bytes,disk_read_Bps,disk_write_Bps,"
               "net_down_Bps,net_up_Bps,thermal_c,battery_pct,battery_w,top_process,top_process_cpu_pct\n", g->log);
    toast("Logging every sample to " + g->logName);
}

void logSample(const sys::Snapshot& s) {
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    const sys::ProcessInfo* top = nullptr;
    for (const sys::ProcessInfo& p : s.processes)
        if (!top || p.cpu > top->cpu) top = &p;
    std::string topName = top ? top->name : "";
    for (char& c : topName)
        if (c == ',' || c == '"') c = '_';
    double ramPct = s.memTotal ? 100.0 * static_cast<double>(s.memUsed) / static_cast<double>(s.memTotal) : 0.0;
    std::fprintf(g->log, "%04d-%02d-%02d %02d:%02d:%02d,%.1f,%.1f,%llu,%.1f,%llu,%.0f,%.0f,%.0f,%.0f,", st.wYear,
                 st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, s.cpu, ramPct,
                 static_cast<unsigned long long>(s.memUsed), s.gpu, static_cast<unsigned long long>(s.gpuMemUsed),
                 s.diskRead, s.diskWrite, s.netDown, s.netUp);
    if (s.hasTemperature) std::fprintf(g->log, "%.1f", s.temperatureC);
    std::fputc(',', g->log);
    if (s.hasBattery) std::fprintf(g->log, "%d", s.batteryPercent);
    std::fputc(',', g->log);
    if (s.hasBatteryRate) std::fprintf(g->log, "%.2f", s.batteryWatts);
    std::fprintf(g->log, ",%s,%.1f\n", topName.c_str(), top ? top->cpu : 0.0f);
    std::fflush(g->log);
}

// Fires once when ad turns true, and again only after ok (a margin below
// the threshold) re-arms it, so a value hovering at the line doesn't spam.
void alertIf(bool bad, bool ok, bool& armed, const char* title, const std::string& text) {
    if (bad && armed) {
        armed = false;
        toast(std::string(title) + ": " + text);
        PlatformNotify(title, text.c_str());
    } else if (ok) {
        armed = true;
    }
}

void checkAlerts(const sys::Snapshot& s) {
    char buf[128];
    if (s.hasTemperature) {
        std::snprintf(buf, sizeof buf, "Thermal zone at %.0f\xC2\xB0" "C", s.temperatureC);
        alertIf(s.temperatureC >= 85.0f, s.temperatureC < 80.0f, g->hotArmed, "Running hot", buf);
    }
    if (s.hasBattery) {
        std::snprintf(buf, sizeof buf, "%d%% left and not charging", s.batteryPercent);
        alertIf(s.batteryPercent <= 20 && !s.charging, s.charging || s.batteryPercent > 25, g->batteryArmed,
                "Battery low", buf);
    }
    double ramPct = s.memTotal ? 100.0 * static_cast<double>(s.memUsed) / static_cast<double>(s.memTotal) : 0.0;
    std::snprintf(buf, sizeof buf, "%.0f%% of RAM in use", ramPct);
    alertIf(ramPct >= 92.0, ramPct < 85.0, g->memArmed, "Memory almost full", buf);
    // CPU: only when it stays pegged for ~30 seconds, not a short spike.
    g->cpuBusySamples = s.cpu >= 90.0f ? g->cpuBusySamples + 1 : 0;
    int needed = std::max(1, 30000 / std::max(1, s.intervalMs));
    alertIf(g->cpuBusySamples >= needed, s.cpu < 70.0f, g->cpuArmed, "CPU maxed out", "Above 90% for 30 seconds");
}

void onSnapshot() {
    const sys::Snapshot& s = g->snap;
    char tip[200];
    double ramPct = s.memTotal ? 100.0 * static_cast<double>(s.memUsed) / static_cast<double>(s.memTotal) : 0.0;
    int n = std::snprintf(tip, sizeof tip, "BRUTE//SYS\nCPU %.0f%%   RAM %.0f%%   GPU %.0f%%", s.cpu, ramPct, s.gpu);
    if (s.hasTemperature) n += std::snprintf(tip + n, sizeof tip - static_cast<size_t>(n), "\nTHERMAL %.0f\xC2\xB0" "C", s.temperatureC);
    if (s.hasBattery && n > 0 && n < static_cast<int>(sizeof tip))
        std::snprintf(tip + n, sizeof tip - static_cast<size_t>(n), "%sBATTERY %d%%%s", s.hasTemperature ? "   " : "\n",
                      s.batteryPercent, s.hasBatteryRate && s.batteryWatts < -0.05f ? " (draining)" : "");
    PlatformTraySetTip(tip);
    if (g->log) logSample(s);
    if (s.sequence > 1) checkAlerts(s);
}

void togglePause() {
    g->paused = !g->paused;
    g->sampler.setPaused(g->paused);
    toast(g->paused ? "Paused: the numbers are frozen" : "Live again");
}

bool isSelected(const sys::ProcessInfo& p) {
    if (g->group) return !g->selName.empty() && lower(p.name) == g->selName;
    return g->selPid != 0 && p.pid == g->selPid;
}

void select(const sys::ProcessInfo& p) {
    g->selPid = p.pid;
    g->selName = lower(p.name);
}

int selectedRow() {
    for (size_t i = 0; i < g->rows.size(); ++i)
        if (isSelected(g->rows[i])) return static_cast<int>(i);
    return -1;
}

void askEndSelected() {
    int i = selectedRow();
    if (i < 0) return;
    g->confirm = g->rows[static_cast<size_t>(i)];
    g->confirmGroup = g->group && g->confirm.instances > 1;
    g->openConfirm = true;
}

void endConfirmed() {
    const sys::ProcessInfo& c = g->confirm;
    if (!g->confirmGroup) {
        sys::EndResult r = sys::endProcess(c.pid);
        char msg[256];
        if (r == sys::EndResult::Ok)
            std::snprintf(msg, sizeof msg, "Ended %s (PID %u)", c.name.c_str(), c.pid);
        else
            std::snprintf(msg, sizeof msg, "%s: %s", c.name.c_str(), sys::endResultText(r));
        toast(msg);
    } else {
        std::string key = lower(c.name);
        int ok = 0, total = 0;
        sys::EndResult lastError = sys::EndResult::Ok;
        for (const sys::ProcessInfo& p : g->snap.processes) {
            if (lower(p.name) != key) continue;
            ++total;
            sys::EndResult r = sys::endProcess(p.pid);
            if (r == sys::EndResult::Ok || r == sys::EndResult::NotFound)
                ++ok;
            else
                lastError = r;
        }
        char msg[256];
        if (ok == total)
            std::snprintf(msg, sizeof msg, "Ended all %d %s processes", total, c.name.c_str());
        else
            std::snprintf(msg, sizeof msg, "Ended %d of %d %s processes. %s", ok, total, c.name.c_str(),
                          sys::endResultText(lastError));
        toast(msg);
    }
    g->sampler.setInterval(kIntervals[g->interval]);  // refresh the list right away
}

// Right-click on a row: remember what the menu acts on. For a grouped row
// that's every process with that name.
void openMenuFor(const sys::ProcessInfo& pr) {
    g->menuProc = pr;
    g->menuPids.clear();
    if (g->group && pr.instances > 1) {
        std::string key = lower(pr.name);
        for (const sys::ProcessInfo& p : g->snap.processes)
            if (lower(p.name) == key) g->menuPids.push_back(p.pid);
    } else {
        g->menuPids.push_back(pr.pid);
    }
    g->menuPath.clear();
    for (std::uint32_t pid : g->menuPids)
        if (!(g->menuPath = sys::processPath(pid)).empty()) break;
    g->menuPriority = sys::getPriority(g->menuPids.front());
    g->openMenu = true;
}

void setMenuPriority(sys::Priority pr) {
    int ok = 0;
    sys::EndResult lastError = sys::EndResult::Ok;
    for (std::uint32_t pid : g->menuPids) {
        sys::EndResult r = sys::setPriority(pid, pr);
        if (r == sys::EndResult::Ok) ++ok;
        else lastError = r;
    }
    char msg[256];
    if (ok == static_cast<int>(g->menuPids.size()))
        std::snprintf(msg, sizeof msg, "%s priority: %s", g->menuProc.name.c_str(), sys::priorityName(pr));
    else if (ok > 0)
        std::snprintf(msg, sizeof msg, "%s: %d of %d set to %s. %s", g->menuProc.name.c_str(), ok,
                      static_cast<int>(g->menuPids.size()), sys::priorityName(pr), sys::endResultText(lastError));
    else
        std::snprintf(msg, sizeof msg, "%s: %s", g->menuProc.name.c_str(), sys::endResultText(lastError));
    toast(msg);
}

// Draws a neo block behind the current popup window (popups get a transparent
// background, so the block is the menu's face).
void popupBlock() {
    ui::ImGuiPainter p;
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    float sh = shadow();
    neo::drawBlock(p, T(), {wp.x, wp.y, ws.x - sh, ws.y - sh}, T().surface, sh, neo::WidgetState{}, 0.0f);
}

void processMenu() {
    const neo::Theme& t = T();
    if (g->openMenu) {
        ImGui::OpenPopup("##procmenu");
        g->openMenu = false;
    }
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(10), S(8)));
    if (ImGui::BeginPopup("##procmenu")) {
        popupBlock();
        const sys::ProcessInfo& pr = g->menuProc;
        bool many = g->menuPids.size() > 1;
        char title[160];
        if (many)
            std::snprintf(title, sizeof title, "%s  x%d", pr.name.c_str(), static_cast<int>(g->menuPids.size()));
        else
            std::snprintf(title, sizeof title, "%s  /  PID %u", pr.name.c_str(), pr.pid);
        ImGui::TextDisabled("%s", title);
        ImGui::Separator();
        if (ImGui::MenuItem("Open file location", nullptr, false, !g->menuPath.empty())) {
            if (!sys::openFileLocation(g->menuPath)) toast("Could not open Explorer");
        }
        if (ImGui::MenuItem(many ? "Copy PIDs" : "Copy PID")) {
            std::string pids;
            for (std::uint32_t pid : g->menuPids) pids += (pids.empty() ? "" : ", ") + std::to_string(pid);
            ImGui::SetClipboardText(pids.c_str());
            toast("Copied " + pids);
        }
        if (ImGui::MenuItem("Copy path", nullptr, false, !g->menuPath.empty())) {
            ImGui::SetClipboardText(g->menuPath.c_str());
            toast("Copied " + g->menuPath);
        }
        if (ImGui::BeginMenu("Set priority")) {
            popupBlock();
            const sys::Priority choices[] = {sys::Priority::High, sys::Priority::AboveNormal, sys::Priority::Normal,
                                             sys::Priority::BelowNormal, sys::Priority::Idle};
            for (sys::Priority c : choices)
                if (ImGui::MenuItem(sys::priorityName(c), nullptr, g->menuPriority == c)) setMenuPriority(c);
            ImGui::EndMenu();
        }
        if (g->menuPath.empty() && g->menuPriority == sys::Priority::Unknown)
            ImGui::TextDisabled("Windows won't share details of this process");
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToImVec4(t.danger.darken(g->dark ? 0.0f : 0.25f)));
        if (ImGui::MenuItem(many ? "End all of them..." : "End task...")) {
            g->confirm = pr;
            g->confirm.instances = static_cast<int>(g->menuPids.size());
            g->confirmGroup = many;
            g->openConfirm = true;
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

void handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;  // a menu or dialog has the keys
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) g->focusSearch = true;
    if (io.WantTextInput || io.KeyCtrl) return;
    if (ImGui::IsKeyPressed(ImGuiKey_P, false)) togglePause();
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) setMini(!g->mini);
    if (ImGui::IsKeyPressed(ImGuiKey_L, false)) toggleLog();
    if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !g->mini) g->openSensors = true;
    if (g->mini) {
        if (ImGui::IsKeyPressed(ImGuiKey_T, false)) togglePinned();
        return;  // the process table isn't shown
    }
    if (ImGui::IsKeyPressed(ImGuiKey_G, false)) g->group = !g->group;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) askEndSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        g->selPid = 0;
        g->selName.clear();
    }
    int dir = ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 1 : (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? -1 : 0);
    if (dir != 0 && !g->rows.empty()) {
        int i = selectedRow();
        i = i < 0 ? 0 : std::clamp(i + dir, 0, static_cast<int>(g->rows.size()) - 1);
        select(g->rows[static_cast<size_t>(i)]);
        g->scrollToSel = true;
    }
}

// Filtered + sorted rows for the process table.
void buildRows() {
    std::vector<sys::ProcessInfo> list = g->group ? sys::groupByName(g->snap.processes) : g->snap.processes;
    std::string f = lower(g->filter);
    g->rows.clear();
    for (sys::ProcessInfo& p : list)
        if (f.empty() || lower(p.name).find(f) != std::string::npos || std::to_string(p.pid) == f)
            g->rows.push_back(std::move(p));
    SortKey key = g->sort;
    bool desc = g->descending;
    std::sort(g->rows.begin(), g->rows.end(), [&](const sys::ProcessInfo& a, const sys::ProcessInfo& b) {
        int c = 0;
        switch (key) {
        case SortKey::Name: c = lower(a.name).compare(lower(b.name)); break;
        case SortKey::Pid: c = a.pid < b.pid ? -1 : (a.pid > b.pid ? 1 : 0); break;
        case SortKey::Cpu: c = a.cpu < b.cpu ? -1 : (a.cpu > b.cpu ? 1 : 0); break;
        case SortKey::Memory: c = a.memory < b.memory ? -1 : (a.memory > b.memory ? 1 : 0); break;
        case SortKey::Gpu: c = a.gpu < b.gpu ? -1 : (a.gpu > b.gpu ? 1 : 0); break;
        case SortKey::Io: c = a.io < b.io ? -1 : (a.io > b.io ? 1 : 0); break;
        case SortKey::Threads: c = a.threads < b.threads ? -1 : (a.threads > b.threads ? 1 : 0); break;
        }
        if (c == 0) return a.pid < b.pid;  // stable order for ties
        return desc ? c > 0 : c < 0;
    });
}

// ---------------------------------------------------------------------------
// Custom widgets drawn with neo's core
// ---------------------------------------------------------------------------

// Fraction (0..1) of the way to the next sample: charts slide by one bar per sample.
float sampleProgress() {
    if (g->paused) return 1.0f;
    double secs = kIntervals[g->interval] / 1000.0;
    return static_cast<float>(std::clamp((ImGui::GetTime() - g->snapTime) / secs, 0.0, 1.0));
}

// Scrolling bar chart of `a` (bars) and optionally `b` (line), scaled to maxV.
// framed = its own neo block; unframed charts draw straight into r (mini mode).
void historyChart(Rect r, const sys::History& a, const sys::History* b, float maxV, Color ca, Color cb,
                  const char* label, bool framed = true) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    Rect in = r;
    if (framed) in = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f).inset(t.borderWidth);
    for (int k = 1; k < 4; ++k) p.fillRect({in.x, std::round(in.y + in.h * k / 4.0f), in.w, 1.0f}, t.track, 0.0f);

    p.pushClip(in);
    float step = in.w / kChartSamples;
    float barW = std::max(1.0f, std::floor(step - S(1.5f)));
    float usableH = in.h - S(6);
    float slide = (1.0f - sampleProgress()) * step;
    float cap = std::max(1.0f, std::round(t.borderWidth * 0.67f));
    auto xAt = [&](int j) { return std::round(in.right() - (j + 1) * step + slide); };  // j = 0 newest
    auto yFor = [&](float v) { return in.bottom() - std::round(std::clamp(v / maxV, 0.0f, 1.0f) * usableH); };

    int n = std::min(a.count, kChartSamples + 1);
    for (int j = 0; j < n; ++j) {
        float y = yFor(a.at(a.count - 1 - j));
        float h = in.bottom() - y;
        if (h < 1.0f) continue;
        Rect bar{xAt(j), y, barW, h};
        p.fillRect(bar, ca, 0.0f);
        p.fillRect({bar.x, bar.y, bar.w, std::min(cap, h)}, t.border, 0.0f);
    }
    if (b && b->count > 1) {
        int m = std::min(b->count, kChartSamples + 1);
        std::vector<Vec2> pts(static_cast<size_t>(m));
        for (int j = 0; j < m; ++j) pts[static_cast<size_t>(j)] = {xAt(j) + barW * 0.5f, yFor(b->at(b->count - 1 - j))};
        p.polyline(pts.data(), m, t.border, S(5));
        p.polyline(pts.data(), m, cb, S(2.5f));
    }
    p.popClip();

    if (label && *label) {
        float ls = std::round(smallSize() * 0.92f);
        Vec2 m = measure(p, label, ls);
        Rect tag{in.x, in.y, m.x + S(10), m.y + S(4)};
        p.fillRect(tag, t.surface, 0.0f);
        textAt(p, tag.x + S(5), tag.y + S(2), label, t.textMuted, ls);
    }
}

// One telemetry metric, shown as a tile (full view) or a row (mini mode).
struct Metric {
    std::string title;
    Color color;
    std::string big, line1, line2;
    std::string miniLine;          // the one detail line mini mode has room for
    std::string pill;              // selector label in the header; "" = none
    std::function<void()> onPill;  // what clicking the header does
    std::function<void(Rect, bool framed)> chart;
};

// A small clickable neo block with a label and a down chevron. `hit` is the
// (usually larger) clickable area. Returns true when clicked.
bool pillButton(const char* id, Rect pill, Rect hit, const char* label, Color fill) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    ImVec2 back = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(hit.x, hit.y));
    bool clicked = ImGui::InvisibleButton(id, ImVec2(hit.w, hit.h));
    neo::WidgetState st;
    st.hover = ImGui::IsItemHovered() ? 1.0f : 0.0f;
    st.press = ImGui::IsItemActive() ? 1.0f : 0.0f;
    if (st.hover > 0.0f) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetCursorScreenPos(back);
    float sh = std::round(shadow() * 0.6f);
    Rect face = neo::drawBlock(p, t, pill, fill, sh, st, 0.0f);
    float ls = std::round(smallSize() * 0.92f);
    Color ink = neo::readableText(t, fill);
    Vec2 m = measure(p, label, ls, neo::FontRole::Heading);
    float chev = S(5);
    float tx = face.x + std::round((face.w - m.x - chev * 2.0f - S(6)) * 0.5f);
    textAt(p, tx, face.y + std::round((face.h - m.y) * 0.5f), label, ink, ls, neo::FontRole::Heading);
    float cx = tx + m.x + S(6) + chev, cy = face.center().y;
    Vec2 pts[3] = {{cx - chev, cy - chev * 0.45f}, {cx, cy + chev * 0.55f}, {cx + chev, cy - chev * 0.45f}};
    p.polyline(pts, 3, ink, S(2));
    return clicked;
}

float pillWidth(const char* label) {
    ui::ImGuiPainter p;
    float ls = std::round(smallSize() * 0.92f);
    return measure(p, label, ls, neo::FontRole::Heading).x + S(6) + S(10) + S(20);
}

// A stat tile: big number, two detail lines, and a chart below. A metric with
// a pill gets a selector at the right of its header; the whole header is clickable.
void statTile(const Metric& mt, float width, float chartH) {
    const neo::Theme& t = T();
    ImVec2 cardPos = ImGui::GetCursorScreenPos();
    ui::BeginCard(mt.title.c_str(), width, mt.color);
    ui::ImGuiPainter p;
    float cw = contentWidth(width);
    ImVec2 at = ImGui::GetCursorScreenPos();

    if (!mt.pill.empty()) {
        float headH = neo::cardHeaderHeight(t);
        Rect band{cardPos.x + t.borderWidth, cardPos.y + t.borderWidth, width - 2 * t.borderWidth, headH};
        float pw = pillWidth(mt.pill.c_str());
        float ph = std::round(headH * 0.62f);
        Rect pill{band.right() - S(10) - pw - std::round(shadow() * 0.6f), band.y + std::round((headH - ph) * 0.5f) - S(1), pw, ph};
        if (pillButton(("##pill" + mt.title).c_str(), pill, band, mt.pill.c_str(), t.surface) && mt.onPill) mt.onPill();
    }

    float bigRowH = S(44);
    float ls = smallSize();
    float lineW = std::max(measure(p, mt.line1.c_str(), ls).x, measure(p, mt.line2.c_str(), ls).x);
    float right = at.x + cw - shadow();
    textAt(p, right - measure(p, mt.line1.c_str(), ls).x, at.y + S(3), mt.line1.c_str(), t.textMuted, ls);
    textAt(p, right - measure(p, mt.line2.c_str(), ls).x, at.y + S(3) + ls + S(5), mt.line2.c_str(), t.textMuted, ls);
    float bigSize = fitSize(p, mt.big.c_str(), S(40), cw - lineW - shadow() - S(12), neo::FontRole::Heading);
    Vec2 bm = measure(p, mt.big.c_str(), bigSize, neo::FontRole::Heading);
    textAt(p, at.x, at.y + std::round((bigRowH - bm.y) * 0.5f), mt.big.c_str(), t.text, bigSize,
           neo::FontRole::Heading);
    mt.chart({at.x, at.y + bigRowH + S(8), cw - shadow(), chartH}, true);
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, bigRowH + S(8) + chartH + shadow()));
    ui::EndCard();
}

// The app logo, on the same 64-unit grid as tools/make_logos.ps1 (which makes
// the .ico), drawn in the theme's ink and shadow colors: a green tile with a
// screen showing a pulse line.
void drawLogo(ui::ImGuiPainter& p, float x, float y, float size) {
    const neo::Theme& t = T();
    float s = size / 64.0f;
    auto grid = [&](float gx, float gy, float gw, float gh) { return neo::snap(Rect{x + gx * s, y + gy * s, gw * s, gh * s}); };
    auto block = [&](Rect r, Color fill, float border, float shadowUnits) {
        if (shadowUnits > 0.0f) p.fillRect(neo::snap(r.offset(shadowUnits * s, shadowUnits * s)), t.shadow, 0.0f);
        p.fillRect(r, t.border, 0.0f);
        p.fillRect(r.inset(std::max(1.0f, std::round(border * s))), fill, 0.0f);
    };
    block(grid(2, 2, 54, 54), kGreen, 4, 6);
    block(grid(9, 10, 40, 29), Color::hex(0xFFFFFF), 3, 0);
    p.fillRect(grid(25, 39, 8, 5), t.border, 0.0f);
    p.fillRect(grid(16, 44, 26, 5), t.border, 0.0f);
    const float pulse[7][2] = {{14, 26}, {20, 26}, {24, 17}, {30, 33}, {35, 20}, {38, 26}, {44, 26}};
    Vec2 pts[7];
    for (int i = 0; i < 7; ++i) pts[i] = {x + pulse[i][0] * s, y + pulse[i][1] * s};
    p.polyline(pts, 7, Color::hex(0x000000), std::max(1.5f, 4.0f * s));  // on the white screen: always black
}

void header(float width) {
    const neo::Theme& t = T();
    ui::BeginCard(nullptr, width);
    ui::ImGuiPainter p;
    float cw = contentWidth(width);
    float rowH = buttonItemH();
    RowLayout row(rowH, t.spacing);

    {
        float ls = S(42);
        row.place(ls, ls);
        ImVec2 c = ImGui::GetCursorScreenPos();
        drawLogo(p, c.x, c.y, ls);
        ImGui::Dummy(ImVec2(ls, ls));
    }

    Vec2 tm = measure(p, "BRUTE//SYS", t.headingSize, neo::FontRole::Heading);
    row.place(tm.x + S(10), tm.y);
    ui::Heading("BRUTE//SYS", t.primary);
    row.x += S(10);

    auto badge = [&](const std::string& text, Color fill) {
        Vec2 size = neo::badgeSize(p, t, text.c_str());
        float sh = std::round(t.shadowOffset * 0.5f);
        row.place(size.x + sh, size.y + sh);
        ui::Badge(text.c_str(), fill);
    };
    badge(g->sampler.info().osName, t.surface);
    badge("UP " + sys::formatUptime(g->snap.uptimeMs), kBlue);
    if (g->snap.hasBattery) badge(batteryText(), batteryColor());
    if (g->paused) badge("PAUSED", t.warning);

    // Right side: refresh rate, pause, mini mode, theme.
    float ls = smallSize();
    Vec2 lm = measure(p, "REFRESH", ls);
    float btnW = S(54), pauseW = S(96), miniW = S(84), logW = S(96), sensW = S(112), toggleW = S(104);
    float controlsW = 3.0f * (buttonItemW(btnW) + t.spacing) + S(8) +
                      buttonItemW(pauseW) + t.spacing + buttonItemW(logW) + t.spacing + buttonItemW(sensW) + t.spacing + buttonItemW(miniW) + t.spacing + S(8) + toggleW;
    row.x = std::max(row.x, row.x0 + cw - controlsW);
    for (int i = 0; i < 3; ++i) {
        char label[16];
        std::snprintf(label, sizeof label, "%s##iv", kIntervalNames[i]);
        if (rowButton(row, label, g->interval == i ? t.primary : t.surface, btnW)) setInterval(i);
    }
    row.x += S(8);
    if (rowButton(row, g->paused ? "RESUME" : "PAUSE", g->paused ? t.warning : t.surface, pauseW)) togglePause();
    if (rowButton(row, g->log ? "LOG ON##log" : "LOG##log", g->log ? t.danger : t.surface, logW)) toggleLog();
    if (rowButton(row, "SENSORS", kOrange, sensW)) g->openSensors = true;
    if (rowButton(row, "MINI", kGreen, miniW)) setMini(true);
    row.x += S(8);
    float toggleH = t.checkSize + lift() + shadow();
    row.place(toggleW, toggleH);
    if (ui::Toggle("DARK", &g->dark, kBlue)) applyTheme();
    row.end(cw);
    ui::EndCard();
}

Color tempColor(float c) {
    const neo::Theme& t = T();
    return c >= 85.0f ? t.danger : (c >= 70.0f ? t.warning : t.success);
}

// The five telemetry metrics from the latest snapshot. Charts capture the
// snapshot by reference, so call them before the next snapshot arrives.
std::vector<Metric> buildMetrics() {
    const neo::Theme& t = T();
    const sys::Snapshot& s = g->snap;
    const sys::StaticInfo& info = g->sampler.info();
    std::vector<Metric> out;
    char buf[96];

    {  // CPU, with the thermal-zone temperature when Windows reports one.
        Metric m{"CPU", kRed};
        std::snprintf(buf, sizeof buf, "%.0f%%", s.cpu);
        m.big = buf;
        m.line1 = shortCpuName(info.cpuName);
        if (s.hasTemperature)
            std::snprintf(buf, sizeof buf, "%dC / %dT   THERMAL %.0f\xC2\xB0" "C", info.physicalCores, info.logicalCpus,
                          s.temperatureC);
        else
            std::snprintf(buf, sizeof buf, "%d CORES  /  %d THREADS", info.physicalCores, info.logicalCpus);
        m.line2 = buf;
        m.chart = [&s, &t](Rect r, bool framed) {
            historyChart(r, s.cpuHist, nullptr, 100.0f, kRed, t.text, framed ? "100%" : "", framed);
        };
        out.push_back(std::move(m));
    }
    {  // Memory
        Metric m{"MEMORY", kYellow};
        float pct = s.memTotal ? 100.0f * static_cast<float>(s.memUsed) / static_cast<float>(s.memTotal) : 0.0f;
        std::snprintf(buf, sizeof buf, "%.0f%%", pct);
        m.big = buf;
        m.line1 = sys::formatBytes(static_cast<double>(s.memUsed)) + " / " + sys::formatBytes(static_cast<double>(s.memTotal));
        m.line2 = "COMMIT " + sys::formatBytes(static_cast<double>(s.commitUsed)) + " / " +
                  sys::formatBytes(static_cast<double>(s.commitLimit));
        m.chart = [&s, &t](Rect r, bool framed) {
            historyChart(r, s.memHist, nullptr, 100.0f, kYellow, t.text, framed ? "100%" : "", framed);
        };
        out.push_back(std::move(m));
    }
    {  // GPU: the busiest one (AUTO), or the one picked with the header pill.
        Metric m{"GPU", kPink};
        int n = static_cast<int>(info.gpus.size());
        int idx = g->gpuChoice >= 0 && g->gpuChoice < n ? g->gpuChoice : s.gpuIndex;
        bool haveSample = idx >= 0 && idx < static_cast<int>(s.gpus.size());
        float usage = haveSample ? s.gpus[static_cast<size_t>(idx)].usage : s.gpu;
        std::uint64_t mem = haveSample ? s.gpus[static_cast<size_t>(idx)].memUsed : s.gpuMemUsed;
        const sys::History* hist = haveSample ? &s.gpus[static_cast<size_t>(idx)].hist : &s.gpuHist;
        std::snprintf(buf, sizeof buf, "%.0f%%", usage);
        m.big = s.gpuAvailable ? std::string(buf) : std::string("N/A");
        const sys::GpuInfo* gpu = idx >= 0 && idx < n ? &info.gpus[static_cast<size_t>(idx)] : nullptr;
        m.line1 = gpu ? shortGpuName(gpu->name) : std::string("GPU");
        m.line2 = "VRAM " + sys::formatBytes(static_cast<double>(mem)) +
                  (gpu ? " / " + sys::formatBytes(static_cast<double>(gpu->memTotal)) : std::string());
        if (n > 1) {
            std::snprintf(buf, sizeof buf, "%s %d/%d", g->gpuChoice < 0 ? "AUTO" : "GPU", idx + 1, n);
            m.pill = buf;
            m.onPill = [n] {  // AUTO -> GPU 1 -> GPU 2 -> ... -> AUTO
                g->gpuChoice = g->gpuChoice + 1 >= n ? -1 : g->gpuChoice + 1;
                toast(g->gpuChoice < 0 ? "GPU: following the busiest one"
                                       : "GPU: showing " + shortGpuName(g->sampler.info().gpus[static_cast<size_t>(g->gpuChoice)].name));
            };
        }
        m.chart = [hist, &t](Rect r, bool framed) {
            historyChart(r, *hist, nullptr, 100.0f, kPink, t.text, framed ? "100%" : "", framed);
        };
        out.push_back(std::move(m));
    }
    {  // Disk
        Metric m{"DISK", kBlue};
        m.big = s.diskAvailable ? sys::formatRate(s.diskRead + s.diskWrite) : "N/A";
        m.line1 = "READ " + sys::formatRate(s.diskRead);
        m.line2 = "WRITE " + sys::formatRate(s.diskWrite);
        double top = niceCeil(std::max(s.diskReadHist.max(), s.diskWriteHist.max()), 1024.0 * 1024.0);
        std::snprintf(buf, sizeof buf, "%s   ACTIVE %.0f%%", sys::formatRate(top).c_str(), s.diskBusy);
        std::string label = buf;
        m.chart = [&s, top, label](Rect r, bool framed) {
            historyChart(r, s.diskReadHist, &s.diskWriteHist, static_cast<float>(top), kBlue, kOrange,
                         framed ? label.c_str() : "", framed);
        };
        out.push_back(std::move(m));
    }
    {  // Network: download or upload as the main number, picked with the pill.
        Metric m{"NETWORK", kGreen};
        bool up = g->netShowUp;
        m.big = sys::formatRate(up ? s.netUp : s.netDown);
        m.line1 = up ? "DOWN " + sys::formatRate(s.netDown) : "UP " + sys::formatRate(s.netUp);
        m.line2 = s.netAdapter.empty() ? std::string("NO ADAPTER") : s.netAdapter;
        m.pill = up ? "UP" : "DOWN";
        m.onPill = [] {
            g->netShowUp = !g->netShowUp;
            toast(g->netShowUp ? "Network: showing upload" : "Network: showing download");
        };
        double top = niceCeil(std::max(s.netDownHist.max(), s.netUpHist.max()), 128.0 * 1024.0);
        std::string label = sys::formatRate(top);
        const sys::History* bars = up ? &s.netUpHist : &s.netDownHist;
        const sys::History* line = up ? &s.netDownHist : &s.netUpHist;
        Color barColor = up ? kOrange : kGreen, lineColor = up ? kGreen : kOrange;
        m.chart = [=](Rect r, bool framed) {
            historyChart(r, *bars, line, static_cast<float>(top), barColor, lineColor, framed ? label.c_str() : "", framed);
        };
        out.push_back(std::move(m));
    }
    // Mini mode shows one detail line: usually line1, but the temperature for
    // the CPU and both directions for the disk.
    for (Metric& m : out) m.miniLine = m.line1;
    if (s.hasTemperature) {
        std::snprintf(buf, sizeof buf, "THERMAL %.0f\xC2\xB0" "C", s.temperatureC);
        out[0].miniLine = buf;
    }
    out[3].miniLine = "R " + sys::formatRate(s.diskRead) + "   W " + sys::formatRate(s.diskWrite);
    return out;
}

void tiles(float avail, float chartH) {
    float gap = S(18);
    float w = std::floor((avail - 4.0f * gap) / 5.0f) - cardShadow();
    std::vector<Metric> metrics = buildMetrics();
    for (size_t i = 0; i < metrics.size(); ++i) {
        if (i > 0) ImGui::SameLine(0, gap);
        ImGui::PushID(static_cast<int>(i));
        statTile(metrics[i], w, chartH);
        ImGui::PopID();
    }
}

void coresCard(float width, float contentH) {
    const neo::Theme& t = T();
    char title[64];
    std::snprintf(title, sizeof title, "CPU  /  %d THREADS", static_cast<int>(g->snap.cores.size()));
    ui::BeginCard(title, width, kOrange);
    ui::ImGuiPainter p;
    float cw = contentWidth(width);
    ImVec2 at = ImGui::GetCursorScreenPos();

    const std::vector<float>& cores = g->snap.cores;
    int n = static_cast<int>(cores.size());
    float dt = ImGui::GetIO().DeltaTime;
    g->shownCores.resize(static_cast<size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i)
        g->shownCores[static_cast<size_t>(i)] = neo::approach(g->shownCores[static_cast<size_t>(i)], cores[static_cast<size_t>(i)], dt, 9.0f);

    if (n > 0) {
        float gap = S(10), rowGap = S(8);
        float sh = std::round(shadow() * 0.6f);
        int maxCols = std::max(1, static_cast<int>((cw + gap) / (S(36) + gap)));
        int rows = (n + maxCols - 1) / maxCols;
        int cols = (n + rows - 1) / rows;
        float ls = smallSize();
        float labelH = ls + S(4);
        float barW = std::floor((cw - (cols - 1) * gap - sh) / cols);
        float barH = std::floor((contentH - (rows - 1) * rowGap - rows * labelH - sh) / rows);
        for (int i = 0; i < n; ++i) {
            int r = i / cols, c = i % cols;
            Rect bar{at.x + c * (barW + gap), at.y + r * (barH + labelH + rowGap), barW, barH};
            Rect face = neo::drawBlock(p, t, bar, t.track, sh, neo::WidgetState{}, 0.0f);
            Rect in = face.inset(t.borderWidth);
            float v = g->shownCores[static_cast<size_t>(i)];
            float h = std::round(in.h * std::clamp(v / 100.0f, 0.0f, 1.0f));
            Color fill = loadColor(cores[static_cast<size_t>(i)]);
            if (h >= 1.0f) p.fillRect({in.x, in.bottom() - h, in.w, h}, fill, 0.0f);

            char pct[8];
            std::snprintf(pct, sizeof pct, "%.0f%%", cores[static_cast<size_t>(i)]);
            float ps = std::round(ls * 0.95f);
            Vec2 pm = measure(p, pct, ps);
            float ty = in.y + S(4);
            bool onFill = in.bottom() - h <= ty;
            textAt(p, in.center().x - pm.x * 0.5f, ty, pct, onFill ? neo::readableText(t, fill) : t.text, ps);

            char idx[8];
            std::snprintf(idx, sizeof idx, "%d", i);
            Vec2 im = measure(p, idx, ls);
            textAt(p, bar.center().x - im.x * 0.5f, bar.bottom() + sh + S(1), idx, t.textMuted, ls);
        }
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, contentH));
    ui::EndCard();
}

// Vertical step between drive rows: row + small shadow + gap.
float storageRowStep() { return S(26) + std::round(shadow() * 0.6f) + S(9); }

void storageCard(float width, float contentH) {
    const neo::Theme& t = T();
    ui::BeginCard("STORAGE", width, kBlue);
    ui::ImGuiPainter p;
    float cw = contentWidth(width);
    ImVec2 at = ImGui::GetCursorScreenPos();
    float ls = smallSize();
    float rowH = S(26), gap = S(9);
    float sh = std::round(shadow() * 0.6f);
    int fit = std::max(1, static_cast<int>((contentH + gap) / storageRowStep()));
    if (fit < static_cast<int>(g->snap.drives.size())) fit = std::max(1, fit - 1);  // room for "+N MORE"
    const auto& drives = g->snap.drives;
    float rootW = measure(p, "W:", t.fontSize, neo::FontRole::Heading).x + S(10);
    float infoW = measure(p, "999 GB FREE OF 999 GB", ls).x + S(12);
    for (int i = 0; i < static_cast<int>(drives.size()) && i < fit; ++i) {
        const sys::DriveInfo& d = drives[static_cast<size_t>(i)];
        float y = at.y + i * (rowH + sh + gap);
        std::string root = d.root.substr(0, 2);
        Vec2 rm = measure(p, root.c_str(), t.fontSize, neo::FontRole::Heading);
        textAt(p, at.x, y + (rowH - rm.y) * 0.5f, root.c_str(), t.text, t.fontSize, neo::FontRole::Heading);

        std::string info = sys::formatBytes(static_cast<double>(d.free)) + " FREE OF " +
                           sys::formatBytes(static_cast<double>(d.total));
        Vec2 im = measure(p, info.c_str(), ls);
        textAt(p, at.x + cw - sh - im.x, y + (rowH - im.y) * 0.5f, info.c_str(), t.textMuted, ls);

        Rect bar{at.x + rootW, y, cw - rootW - infoW - sh, rowH};
        Rect face = neo::drawBlock(p, t, bar, t.track, sh, neo::WidgetState{}, 0.0f);
        Rect in = face.inset(t.borderWidth);
        float used = d.total ? 1.0f - static_cast<float>(d.free) / static_cast<float>(d.total) : 0.0f;
        Color fill = used > 0.9f ? t.danger : (used > 0.75f ? t.warning : kBlue);
        float fw = std::round(in.w * used);
        p.fillRect({in.x, in.y, fw, in.h}, fill, 0.0f);

        char label[128];
        std::string name = d.label.empty() ? (d.removable ? "Removable" : "Local Disk") : d.label;
        std::snprintf(label, sizeof label, "%s  %.0f%%", name.c_str(), used * 100.0f);
        float ts = std::round(ls * 0.95f);
        Vec2 tm = measure(p, label, ts);
        p.pushClip(in);
        textAt(p, in.x + S(7), in.y + (in.h - tm.y) * 0.5f, label,
               neo::readableText(t, fw > tm.x + S(10) ? fill : t.track), ts);
        p.popClip();
    }
    if (static_cast<int>(drives.size()) > fit) {
        char more[32];
        std::snprintf(more, sizeof more, "+%d MORE", static_cast<int>(drives.size()) - fit);
        textAt(p, at.x, at.y + contentH - ls, more, t.textMuted, ls);
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, contentH));
    ui::EndCard();
}

// Column layout of the process table.
struct Columns {
    float name, pid, cpu, mem, gpu, io, threads, end;  // left x of each column, end = right edge
};

Columns columnsFor(float x, float w) {
    Columns c;
    c.end = x + w;
    c.threads = c.end - S(88);
    c.io = c.threads - S(104);
    c.gpu = c.io - S(76);
    c.mem = c.gpu - S(112);
    c.cpu = c.mem - S(150);
    c.pid = c.cpu - S(84);
    c.name = x;
    return c;
}

// Clickable column header with a sort chevron.
void headerCell(const char* id, const char* label, SortKey key, float x0, float x1, float y, float h,
                bool alignRight) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, x1 - x0), h));
    if (ImGui::IsItemClicked()) {
        if (g->sort == key)
            g->descending = !g->descending;
        else {
            g->sort = key;
            g->descending = key != SortKey::Name;  // numbers: biggest first
        }
    }
    Color ink = neo::readableText(t, t.border);
    if (ImGui::IsItemHovered()) {
        p.fillRect({x0, y, x1 - x0, h}, t.primary, 0.0f);
        ink = neo::readableText(t, t.primary);
    }
    float ls = smallSize();
    Vec2 m = measure(p, label, ls, neo::FontRole::Heading);
    float pad = S(10);
    float chev = g->sort == key ? S(14) : 0.0f;
    float tx = alignRight ? x1 - pad - m.x - chev : x0 + pad;
    float ty = y + std::round((h - m.y) * 0.5f);
    textAt(p, tx, ty, label, ink, ls, neo::FontRole::Heading);
    if (g->sort == key) {
        float cx = tx + m.x + S(8), cy = y + h * 0.5f, s = S(4);
        Vec2 pts[3] = {{cx - s, g->descending ? cy - s * 0.5f : cy + s * 0.5f},
                       {cx, g->descending ? cy + s * 0.5f : cy - s * 0.5f},
                       {cx + s, g->descending ? cy - s * 0.5f : cy + s * 0.5f}};
        p.polyline(pts, 3, ink, S(2.5f));
    }
}

void processesCard(float width, float contentH) {
    const neo::Theme& t = T();
    buildRows();
    char title[96];
    std::snprintf(title, sizeof title, "PROCESSES  /  %s RUNNING", withCommas(g->snap.processes.size()).c_str());
    ui::BeginCard(title, width, kPurple);
    ui::ImGuiPainter p;
    float cw = contentWidth(width);
    ImVec2 at = ImGui::GetCursorScreenPos();

    // Toolbar: filter, group toggle, end task.
    float barH = buttonItemH();
    RowLayout row(barH, t.spacing);
    float searchW = std::min(S(340), cw * 0.45f);
    row.place(searchW + lift() + shadow(), barH);
    if (g->focusSearch) {
        ImGui::SetKeyboardFocusHere();
        g->focusSearch = false;
    }
    ui::InputText("##filter", &g->filter, "Filter by name or PID   (Ctrl+F)", searchW);
    if (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape)) g->filter.clear();
    row.x += S(8);
    row.place(S(190), T().checkSize + lift() + shadow());
    ui::Toggle("GROUP BY NAME", &g->group, kPurple);

    int sel = selectedRow();
    bool canEnd = sel >= 0;
    std::string endLabel = "END TASK";
    if (canEnd && g->group && g->rows[static_cast<size_t>(sel)].instances > 1)
        endLabel = "END " + std::to_string(g->rows[static_cast<size_t>(sel)].instances) + " TASKS";
    float endW = S(150);
    row.x = at.x + cw - buttonItemW(endW);
    ui::BeginDisabled(!canEnd);
    if (rowButton(row, (endLabel + "##end").c_str(), t.danger, endW)) askEndSelected();
    ui::EndDisabled();
    row.end(cw);

    // The table is one neo block: hard shadow, outline, a solid header strip
    // and a scrolling list. Columns stop short of the (always shown) scrollbar.
    float bw = t.borderWidth;
    float tableW = cw - shadow();
    float y = at.y + barH + S(6);
    float headH = S(28);
    float listY = y + headH;
    float listH = std::max(S(60), at.y + contentH - listY - shadow());
    Rect frame{at.x, y, tableW, listY + listH - y};
    p.fillRect({frame.x + shadow(), frame.y + shadow(), frame.w, frame.h}, t.shadow, 0.0f);
    p.fillRect(frame, t.border, 0.0f);
    p.fillRect({frame.x + bw, listY, frame.w - 2 * bw, listH - bw}, t.surface, 0.0f);

    float scrollW = ImGui::GetStyle().ScrollbarSize;
    float rowsX = at.x + bw;
    float rowsW = tableW - 2 * bw - scrollW;
    Columns cols = columnsFor(rowsX, rowsW);
    headerCell("##hname", "NAME", SortKey::Name, cols.name, cols.pid, y, headH, false);
    headerCell("##hpid", "PID", SortKey::Pid, cols.pid, cols.cpu, y, headH, true);
    headerCell("##hcpu", "CPU", SortKey::Cpu, cols.cpu, cols.mem, y, headH, true);
    headerCell("##hmem", "MEMORY", SortKey::Memory, cols.mem, cols.gpu, y, headH, true);
    headerCell("##hgpu", "GPU", SortKey::Gpu, cols.gpu, cols.io, y, headH, true);
    headerCell("##hio", "I/O", SortKey::Io, cols.io, cols.threads, y, headH, true);
    headerCell("##hthr", "THREADS", SortKey::Threads, cols.threads, cols.end, y, headH, true);

    ImGui::SetCursorScreenPos(ImVec2(rowsX, listY));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##rows", ImVec2(tableW - 2 * bw, listH - bw), ImGuiChildFlags_None,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    {
        ui::ImGuiPainter rp;
        float rowH = S(28);
        float rowW = rowsW;
        float rs = rowTextSize();
        if (g->scrollToSel && sel >= 0) {
            float top = sel * rowH, wh = ImGui::GetWindowHeight();
            if (top < ImGui::GetScrollY()) ImGui::SetScrollY(top);
            else if (top + rowH > ImGui::GetScrollY() + wh) ImGui::SetScrollY(top + rowH - wh);
        }
        g->scrollToSel = false;

        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(g->rows.size()), rowH);
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                const sys::ProcessInfo& pr = g->rows[static_cast<size_t>(i)];
                ImGui::PushID(static_cast<int>(pr.pid));
                ImVec2 pos = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##row", ImVec2(rowW, rowH));
                if (ImGui::IsItemClicked()) select(pr);
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    select(pr);
                    openMenuFor(pr);
                }
                bool selected = isSelected(pr);
                bool hovered = ImGui::IsItemHovered();
                Rect rr{pos.x, pos.y, rowW, rowH};
                Color bg = selected ? t.primary : (hovered ? t.track : (i % 2 ? t.surface : t.background.mix(t.surface, 0.5f)));
                rp.fillRect(rr, bg, 0.0f);
                if (selected) {
                    rp.fillRect({rr.x, rr.y, rr.w, bw}, t.border, 0.0f);
                    rp.fillRect({rr.x, rr.bottom() - bw, rr.w, bw}, t.border, 0.0f);
                }
                Color ink = selected ? neo::readableText(t, t.primary) : t.text;
                Color muted = selected ? ink : t.textMuted;
                float ty = rr.y + std::round((rowH - rs) * 0.5f) - S(1);
                float pad = S(10);

                rp.pushClip({cols.name + pad, rr.y, cols.pid - cols.name - pad, rowH});
                textAt(rp, cols.name + pad, ty, pr.name.c_str(), ink, rs);
                if (pr.instances > 1) {
                    char cnt[16];
                    std::snprintf(cnt, sizeof cnt, "x%d", pr.instances);
                    float nx = cols.name + pad + measure(rp, pr.name.c_str(), rs).x + S(8);
                    float bs = smallSize();
                    Vec2 cm = measure(rp, cnt, bs, neo::FontRole::Heading);
                    Rect chip{nx, rr.y + std::round((rowH - cm.y - S(4)) * 0.5f), cm.x + S(10), cm.y + S(4)};
                    rp.fillRect(chip, t.border, 0.0f);
                    textAt(rp, chip.x + S(5), chip.y + S(2), cnt, neo::readableText(t, t.border), bs, neo::FontRole::Heading);
                }
                rp.popClip();

                auto rightText = [&](const std::string& s, float colEnd, Color c) {
                    Vec2 m = measure(rp, s.c_str(), rs);
                    textAt(rp, colEnd - pad - m.x, ty, s.c_str(), c, rs);
                };
                rightText(g->group && pr.instances > 1 ? std::string("-") : std::to_string(pr.pid), cols.cpu,
                          muted);
                if (pr.accessible) {
                    char cpu[16];
                    std::snprintf(cpu, sizeof cpu, "%.1f%%", pr.cpu);
                    rightText(cpu, cols.mem, ink);
                    // Mini usage bar left of the number.
                    float bwid = S(46), bh = S(10);
                    Rect mb{cols.cpu + S(12), rr.y + std::round((rowH - bh) * 0.5f), bwid, bh};
                    rp.fillRect(mb, t.border, 0.0f);
                    Rect mi = mb.inset(std::max(1.0f, std::round(bw * 0.5f)));
                    rp.fillRect(mi, selected ? t.surface : t.track, 0.0f);
                    float oneThread = 100.0f / static_cast<float>(std::max(1, g->sampler.info().logicalCpus));
                    float frac = std::clamp(pr.cpu / oneThread, 0.0f, 1.0f);  // full bar = one busy thread
                    if (frac > 0.0f) rp.fillRect({mi.x, mi.y, std::max(1.0f, std::round(mi.w * frac)), mi.h}, loadColor(100.0f * frac), 0.0f);
                    rightText(sys::formatBytes(static_cast<double>(pr.memory)), cols.gpu, ink);
                    char gpu[16];
                    std::snprintf(gpu, sizeof gpu, "%.0f%%", pr.gpu);
                    rightText(pr.gpu >= 0.5f ? std::string(gpu) : std::string("-"), cols.io, pr.gpu >= 0.5f ? ink : muted);
                    rightText(pr.io >= 1.0 ? sys::formatRate(pr.io) : std::string("-"), cols.threads, pr.io >= 1.0 ? ink : muted);
                } else {
                    rightText("-", cols.mem, muted);
                    rightText("-", cols.gpu, muted);
                    rightText("-", cols.io, muted);
                    rightText("-", cols.threads, muted);
                }
                rightText(std::to_string(pr.threads), cols.end, muted);
                ImGui::PopID();
            }
        }
        if (g->rows.empty()) {
            const char* msg = g->filter.empty() ? "Waiting for the first sample..." : "No process matches the filter";
            Vec2 m = measure(rp, msg, rs);
            ImVec2 wp = ImGui::GetWindowPos();
            textAt(rp, wp.x + (rowW - m.x) * 0.5f, wp.y + S(20), msg, t.textMuted, rs);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, contentH));
    ui::EndCard();
}

// One block of the SENSORS panel: colored title tag, then label / value rows.
struct SensorRow {
    std::string label, value;
    Color color;  // value color; alpha 0 = normal text
};

void sensorBlock(Rect r, const char* title, Color color, const std::vector<SensorRow>& rows) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    Rect face = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f);
    float hs = std::round(smallSize() * 1.05f);
    Rect head{face.x, face.y, face.w, hs + S(14)};
    p.fillRect(head, color, 0.0f);
    p.fillRect({face.x, head.bottom(), face.w, t.borderWidth}, t.border, 0.0f);
    textAt(p, face.x + S(14), head.y + S(7), title, neo::readableText(t, color), hs, neo::FontRole::Heading);
    float rs = rowTextSize(), y = head.bottom() + t.borderWidth + S(10), step = rs + S(11);
    float x0 = face.x + S(14), x1 = face.right() - S(14);
    for (const SensorRow& row : rows) {
        if (y + rs > face.bottom() - S(6)) break;
        Vec2 vm = measure(p, row.value.c_str(), rs, neo::FontRole::Heading);
        p.pushClip({x0, y - S(2), std::max(0.0f, x1 - vm.x - S(12) - x0), step});
        textAt(p, x0, y, row.label.c_str(), t.textMuted, rs);
        p.popClip();
        textAt(p, x1 - vm.x, y, row.value.c_str(), row.color.a ? (g->dark ? row.color : row.color.darken(0.35f)) : t.text, rs,
               neo::FontRole::Heading);
        y += step;
    }
}

void sensorsPanel() {
    const neo::Theme& t = T();
    if (g->openSensors) {
        ImGui::OpenPopup("##sensors");
        g->openSensors = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 size(std::min(S(1040), vp->WorkSize.x - S(40)), std::min(S(760), vp->WorkSize.y - S(40)));
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ui::ToImVec4(Color{0, 0, 0, 150}));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ImGui::BeginPopupModal("##sensors", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        const sys::Snapshot& s = g->snap;
        const sys::StaticInfo& info = g->sampler.info();
        const Color none{0, 0, 0, 0};
        auto num = [](const char* fmt, double v) {
            char b[64];
            std::snprintf(b, sizeof b, fmt, v);
            return std::string(b);
        };
        auto pct = [](double a, double b) { return b > 0.0 ? 100.0 * a / b : 0.0; };
        auto degrees = [&](float c) { return num("%.0f\xC2\xB0" "C", c); };

        ui::ImGuiPainter p;
        ImVec2 wp = ImGui::GetWindowPos();
        float cs = cardShadow();
        Rect card{wp.x, wp.y, size.x - cs, size.y - cs};
        neo::drawCard(p, t, card, "SENSORS  /  EVERYTHING WINDOWS REPORTS", kOrange);

        std::vector<SensorRow> cpu, mem, bat, temp;
        float busiest = 0.0f;
        for (float c : s.cores) busiest = std::max(busiest, c);
        cpu.push_back({"Model", shortCpuName(info.cpuName), none});
        cpu.push_back({"Usage", num("%.0f%%", s.cpu), loadColor(s.cpu)});
        if (s.cpuMhz > 0.0f) cpu.push_back({"Clock now  (base " + num("%.2f GHz)", s.cpuBaseMhz / 1000.0), num("%.2f GHz", s.cpuMhz / 1000.0), none});
        cpu.push_back({"Cores / threads", std::to_string(info.physicalCores) + " / " + std::to_string(info.logicalCpus), none});
        cpu.push_back({"Busiest thread", num("%.0f%%", busiest), none});
        if (s.hasTemperature) cpu.push_back({"Thermal (hottest zone)", degrees(s.temperatureC), tempColor(s.temperatureC)});
        cpu.push_back({"Processes / threads", std::to_string(s.processCount) + " / " + std::to_string(s.threadCount), none});
        cpu.push_back({"Handles", std::to_string(s.handleCount), none});
        cpu.push_back({"Uptime", sys::formatUptime(s.uptimeMs), none});

        double used = static_cast<double>(s.memUsed), total = static_cast<double>(s.memTotal);
        mem.push_back({"In use", sys::formatBytes(used) + num("  (%.0f%%)", pct(used, total)), none});
        mem.push_back({"Available", sys::formatBytes(total - used), none});
        mem.push_back({"Installed (usable)", sys::formatBytes(total), none});
        mem.push_back({"Committed", sys::formatBytes(static_cast<double>(s.commitUsed)) + " / " + sys::formatBytes(static_cast<double>(s.commitLimit)), none});
        if (s.commitLimit > s.memTotal) mem.push_back({"Page file", sys::formatBytes(static_cast<double>(s.commitLimit - s.memTotal)), none});
        const sys::ProcessInfo* hog = nullptr;
        for (const sys::ProcessInfo& pr : s.processes)
            if (!hog || pr.memory > hog->memory) hog = &pr;
        if (hog) mem.push_back({"Biggest: " + hog->name, sys::formatBytes(static_cast<double>(hog->memory)), none});

        if (s.hasBattery) {
            bat.push_back({"Charge", std::to_string(s.batteryPercent) + "%", none});
            std::string state = s.charging ? "Plugged in" : "On battery";
            if (s.hasBatteryRate && s.batteryWatts > 0.05f) state = "Charging " + num("%.1f W", s.batteryWatts);
            else if (s.hasBatteryRate && s.batteryWatts < -0.05f) state = "Draining " + num("%.1f W", -s.batteryWatts);
            bat.push_back({"Power", state, s.batteryWatts < -0.05f ? t.warning : none});
            if (s.batteryMinutesLeft >= 0)
                bat.push_back({"Time left (at this drain)", std::to_string(s.batteryMinutesLeft / 60) + " h " + std::to_string(s.batteryMinutesLeft % 60) + " min", none});
            if (s.batteryFullWh > 0.0f) {
                bat.push_back({"Energy now / full", num("%.1f", s.batteryNowWh) + num(" / %.1f Wh", s.batteryFullWh), none});
                double health = pct(s.batteryFullWh, s.batteryDesignWh);
                bat.push_back({"Health  (design " + num("%.1f Wh)", s.batteryDesignWh), num("%.0f%%", health),
                               health < 70.0 ? t.danger : (health < 85.0 ? t.warning : none)});
            }
            if (s.batteryVolts > 0.0f) bat.push_back({"Voltage", num("%.2f V", s.batteryVolts), none});
            bat.push_back({"Charge cycles", s.batteryCycles > 0 ? std::to_string(s.batteryCycles) : std::string("not reported"), none});
            if (!s.batteryName.empty()) bat.push_back({"Battery", s.batteryName, none});
        } else {
            bat.push_back({"Battery", "none (desktop)", none});
        }

        for (const auto& z : s.thermalZones) {
            std::string name = z.name;
            size_t dot = name.find_last_of(".\\");
            if (dot != std::string::npos) name = name.substr(dot + 1);
            temp.push_back({"Thermal zone " + name, degrees(z.value), tempColor(z.value)});
        }
        for (const auto& d : s.driveTemps)
            for (size_t k = 0; k < d.temps.size(); ++k)
                temp.push_back({(k == 0 ? d.model : "  sensor " + std::to_string(k + 1)), degrees(d.temps[k]),
                                d.warning > 0.0f && d.temps[k] >= d.warning ? t.danger : tempColor(d.temps[k] + 15.0f)});
        if (temp.empty()) temp.push_back({"Temperatures", "none reported", none});

        float pad = S(24), gap = S(22);
        float x = card.x + t.borderWidth + pad, top = card.y + 2 * t.borderWidth + neo::cardHeaderHeight(t) + pad;
        float noteH = smallSize() * 2 + S(10), btnH = buttonItemH();
        float w = std::floor((card.w - 2 * t.borderWidth - 2 * pad - gap) * 0.5f) - shadow();
        float h = std::floor((card.bottom() - t.borderWidth - pad - btnH - S(14) - top - gap) * 0.5f) - shadow();
        sensorBlock({x, top, w, h}, "CPU", kRed, cpu);
        sensorBlock({x + w + shadow() + gap, top, w, h}, "MEMORY", kYellow, mem);
        sensorBlock({x, top + h + shadow() + gap, w, h}, "BATTERY", kGreen, bat);
        sensorBlock({x + w + shadow() + gap, top + h + shadow() + gap, w, h}, "TEMPERATURES", kOrange, temp);

        float by = card.bottom() - t.borderWidth - pad - btnH + S(4);
        float ns = smallSize();
        textAt(p, x, by + std::round((btnH - noteH) * 0.5f), "CPU die, GPU and fan sensors need a kernel driver with admin rights", t.textMuted, ns);
        textAt(p, x, by + std::round((btnH - noteH) * 0.5f) + ns + S(6), "on Windows, so they can't be read here. Thermal zones are the firmware's own sensors.", t.textMuted, ns);
        float bw = S(130);
        ImGui::SetCursorScreenPos(ImVec2(card.right() - t.borderWidth - pad - buttonItemW(bw), by));
        if (ui::Button("CLOSE", kOrange, ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void confirmDialog() {
    const neo::Theme& t = T();
    if (g->openConfirm) {
        ImGui::OpenPopup("##confirm");
        g->openConfirm = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 size(S(560), S(250));
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));  // the card is drawn by hand
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ui::ToImVec4(Color{0, 0, 0, 150}));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ImGui::BeginPopupModal("##confirm", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings)) {
        ui::ImGuiPainter p;
        ImVec2 wp = ImGui::GetWindowPos();
        float cs = cardShadow();
        Rect card{wp.x, wp.y, size.x - cs, size.y - cs};
        neo::drawCard(p, t, card, g->confirmGroup ? "END ALL OF THEM?" : "END THIS PROCESS?", t.danger);

        float x = card.x + t.borderWidth + S(24);
        float y = card.y + 2 * t.borderWidth + neo::cardHeaderHeight(t) + S(18);
        const sys::ProcessInfo& c = g->confirm;
        float ns = fitSize(p, c.name.c_str(), S(30), card.w - S(60), neo::FontRole::Heading);
        textAt(p, x, y, c.name.c_str(), t.text, ns, neo::FontRole::Heading);
        y += ns + S(8);
        char line[160];
        if (g->confirmGroup)
            std::snprintf(line, sizeof line, "%d processes  /  %s memory", c.instances,
                          sys::formatBytes(static_cast<double>(c.memory)).c_str());
        else
            std::snprintf(line, sizeof line, "PID %u  /  %s memory  /  %u threads", c.pid,
                          sys::formatBytes(static_cast<double>(c.memory)).c_str(), c.threads);
        textAt(p, x, y, line, t.text, t.fontSize);
        y += t.fontSize + S(6);
        textAt(p, x, y, "Anything unsaved in it will be lost.", t.textMuted, smallSize());

        float bw = S(130);
        float by = card.bottom() - t.borderWidth - S(20) - T().controlHeight - lift();
        float bx = card.right() - t.borderWidth - S(20) - 2 * buttonItemW(bw) - t.spacing;
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        bool cancel = ui::Button("CANCEL", t.surface, ImVec2(bw, T().controlHeight));
        ImGui::SetCursorScreenPos(ImVec2(bx + buttonItemW(bw) + t.spacing, by));
        bool confirm = ui::Button("END TASK##confirm", t.danger, ImVec2(bw, T().controlHeight));
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) cancel = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
            confirm = true;
        if (confirm) endConfirmed();
        if (confirm || cancel) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void statusBar(float width) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    float ls = smallSize();
    ImVec2 at = ImGui::GetCursorScreenPos();
    const sys::Snapshot& s = g->snap;
    char left[192];
    std::snprintf(left, sizeof left, "%s PROCESSES   %s THREADS   %s HANDLES   SAMPLING EVERY %s",
                  withCommas(s.processCount).c_str(), withCommas(s.threadCount).c_str(),
                  withCommas(s.handleCount).c_str(), kIntervalNames[g->interval]);
    textAt(p, at.x, at.y, left, t.textMuted, ls);
    const char* keys = "CTRL+F search   UP/DOWN select   DEL end task   RIGHT-CLICK more   G group   P pause   S sensors   L log   M mini   ESC deselect";
    Vec2 km = measure(p, keys, ls);
    textAt(p, at.x + width - km.x - shadow(), at.y, keys, t.textMuted, ls);
    ImGui::Dummy(ImVec2(width, ls));
}

// Toast, bottom-right, sliding in. Long messages are shortened to fit the window.
void drawToast() {
    const neo::Theme& t = T();
    double age = ImGui::GetTime() - g->toastTime;
    if (age >= 3.5 || g->toast.empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ui::ImGuiPainter p(ImGui::GetForegroundDrawList());
    float fs = g->mini ? smallSize() : t.fontSize;
    float margin = g->mini ? S(14) : S(60);
    float maxW = vp->WorkSize.x - 2 * margin - S(36) - shadow();
    std::string text = g->toast;
    while (text.size() > 4 && measure(p, text.c_str(), fs).x > maxW) text = text.substr(0, text.size() - 4) + "...";
    Vec2 m = measure(p, text.c_str(), fs);
    float slide = static_cast<float>(std::min(1.0, age * 8.0));
    Rect r{vp->WorkPos.x + vp->WorkSize.x - m.x - margin - S(36) - shadow(),
           vp->WorkPos.y + vp->WorkSize.y - m.y - S(20) - margin - shadow() + (1.0f - slide) * S(30), m.x + S(36),
           m.y + S(20)};
    Rect face = neo::drawBlock(p, t, r, t.primary, shadow(), neo::WidgetState{}, 0.0f);
    textAt(p, face.x + S(18), face.y + S(10), text.c_str(), neo::readableText(t, t.primary), fs);
}

// A colored tag block with a label (and a chevron when clickable).
// Returns true when clicked (only if clickable).
bool miniTag(const char* id, Rect r, const char* label, Color fill, bool clickable) {
    if (clickable) return pillButton(id, r, r, label, fill);
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    Rect face = neo::drawBlock(p, t, r, fill, std::round(shadow() * 0.6f), neo::WidgetState{}, 0.0f);
    float ls = std::round(smallSize() * 0.92f);
    Vec2 m = measure(p, label, ls, neo::FontRole::Heading);
    textAt(p, face.x + std::round((face.w - m.x) * 0.5f), face.y + std::round((face.h - m.y) * 0.5f), label,
           neo::readableText(t, fill), ls, neo::FontRole::Heading);
    return false;
}

// Mini mode: a top bar and one compact row per metric, sized to fit the
// small always-on-top window that setMini() asks the platform for.
void miniView() {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    float avail = ImGui::GetContentRegionAvail().x;

    // Top bar: logo, title, battery, on-top toggle, back to the full view.
    RowLayout row(S(kMiniBarH), S(8));
    float logo = S(30);
    row.place(logo, logo);
    {
        ImVec2 c = ImGui::GetCursorScreenPos();
        drawLogo(p, c.x, c.y, logo);
        ImGui::Dummy(ImVec2(logo, logo));
    }
    float ts = S(20);
    Vec2 tm = measure(p, "BRUTE//SYS", ts, neo::FontRole::Heading);
    row.place(tm.x, tm.y);
    {
        ImVec2 c = ImGui::GetCursorScreenPos();
        textAt(p, c.x, c.y, "BRUTE//SYS", t.text, ts, neo::FontRole::Heading);
        ImGui::Dummy(ImVec2(tm.x, tm.y));
    }
    float fullW = S(64), toggleW = S(110);
    row.x = std::max(row.x, row.x0 + avail - buttonItemW(fullW) - toggleW - S(8));
    row.place(toggleW, t.checkSize + lift() + shadow());
    if (ui::Toggle("ON TOP", &g->pinned, kGreen)) PlatformSetTopmost(g->pinned);
    if (rowButton(row, "FULL", t.surface, fullW)) setMini(false);
    row.end(avail);

    // One row per metric.
    std::vector<Metric> metrics = buildMetrics();
    ImVec2 at = ImGui::GetCursorScreenPos();
    at.y += S(kMiniGap) - ImGui::GetStyle().ItemSpacing.y;
    float rowH = S(kMiniRowH), leftW = S(176);
    for (size_t i = 0; i < metrics.size(); ++i) {
        const Metric& m = metrics[i];
        Rect r{at.x, at.y + i * (rowH + shadow() + S(kMiniGap)), avail - shadow(), rowH};
        Rect face = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f);
        Rect in = face.inset(t.borderWidth + S(9));

        std::string label = m.pill.empty() ? m.title : m.title + "  " + m.pill;
        float tagH = S(22);
        float tagW = m.pill.empty() ? measure(p, label.c_str(), std::round(smallSize() * 0.92f), neo::FontRole::Heading).x + S(16)
                                    : pillWidth(label.c_str());
        ImGui::PushID(static_cast<int>(i));
        if (miniTag("##tag", {in.x, in.y, tagW, tagH}, label.c_str(), m.color, !m.pill.empty()) && m.onPill) m.onPill();
        ImGui::PopID();

        float bigSize = fitSize(p, m.big.c_str(), S(28), leftW, neo::FontRole::Heading);
        textAt(p, in.x, in.y + tagH + S(5), m.big.c_str(), t.text, bigSize, neo::FontRole::Heading);
        float ls = std::round(smallSize() * 0.9f);
        p.pushClip({in.x, in.y, leftW, in.h});
        textAt(p, in.x, in.bottom() - ls, m.miniLine.c_str(), t.textMuted, ls);
        p.popClip();

        Rect chart{in.x + leftW + S(10), in.y, in.right() - in.x - leftW - S(10), in.h};
        m.chart(chart, false);
    }
    ImGui::SetCursorScreenPos(at);
    float total = metrics.size() * (rowH + shadow()) + (metrics.size() - 1) * S(kMiniGap);
    ImGui::Dummy(ImVec2(avail, total));
}

}  // namespace

// ---------------------------------------------------------------------------
// App entry points
// ---------------------------------------------------------------------------

const wchar_t* AppWindowTitle() { return L"BRUTE//SYS  -  made with Neo"; }

// Flags: --dark
void AppInit(float dpiScale, int argc, char** argv) {
    g = new AppState();
    g->dpi = dpiScale;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--dark") == 0) g->dark = true;

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    auto load = [&](const char* path) -> ImFont* {
        if (::GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
        return io.Fonts->AddFontFromFileTTF(path);
    };
    ImFont* body = load("C:\\Windows\\Fonts\\segoeuib.ttf");
    ImFont* heading = load("C:\\Windows\\Fonts\\seguibl.ttf");
    ui::SetFonts(body, heading ? heading : body);
    ImGuiStyle& style = ImGui::GetStyle();
    style.FontSizeBase = 16.0f;
    style.FontScaleDpi = dpiScale;
    applyTheme();

    g->sampler.sample();  // first reading, so the UI has static numbers right away
    g->sampler.start(kIntervals[g->interval]);
}

void AppFrame() {
    const neo::Theme& t = T();
    handleShortcuts();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        g->mini ? ImVec2(S(kMiniPad), S(kMiniPad)) : ImVec2(S(22), S(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), S(11)));
    ImGui::Begin("BRUTE//SYS", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);

    if (g->mini) {
        miniView();
        confirmDialog();
        drawToast();
        ImGui::End();
        ImGui::PopStyleVar(3);
        return;
    }

    float avail = ImGui::GetContentRegionAvail().x;
    float spacingY = ImGui::GetStyle().ItemSpacing.y;
    header(avail - cardShadow());
    tiles(avail, S(84));

    // The bottom row fills the remaining height, leaving room for the status bar.
    float statusH = smallSize();
    float bottomH = ImGui::GetContentRegionAvail().y - statusH - spacingY;
    float gap = S(22);
    float leftW = std::floor(avail * 0.34f);
    float rightW = avail - leftW - gap;

    // Storage gets the room its drives need (within limits); CPU bars take the rest.
    float storageNeed = static_cast<float>(std::max<size_t>(1, g->snap.drives.size())) * storageRowStep() - S(9);
    float storageContent = std::clamp(storageNeed, S(40), std::round(bottomH * 0.45f));
    float coresContent = bottomH - cardOuterHeight(storageContent, true) - spacingY - cardOuterHeight(0.0f, true);
    ImGui::BeginGroup();
    coresCard(leftW - cardShadow(), std::max(S(100), coresContent));
    storageCard(leftW - cardShadow(), std::max(S(40), storageContent));
    ImGui::EndGroup();
    ImGui::SameLine(0, gap);
    processesCard(rightW - cardShadow(), bottomH - cardOuterHeight(0.0f, true));

    statusBar(avail);
    processMenu();
    sensorsPanel();
    confirmDialog();
    drawToast();

    ImGui::End();
    ImGui::PopStyleVar(3);
}

void AppTick() {
    if (!g->trayReady) {
        PlatformTrayEnable();
        g->trayReady = true;
    }
    if (g->sampler.latest(g->snap)) {
        g->snapTime = ImGui::GetTime();
        onSnapshot();
    }
}

void AppAfterFrame() {}

void AppShutdown() {
    g->sampler.stop();
    if (g->log) std::fclose(g->log);
    delete g;
    g = nullptr;
}

float AppBackgroundColor(int channel) {
    Color c = ui::GetTheme().background;
    return (channel == 0 ? c.r : channel == 1 ? c.g : c.b) / 255.0f;
}
