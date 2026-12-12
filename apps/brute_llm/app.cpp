// BRUTE//LLM: chat with local models through llama.cpp's llama-server, and see
// what the hardware is doing while it runs. Milestone 1: pick a model, load
// it, chat with streamed replies, live tok/s, VRAM, GPU load/temp/power.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <ctime>
#include <future>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "../brute_sys/sysinfo.h"
#include "app.h"
#include "chats.h"
#include "engine.h"
#include "gguf.h"
#include "hf.h"
#include "imgui.h"
#include "neo/neo_imgui.h"
#include "nvgpu.h"
#include "runtime.h"

namespace ui = neo::imgui;
using neo::Color;
using neo::Rect;
using neo::Vec2;

namespace {

const Color kRed = Color::hex(0xFF5C5C);
const Color kPink = Color::hex(0xFF6FA8);
const Color kBlue = Color::hex(0x74B9FF);
const Color kGreen = Color::hex(0x7BE495);
const Color kOrange = Color::hex(0xFFA552);
const Color kPurple = Color::hex(0xB28DFF);
constexpr int kNumContexts = 5;
const int kContexts[kNumContexts] = {2048, 4096, 8192, 16384, 32768};
constexpr int kApiPort = 8080;
const char* const kContextNames[kNumContexts] = {"2K", "4K", "8K", "16K", "32K"};

struct ModelFile {
    std::wstring path;
    std::string name;
    double bytes = 0.0;
    gguf::Info info;  // from the file header (info.ok false if unreadable)
};

using ChatLine = chats::Turn;

// Fonts and text sizes, set in the FONTS dialog (saved). Families by name.
struct FontPrefs {
    std::string ui = "Segoe UI", uiStyle = "Bold";        // buttons, labels
    std::string head = "Segoe UI", headStyle = "Black";   // card titles, big numbers
    std::string text = "Segoe UI";                        // chat text (bold/italic from the same family)
    std::string mono = "Consolas";                        // code
    float uiSize = 16, textSize = 16, codeScale = 0.92f, lineSpacing = 1.45f;
};

struct AppState {
    float dpi = 1.0f;
    bool dark = false;
    std::wstring root;       // folder with runtime\ and models\ (exe folder or its parent)
    std::wstring serverExe;  // empty if not found
    std::vector<ModelFile> models;
    int selected = -1;
    int gpuLayers = 99;
    bool expertsOnCpu = false;  // MoE models: keep the experts in system RAM
    bool safeVulkan = false;    // set after a Vulkan load crashed in the GPU driver (saved)
    int context = 1;  // index into kContexts
    std::string loadedName;

    llm::Engine engine;
    std::vector<ChatLine> chat;
    std::string input;
    bool focusInput = true;
    bool scrollDown = false;
    chats::Chat cur;                   // the open chat's file and title (its turns live in `chat`)
    std::vector<chats::Chat> history;  // saved chats, newest first
    bool chatStreaming = false, chatGotText = false;
    char systemPrompt[4096] = "";  // sent first in every chat (empty = none)
    float temperature = 0.7f;
    bool openChatSettings = false;
    int confirmDelete = -1, deleteTarget = -1;  // model waiting for the DELETE confirmation
    FontPrefs fonts;
    std::vector<ui::FontFamily> families;  // installed fonts
    bool fontsDirty = false, openFonts = false;
    char fontFilter[64] = "";
    int copiedMsg = -1;  // reply whose COPY was just pressed
    double copiedTime = 0;
    char tokenInput[512] = "";  // typed by the user in the TOKEN dialog, cleared after saving
    bool openToken = false;

    // Compare mode: model B runs in a second llama-server.
    llm::Engine engineB;
    int selB = -1, layersB = 0;
    std::string loadedB, cmpPrompt, cmpNameA, cmpNameB;
    struct Side {
        std::string text;
        llm::GenStats stats;
    };
    Side cmpA, cmpB;
    int cmpStage = 0;  // 0 idle, 1 A answering, 2 B answering, 5 warming A, 6 warming B
    rt::Installer installer;  // first-run llama.cpp download, and updates
    std::string runtimeTag;   // installed llama.cpp release ("" = unknown)
    bool updateChecked = false, updating = false, updateDismissed = false;
    std::string updateError;
    bool apiFixed = false;  // serve on port 8080 so other apps can find it
    std::string savedSettings;  // last written settings file contents
    double settingsTime = 0;
    bool warmA = false, warmB = false;  // has answered once since loading (the first answer is slow)
    int loadedContext = 0;
    bool cmpCancel = false, streamToCompare = false;

    sys::Sampler sampler;
    sys::Snapshot snap;
    nvgpu::Reading gpu;
    double gpuTime = -10.0, histTime = 0.0;
    sys::History tpsHist, gpuHist;

    // VRAM check after a load: predicted vs measured.
    double predicted = 0, vramBefore = -1, measured = 0, readyTime = -1;
    llm::State lastState = llm::State::Stopped;

    // Hugging Face browser.
    int view = 0;  // 0 = chat, 1 = find models
    std::string query;
    std::future<std::pair<std::vector<hf::Repo>, std::string>> searchJob;
    std::vector<hf::Repo> repos;
    std::string searchError;
    int selRepo = -1;
    struct RepoDetail {
        std::vector<hf::ModelFile> files;
        gguf::Info info;
        std::string error;
    };
    std::future<RepoDetail> repoJob;
    RepoDetail repo;
    bool repoLoading = false;
    hf::Downloader downloader;
    bool downloadSeen = false;
    std::string dlRepo;     // last download started, for RESUME and CANCEL from any view
    hf::ModelFile dlFile;
    bool dlDismissed = true;
};

AppState* g = nullptr;

float S(float v) { return std::round(v * g->dpi); }
const neo::Theme& T() { return ui::GetTheme(); }
float shadow() { return T().shadowOffset; }
float cardShadow() { return std::round(T().shadowOffset * 1.6f); }
float smallSize() { return std::round(T().fontSize * 0.78f); }

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s) {
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

bool exists(const std::wstring& p) { return ::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

neo::Theme makeTheme(bool dark, float scale) {
    neo::Theme t = dark ? neo::Theme::dark() : neo::Theme::light();
    t.fontSize = g ? g->fonts.uiSize : 16;
    t.headingSize = 32;
    t.controlHeight = std::max(36.0f, std::round(t.fontSize * 2.25f));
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
    ImGui::GetStyle().FontSizeBase = g->fonts.uiSize;
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScrollbarSize = S(14);
    style.GrabMinSize = S(28);
}

void textAt(ui::ImGuiPainter& p, float x, float y, const char* s, Color c, float size,
            neo::FontRole role = neo::FontRole::Body) {
    p.text({std::round(x), std::round(y)}, s, nullptr, c, size, role);
}

Vec2 measure(ui::ImGuiPainter& p, const char* s, float size, neo::FontRole role = neo::FontRole::Body) {
    return p.measureText(s, nullptr, size, role);
}

// Height of everything around a titled card's content (borders, padding, header, shadow).
float cardChrome() {
    const neo::Theme& t = T();
    return 3 * t.borderWidth + std::round(3.2f * t.paddingY) + neo::cardHeaderHeight(t) + cardShadow();
}
float cardContentW(float width) { return width - 2 * (T().borderWidth + T().paddingX); }

// ---------------------------------------------------------------------------
// Files: runtime and models
// ---------------------------------------------------------------------------

void findRuntime() {
    wchar_t exe[MAX_PATH];
    DWORD n = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::wstring parent = dir.substr(0, dir.find_last_of(L"\\/"));
    g->root = dir;
    for (const std::wstring& base : {dir, parent}) {
        if (exists(base + L"\\runtime\\llama-server.exe")) {
            g->root = base;
            g->serverExe = base + L"\\runtime\\llama-server.exe";
            g->runtimeTag = rt::installedTag(base + L"\\runtime");
            return;
        }
        if (exists(base + L"\\models")) g->root = base;
    }
}

void scanModels() {
    std::wstring keep = g->selected >= 0 && g->selected < static_cast<int>(g->models.size()) ? g->models[g->selected].path : L"";
    g->models.clear();
    g->selected = -1;
    WIN32_FIND_DATAW fd;
    std::wstring dir = g->root + L"\\models\\";
    HANDLE h = ::FindFirstFileW((dir + L"*.gguf").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            ModelFile m;
            m.path = dir + fd.cFileName;
            m.name = toUtf8(fd.cFileName);
            m.bytes = static_cast<double>((static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
            int part = 0, parts = 0;
            std::string base;
            if (!hf::splitPart(m.name, part, parts, base) || part == 1) gguf::readFile(m.path, m.info);  // later parts are folded in below
            g->models.push_back(std::move(m));
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
    }
    // A split model is one entry: its first part (what llama-server loads), with
    // the size of all parts. Later parts are folded into it.
    for (size_t i = 0; i < g->models.size(); ++i) {
        int part = 0, parts = 0;
        std::string base;
        if (!hf::splitPart(g->models[i].name, part, parts, base) || part != 1) continue;
        for (size_t k = 0; k < g->models.size(); ++k) {
            int p2 = 0, n2 = 0;
            std::string b2;
            if (k != i && hf::splitPart(g->models[k].name, p2, n2, b2) && b2 == base && p2 > 1) g->models[i].bytes += g->models[k].bytes;
        }
    }
    g->models.erase(std::remove_if(g->models.begin(), g->models.end(), [](const ModelFile& m) {
        int part = 0, parts = 0;
        std::string base;
        return hf::splitPart(m.name, part, parts, base) && part > 1;
    }), g->models.end());
    std::sort(g->models.begin(), g->models.end(), [](const ModelFile& a, const ModelFile& b) { return a.name < b.name; });
    for (size_t i = 0; i < g->models.size(); ++i)
        if (g->models[i].path == keep || (keep.empty() && g->selected < 0)) g->selected = static_cast<int>(i);
}

// VRAM free on the NVIDIA (largest) GPU, from Windows' counters: no NVML, so a
// sleeping GPU stays asleep. Our own loaded model counts as free space.
double freeVram() {
    const sys::StaticInfo& info = g->sampler.info();
    if (info.gpus.empty()) return 0;
    double total = static_cast<double>(info.gpus[0].memTotal);  // sorted by memory, largest first
    double used = g->snap.gpus.empty() ? 0.0 : static_cast<double>(g->snap.gpus[0].memUsed);
    llm::State st = g->engine.state();
    if (st == llm::State::Ready || st == llm::State::Starting) used -= g->measured > 0 ? g->measured : g->predicted;
    return std::max(0.0, total - std::max(0.0, used));
}
double freeRam() { return static_cast<double>(g->snap.memTotal - std::min(g->snap.memTotal, g->snap.memUsed)); }

gguf::Fit fitFor(const gguf::Info& info, double bytes, int context) {
    return gguf::estimate(info, bytes, context, freeVram(), freeRam());
}

Color verdictColor(gguf::Fit::Verdict v) {
    switch (v) {
    case gguf::Fit::Fits: return kGreen;
    case gguf::Fit::Tight: return T().warning;
    case gguf::Fit::Partial: return kOrange;
    case gguf::Fit::CpuOnly: return kPurple;
    case gguf::Fit::TooBig: break;
    }
    return T().danger;
}

std::string gb(double bytes) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    return b;
}

// Settings that make the selected model fit: all layers and the longest
// offered context that fits, else as many layers as fit at 4K.
void autoSettings() {
    if (g->selected < 0) return;
    const ModelFile& m = g->models[static_cast<size_t>(g->selected)];
    if (!m.info.ok) return;
    gguf::Fit f = fitFor(m.info, m.bytes, 4096);
    g->gpuLayers = 99;
    g->context = 1;
    for (int i = kNumContexts - 1; i >= 0; --i)
        if (kContexts[i] <= f.maxContext) {
            g->context = i;
            break;
        }
    if (f.maxContext < 4096) g->gpuLayers = f.verdict == gguf::Fit::Partial ? f.gpuLayers : (f.verdict == gguf::Fit::CpuOnly ? 0 : 99);
    g->expertsOnCpu = f.expertsOnCpu;
    if (f.expertsOnCpu) g->gpuLayers = 99;
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void loadModel() {
    if (g->serverExe.empty() || g->selected < 0) return;
    llm::ServerConfig cfg;
    cfg.serverExe = g->serverExe;
    cfg.model = g->models[static_cast<size_t>(g->selected)].path;
    cfg.logFile = g->root + L"\\runtime\\server.log";
    cfg.gpuLayers = g->gpuLayers;
    cfg.context = kContexts[g->context];
    cfg.port = g->apiFixed ? kApiPort : 0;
    const ModelFile& m = g->models[static_cast<size_t>(g->selected)];
    g->loadedName = m.name;
    cfg.expertsOnCpu = g->expertsOnCpu && m.info.experts > 0;
    cfg.safeVulkan = g->safeVulkan;
    g->predicted = m.info.ok && cfg.gpuLayers > 0
                       ? gguf::gpuBytesFor(m.info, m.bytes, cfg.context, cfg.gpuLayers, cfg.expertsOnCpu) : 0;
    g->measured = 0;
    g->vramBefore = -1;
    // The GPU is about to be used anyway, so reading it now (NVML) costs nothing.
    if (cfg.gpuLayers > 0 && nvgpu::available()) {
        nvgpu::Reading r = nvgpu::read(0);
        if (r.ok) g->vramBefore = static_cast<double>(r.memUsed);
    }
    g->warmA = false;
    g->loadedContext = cfg.context;
    g->engine.start(cfg);
}

// Free VRAM right now, everything loaded counted as used.
double freeVramRaw() {
    const sys::StaticInfo& info = g->sampler.info();
    if (info.gpus.empty()) return 0;
    double used = g->snap.gpus.empty() ? 0.0 : static_cast<double>(g->snap.gpus[0].memUsed);
    return std::max(0.0, static_cast<double>(info.gpus[0].memTotal) - used);
}

void loadModelB() {
    if (g->serverExe.empty() || g->selB < 0 || g->selB >= static_cast<int>(g->models.size())) return;
    const ModelFile& m = g->models[static_cast<size_t>(g->selB)];
    llm::ServerConfig cfg;
    cfg.serverExe = g->serverExe;
    cfg.model = m.path;
    cfg.logFile = g->root + L"\\runtime\\server_b.log";
    cfg.context = kContexts[g->context];
    cfg.gpuLayers = 99;
    if (m.info.ok) {  // whatever fits next to model A
        gguf::Fit f = gguf::estimate(m.info, m.bytes, cfg.context, freeVramRaw(), freeRam());
        if (f.verdict == gguf::Fit::Partial) cfg.gpuLayers = f.gpuLayers;
        else if (f.verdict == gguf::Fit::CpuOnly || f.verdict == gguf::Fit::TooBig) cfg.gpuLayers = 0;
        cfg.expertsOnCpu = f.expertsOnCpu;
    }
    cfg.safeVulkan = g->safeVulkan;
    g->layersB = cfg.gpuLayers;
    g->loadedB = m.name;
    g->warmB = false;
    g->engineB.start(cfg);
}

// A model's first answer after loading is slow (GPU kernels get set up), so
// each model answers a tiny prompt once, untimed, before the real run.
bool warmUp(llm::Engine& e) { return e.generate({llm::Message{"user", "Hi"}}, 0.7f, 8); }

// Starts the next step of a compare run after `done` finished (0 = start).
void nextCompareStep(int done) {
    if (done == 5) g->warmA = true;
    if (done == 6) g->warmB = true;
    if (g->cmpCancel) {
        g->cmpStage = 0;
        return;
    }
    if (done == 0 && !g->warmA && warmUp(g->engine)) {
        g->cmpStage = 5;
    } else if ((done == 0 || done == 5) && !g->warmB && g->engineB.state() == llm::State::Ready && warmUp(g->engineB)) {
        g->cmpStage = 6;
    } else if (done == 0 || done == 5 || done == 6) {
        g->streamToCompare = true;
        if (g->engine.generate({llm::Message{"user", g->cmpPrompt}})) g->cmpStage = 1;
        else {
            g->streamToCompare = false;
            g->cmpStage = 0;
        }
    } else if (done == 1 && g->engineB.state() == llm::State::Ready &&
               g->engineB.generate({llm::Message{"user", g->cmpPrompt}})) {
        g->cmpStage = 2;
    } else {
        g->cmpStage = 0;
    }
}

void runCompare() {
    g->cmpA = {};
    g->cmpB = {};
    g->cmpCancel = false;
    g->cmpNameA = g->loadedName;
    g->cmpNameB = g->loadedB;
    nextCompareStep(0);
}

std::wstring chatsDir() { return g->root + L"\\chats"; }

std::string fontsJson() {
    const FontPrefs& f = g->fonts;
    auto str = [](const char* k, const std::string& v) { return "\",\"" + std::string(k) + "\":\"" + llm::jsonEscape(v); };
    auto num = [](const char* k, float v) {
        char b[64];
        std::snprintf(b, sizeof b, "\",\"%s\":\"%.3f", k, v);  // numbers as strings keep the quoting simple here
        return std::string(b);
    };
    return str("fontUi", f.ui) + str("fontUiStyle", f.uiStyle) + str("fontHead", f.head) + str("fontHeadStyle", f.headStyle) +
           str("fontText", f.text) + str("fontMono", f.mono) + num("uiSize", f.uiSize) + num("textSize", f.textSize) +
           num("codeScale", f.codeScale) + num("lineSpacing", f.lineSpacing);
}

// The chosen families -> font files, loaded (between frames).
const ui::FontFamily* findFamily(const std::string& name) {
    for (const ui::FontFamily& f : g->families)
        if (f.name == name) return &f;
    return nullptr;
}

void applyFonts() {
    const FontPrefs& p = g->fonts;
    auto pick = [](const std::string& family, std::vector<std::string> styles) {
        const ui::FontFamily* f = findFamily(family);
        return f ? f->path(styles) : std::string();
    };
    ui::FontFiles files;
    files.body = pick(p.ui, {p.uiStyle});
    files.heading = pick(p.head, {p.headStyle});
    files.text = pick(p.text, {"Regular", "Book", "Normal"});
    files.textBold = pick(p.text, {"Semibold", "SemiBold", "Bold"});
    files.textItalic = pick(p.text, {"Italic", "Oblique"});
    files.textBoldItalic = pick(p.text, {"Semibold Italic", "SemiBold Italic", "Bold Italic", "Bold Oblique", "Italic"});
    files.mono = pick(p.mono, {"Regular"});
    ui::LoadWindowsFonts(files);
}

neo::TextStyle chatStyle() {
    neo::TextStyle s;
    s.size = std::round(g->fonts.textSize * g->dpi);
    s.lineSpacing = g->fonts.lineSpacing;
    s.codeScale = g->fonts.codeScale;
    return s;
}

// An unfinished download, so it can be resumed after a restart.
std::string dlJson() {
    hf::Downloader::Progress pr = g->downloader.progress();
    bool keep = !g->dlDismissed && !pr.finished && !g->dlRepo.empty();
    std::string parts;
    for (const std::string& p : g->dlFile.parts) parts += (parts.empty() ? "" : "|") + p;
    return "\",\"dlRepo\":\"" + llm::jsonEscape(keep ? g->dlRepo : "") + "\",\"dlParts\":\"" + llm::jsonEscape(keep ? parts : "") +
           "\",\"dlSize\":\"" + (keep ? std::to_string(static_cast<long long>(g->dlFile.size)) : "0");
}

void restoreDownload(const std::string& s) {
    std::string repo, parts, size;
    if (!llm::jsonString(s, "dlRepo", repo) || repo.empty() || !llm::jsonString(s, "dlParts", parts)) return;
    llm::jsonString(s, "dlSize", size);
    hf::ModelFile f;
    for (size_t at = 0; at <= parts.size();) {
        size_t bar = parts.find('|', at);
        if (bar == std::string::npos) bar = parts.size();
        if (bar > at) f.parts.push_back(parts.substr(at, bar - at));
        at = bar + 1;
    }
    if (f.parts.empty()) return;
    f.path = f.parts[0];
    f.size = std::atof(size.c_str());
    double done = 0;
    bool allThere = true;
    for (const std::string& p : f.parts)
        allThere = allThere && exists(g->root + L"\\models\\" + widen(p.substr(p.find_last_of('/') + 1)));
    if (allThere) return;  // it finished after all
    for (const std::string& p : f.parts) {  // finished parts, plus the one in progress
        std::wstring path = g->root + L"\\models\\" + widen(p.substr(p.find_last_of('/') + 1));
        WIN32_FILE_ATTRIBUTE_DATA a;
        for (const std::wstring& candidate : {path, path + L".part"})
            if (::GetFileAttributesExW(candidate.c_str(), GetFileExInfoStandard, &a))
                done += static_cast<double>((static_cast<unsigned long long>(a.nFileSizeHigh) << 32) | a.nFileSizeLow);
    }
    if (done <= 0) return;  // nothing on disk any more
    g->dlRepo = repo;
    g->dlFile = f;
    g->dlDismissed = false;
    g->downloader.showPaused(repo, f, done);
}

// Settings: settings.json next to chats\ and models\, written whenever one changes.
std::string settingsJson() {
    auto name = [](int i) { return i >= 0 && i < static_cast<int>(g->models.size()) ? g->models[static_cast<size_t>(i)].name : std::string(); };
    return "{\"dark\":" + std::to_string(g->dark ? 1 : 0) + ",\"gpuLayers\":" + std::to_string(g->gpuLayers) + ",\"cpuMoe\":" + std::to_string(g->expertsOnCpu ? 1 : 0) + ",\"safeVulkan\":" + std::to_string(g->safeVulkan ? 1 : 0) +
           ",\"context\":" + std::to_string(kContexts[g->context]) + ",\"apiFixed\":" + std::to_string(g->apiFixed ? 1 : 0) +
           ",\"temperature\":" + std::to_string(g->temperature) + ",\"system\":\"" + llm::jsonEscape(g->systemPrompt) +
           dlJson() + fontsJson() + "\",\"model\":\"" + llm::jsonEscape(name(g->selected)) + "\",\"modelB\":\"" + llm::jsonEscape(name(g->selB)) + "\"}\n";
}

void loadSettings() {
    FILE* f = _wfopen((g->root + L"\\settings.json").c_str(), L"rb");
    if (!f) return;
    char buf[16384];
    std::string s(buf, std::fread(buf, 1, sizeof buf, f));
    std::fclose(f);
    double v = 0;
    std::string name;
    if (llm::jsonNumber(s, "dark", v)) g->dark = v != 0;
    if (llm::jsonNumber(s, "gpuLayers", v)) g->gpuLayers = std::clamp(static_cast<int>(v), 0, 99);
    if (llm::jsonNumber(s, "cpuMoe", v)) g->expertsOnCpu = v != 0;
    if (llm::jsonNumber(s, "safeVulkan", v)) g->safeVulkan = v != 0;
    if (llm::jsonNumber(s, "context", v))
        for (int i = 0; i < kNumContexts; ++i)
            if (kContexts[i] == static_cast<int>(v)) g->context = i;
    if (llm::jsonNumber(s, "apiFixed", v)) g->apiFixed = v != 0;
    restoreDownload(s);
    FontPrefs& fp = g->fonts;
    std::string fs;
    if (llm::jsonString(s, "fontUi", fs) && !fs.empty()) fp.ui = fs;
    if (llm::jsonString(s, "fontUiStyle", fs) && !fs.empty()) fp.uiStyle = fs;
    if (llm::jsonString(s, "fontHead", fs) && !fs.empty()) fp.head = fs;
    if (llm::jsonString(s, "fontHeadStyle", fs) && !fs.empty()) fp.headStyle = fs;
    if (llm::jsonString(s, "fontText", fs) && !fs.empty()) fp.text = fs;
    if (llm::jsonString(s, "fontMono", fs) && !fs.empty()) fp.mono = fs;
    auto num = [&](const char* key, float& out, float lo, float hi) {  // stored as strings, see fontsJson
        std::string n;
        if (llm::jsonString(s, key, n) && !n.empty()) out = std::clamp(static_cast<float>(std::atof(n.c_str())), lo, hi);
    };
    num("uiSize", fp.uiSize, 12.0f, 22.0f);
    num("textSize", fp.textSize, 12.0f, 28.0f);
    num("codeScale", fp.codeScale, 0.6f, 1.4f);
    num("lineSpacing", fp.lineSpacing, 1.0f, 2.2f);
    if (llm::jsonNumber(s, "temperature", v)) g->temperature = std::clamp(static_cast<float>(v), 0.0f, 2.0f);
    if (llm::jsonString(s, "system", name)) std::snprintf(g->systemPrompt, sizeof g->systemPrompt, "%s", name.c_str());
    for (size_t i = 0; i < g->models.size(); ++i) {
        if (llm::jsonString(s, "model", name) && g->models[i].name == name) g->selected = static_cast<int>(i);
        if (llm::jsonString(s, "modelB", name) && g->models[i].name == name) g->selB = static_cast<int>(i);
    }
    g->savedSettings = settingsJson();
}

void saveSettingsIfChanged() {
    std::string s = settingsJson();
    if (s == g->savedSettings) return;
    std::wstring path = g->root + L"\\settings.json";
    if (FILE* f = _wfopen((path + L".tmp").c_str(), L"wb")) {
        bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
        ok = std::fclose(f) == 0 && ok;
        if (ok && ::MoveFileExW((path + L".tmp").c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) g->savedSettings = s;
    }
}
void refreshHistory() { g->history = chats::list(chatsDir()); }

void saveChat() {
    if (g->chat.empty()) return;
    g->cur.turns = g->chat;
    if (g->cur.title.empty()) g->cur.title = chats::makeTitle(g->chat.front().msg.content);
    if (g->cur.model.empty()) g->cur.model = g->loadedName;
    chats::save(chatsDir(), g->cur);
    g->cur.turns.clear();
    refreshHistory();
}

void newChat() {
    g->chat.clear();
    g->cur = {};
    g->focusInput = true;
}

void openChat(const std::wstring& file) {
    chats::Chat c;
    if (!chats::load(file, c)) return;
    g->chat = std::move(c.turns);
    c.turns.clear();
    g->cur = std::move(c);
    g->scrollDown = true;
    g->focusInput = true;
}

// To the Recycle Bin, so a deleted chat can be restored.
void deleteChat(const std::wstring& file) {
    std::wstring from = file + L'\0';  // list ends with two NULs
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    ::SHFileOperationW(&op);
    if (file == g->cur.file) newChat();
    refreshHistory();
}

// Moves streamed text to where it belongs (chat or compare), whatever view is
// showing, and runs the compare sequence: A answers, then B.
void pumpStreams() {
    bool busyA = g->engine.busy(), busyB = g->engineB.busy();  // before taking text: none is lost at the end
    std::string a = g->engine.takeText(), b = g->engineB.takeText();
    if (g->streamToCompare) {
        g->cmpA.text += a;
        g->cmpA.stats = g->engine.stats();
    } else if (g->chatStreaming && !g->chat.empty()) {
        g->chat.back().msg.content += a;
        g->chat.back().stats = g->engine.stats();
        if (!a.empty()) g->chatGotText = true;
        if (!busyA) {
            g->chatStreaming = false;
            g->warmA = true;
            saveChat();
        }
    }
    if (g->cmpStage == 2) {  // warm-up text (stages 5, 6) is dropped
        g->cmpB.text += b;
        g->cmpB.stats = g->engineB.stats();
    }
    int s = g->cmpStage;
    if ((s == 1 || s == 5) && !busyA) {
        g->streamToCompare = false;
        nextCompareStep(s);
    } else if ((s == 2 || s == 6) && !busyB) {
        nextCompareStep(s);
    }
}

// Sends the chat so far (system prompt first) and starts streaming a reply.
bool startReply() {
    std::vector<llm::Message> history;
    if (g->systemPrompt[0]) history.push_back({"system", g->systemPrompt});
    for (const ChatLine& c : g->chat) history.push_back(c.msg);
    if (!g->engine.generate(history, g->temperature)) return false;
    g->chat.push_back({{"assistant", ""}, {}});
    g->chatStreaming = true;
    g->scrollDown = true;
    return true;
}

void send() {
    std::string text = g->input;
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty() || g->engine.busy() || g->engine.state() != llm::State::Ready) return;
    g->chat.push_back({{"user", text}, {}});
    saveChat();
    if (startReply()) g->input.clear();
    g->focusInput = true;
}

// Asks the model again for the last reply.
void regenerate() {
    if (g->chatStreaming || g->engine.busy() || g->chat.size() < 2 || g->chat.back().msg.role != "assistant") return;
    g->chat.pop_back();
    startReply();
}

// Takes the last message back into the input box (its reply goes too), to fix and resend.
void editLast() {
    if (g->chatStreaming || g->engine.busy()) return;
    for (size_t i = g->chat.size(); i-- > 0;) {
        if (g->chat[i].msg.role != "user") continue;
        g->input = g->chat[i].msg.content;
        g->chat.resize(i);
        if (g->chat.empty()) newChat();
        else saveChat();
        g->focusInput = true;
        return;
    }
}

// ---------------------------------------------------------------------------
// UI pieces
// ---------------------------------------------------------------------------

const char* stateText(llm::State s) {
    switch (s) {
    case llm::State::Starting: return "LOADING";
    case llm::State::Ready: return "READY";
    case llm::State::Failed: return "FAILED";
    case llm::State::Stopped: break;
    }
    return "NO MODEL";
}

Color stateColor(llm::State s) {
    switch (s) {
    case llm::State::Starting: return T().warning;
    case llm::State::Ready: return kGreen;
    case llm::State::Failed: return T().danger;
    case llm::State::Stopped: break;
    }
    return T().surface;
}

// The app logo, same 64-unit geometry as tools/make_logos.ps1 (and the .ico):
// a pink tile with a speech bubble holding three dots.
void drawLogo(ui::ImGuiPainter& p, float x, float y, float size) {
    const neo::Theme& t = T();
    float s = size / 64.0f;
    auto grid = [&](float gx, float gy, float gw, float gh) { return neo::snap(Rect{x + gx * s, y + gy * s, gw * s, gh * s}); };
    auto block = [&](Rect r, Color fill, float border, float shadowUnits) {
        if (shadowUnits > 0.0f) p.fillRect(neo::snap(r.offset(shadowUnits * s, shadowUnits * s)), t.shadow, 0.0f);
        p.fillRect(r, t.border, 0.0f);
        p.fillRect(r.inset(std::max(1.0f, std::round(border * s))), fill, 0.0f);
    };
    block(grid(2, 2, 54, 54), kPink, 4, 6);
    block(grid(9, 11, 40, 26), Color::hex(0xFFFFFF), 3, 0);
    p.fillRect(grid(13, 37, 9, 4), t.border, 0.0f);
    p.fillRect(grid(13, 41, 5, 4), t.border, 0.0f);
    for (float dx : {16.0f, 26.0f, 36.0f}) p.fillRect(grid(dx, 21, 6, 6), Color::hex(0x000000), 0.0f);  // on white: always black
}

// A searchable list of installed font families. Returns true when changed.
bool familyCombo(const char* id, std::string& family, std::string* style) {
    bool changed = false;
    ImGui::SetNextItemWidth(style ? ImGui::GetContentRegionAvail().x * 0.62f : ImGui::GetContentRegionAvail().x - shadow());
    if (ImGui::BeginCombo(id, family.c_str(), ImGuiComboFlags_HeightLarge)) {
        bool opened = ImGui::IsWindowAppearing();
        if (opened) {
            g->fontFilter[0] = 0;
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - shadow());
        bool typed = ImGui::InputTextWithHint("##filter", "Search fonts", g->fontFilter, sizeof g->fontFilter);
        std::string want = g->fontFilter;
        for (char& ch : want) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        auto matches = [&](const ui::FontFamily& f) {
            std::string low = f.name;
            for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return want.empty() || low.find(want) != std::string::npos;
        };
        int shown = 0;
        for (const ui::FontFamily& f : g->families) shown += matches(f) ? 1 : 0;
        float rows = std::max(1, shown) * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y;
        ImGui::BeginChild("##families", ImVec2(0, std::min(S(380), rows)));
        if (typed) ImGui::SetScrollY(0);
        if (shown == 0) ImGui::TextDisabled("No font matches");
        bool picked = false;
        for (const ui::FontFamily& f : g->families) {
            if (!matches(f)) continue;
            bool sel = f.name == family;
            if (ImGui::Selectable(f.name.c_str(), sel)) {
                family = f.name;
                if (style) {  // keep the style if the new family has it
                    bool has = std::find(f.styles.begin(), f.styles.end(), *style) != f.styles.end();
                    if (!has) *style = std::find(f.styles.begin(), f.styles.end(), "Bold") != f.styles.end() ? "Bold" : f.styles.front();
                }
                changed = picked = true;
            }
            if (sel && opened) ImGui::SetScrollHereY(0.3f);
        }
        ImGui::EndChild();
        if (picked) ImGui::CloseCurrentPopup();  // the list is in a child, so close the combo from here
        ImGui::EndCombo();
    }
    if (style) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - shadow());
        const ui::FontFamily* f = findFamily(family);
        std::string sid = std::string(id) + "style";
        if (ImGui::BeginCombo(sid.c_str(), style->c_str())) {
            if (f)
                for (const std::string& s : f->styles)
                    if (ImGui::Selectable(s.c_str(), s == *style)) {
                        *style = s;
                        changed = true;
                    }
            ImGui::EndCombo();
        }
    }
    return changed;
}

void fontsDialog() {
    const neo::Theme& t = T();
    if (g->openFonts) {
        ImGui::OpenPopup("FONTS");
        g->openFonts = false;
    }
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(S(1180), vp->WorkSize.x - S(40)), std::min(S(760), vp->WorkSize.y - S(40))));
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("FONTS", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) return;
    FontPrefs& f = g->fonts;
    float avail = ImGui::GetContentRegionAvail().x, leftW = std::round(avail * 0.44f);
    float bottom = t.controlHeight + T().hoverLift + shadow() + t.spacing;
    ImGui::BeginChild("##fontctl", ImVec2(leftW, -bottom));
    auto section = [&](const char* name) {
        ImGui::Dummy(ImVec2(0, S(6)));
        ImGui::TextDisabled("%s", name);
    };
    auto slider = [&](const char* id, float* v, float lo, float hi, const char* fmt) {
        char label[64];
        std::snprintf(label, sizeof label, fmt, *v);
        ImGui::TextUnformatted(label);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - shadow());
        return ui::SliderFloat(id, v, lo, hi, "");
    };
    section("INTERFACE  (buttons, labels, lists)");
    if (familyCombo("##ui", f.ui, &f.uiStyle)) g->fontsDirty = true;
    if (slider("##uisize", &f.uiSize, 12, 22, "Size  %.0f")) {
        f.uiSize = std::round(f.uiSize);
        applyTheme();
    }
    section("HEADINGS  (card titles, big numbers)");
    if (familyCombo("##head", f.head, &f.headStyle)) g->fontsDirty = true;
    section("CHAT TEXT  (bold and italic come from the same family)");
    if (familyCombo("##text", f.text, nullptr)) g->fontsDirty = true;
    if (slider("##textsize", &f.textSize, 12, 28, "Size  %.0f")) f.textSize = std::round(f.textSize);
    slider("##spacing", &f.lineSpacing, 1.0f, 2.2f, "Line spacing  %.2f");
    section("CODE");
    if (familyCombo("##mono", f.mono, nullptr)) g->fontsDirty = true;
    float pct = f.codeScale * 100;
    if (slider("##code", &pct, 60, 140, "Size  %.0f%% of chat text")) f.codeScale = std::round(pct) / 100;
    ImGui::Dummy(ImVec2(0, S(6)));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%d installed font families. Emoji, symbols and Chinese, Japanese and Korean text always fall back to Windows fonts.",
                        static_cast<int>(g->families.size()));
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::SameLine(0, S(18));
    ImGui::BeginChild("##fontpreview", ImVec2(0, -bottom), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("PREVIEW");
    static const std::string sample =
        "## A heading\n"
        "Text with **bold**, *italic*, ***both*** and `inline code`. A [link](https://example.com) too.\n\n"
        "1. First point\n2. Second point, long enough that it wraps onto another line so you can judge the spacing\n\n"
        "> A quoted line\n\n"
        "```cpp\nint main() {\n    return 0;  // code\n}\n```\n"
        "| Size | Fits |\n|---|---|\n| 7B | yes |\n\n"
        "Emoji and other scripts: 😀 ✓ 你好 こんにちは 안녕하세요";
    ui::Markdown("##fontsample", sample, ImGui::GetContentRegionAvail().x - S(8), chatStyle());
    ImGui::EndChild();
    float bw = (avail - 2 * t.spacing - 3 * (T().hoverLift + shadow())) / 3;
    if (ui::Button("RESET TO DEFAULT", t.surface, ImVec2(bw, 0))) {
        g->fonts = FontPrefs();
        g->fontsDirty = true;
        applyTheme();
    }
    ImGui::SameLine();
    ImGui::Dummy(ImVec2(bw, 0));
    ImGui::SameLine();
    if (ui::Button("DONE##fonts", t.primary, ImVec2(bw, 0)) || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive()))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void header(float width) {
    const neo::Theme& t = T();
    ui::BeginCard(nullptr, width);
    {
        ui::ImGuiPainter p;
        float ls = S(40);
        ImVec2 c = ImGui::GetCursorScreenPos();
        drawLogo(p, c.x, c.y - S(2), ls);
        ImGui::Dummy(ImVec2(ls, ls - S(6)));
        ImGui::SameLine(0, S(14));
    }
    ui::Heading("BRUTE//LLM", kPink);
    ImGui::SameLine(0, S(18));
    llm::State st = g->engine.state();
    ui::Badge(stateText(st), stateColor(st));
    if (!g->loadedName.empty() && st != llm::State::Stopped) {
        ImGui::SameLine();
        ui::Badge(g->loadedName.c_str(), t.surface);
    }
    if (g->gpu.ok) {
        ImGui::SameLine();
        ui::Badge(g->gpu.name.c_str(), kBlue);
    }
    // Widths follow the text, so bigger interface sizes still fit.
    ui::ImGuiPainter hp;
    float toggleW = neo::toggleSize(hp, t, "DARK").x + S(12);
    float tabW = std::max(S(170), ImGui::CalcTextSize("FIND MODELS").x + 2 * t.paddingX + S(16));
    float fontsW = std::max(S(96), ImGui::CalcTextSize("FONTS").x + 2 * t.paddingX + S(16));
    float lift = T().hoverLift + shadow();
    ImGui::SameLine(cardContentW(width) - toggleW - 3 * (tabW + lift + t.spacing) - (fontsW + lift + t.spacing) - S(16) + T().paddingX);
    if (ui::Button("CHAT##tab", g->view == 0 ? t.primary : t.surface, ImVec2(tabW, 0)) && g->view != 0) {
        g->view = 0;
        g->focusInput = true;
    }
    ImGui::SameLine();
    if (ui::Button("COMPARE##tab", g->view == 2 ? t.primary : t.surface, ImVec2(tabW, 0)) && g->view != 2) g->view = 2;
    ImGui::SameLine();
    if (ui::Button("FIND MODELS##tab", g->view == 1 ? t.primary : t.surface, ImVec2(tabW, 0)) && g->view != 1) {
        g->view = 1;
        g->focusInput = true;
    }
    ImGui::SameLine();
    if (ui::Button("FONTS", g->openFonts ? t.primary : t.surface, ImVec2(fontsW, 0))) g->openFonts = true;
    ImGui::SameLine(0, S(16) + t.spacing);
    if (ui::Toggle("DARK", &g->dark, kBlue)) applyTheme();
    fontsDialog();
    ui::EndCard();
}

// First run: no llama.cpp yet. Looks up its latest Windows build for this GPU,
// shows the size, and downloads it into runtime\ on the user's click.
void runtimeSetup(float cw) {
    const neo::Theme& t = T();
    rt::Installer::Status s = g->installer.status();
    if (s.stage == rt::Installer::Stage::Idle) {
        std::vector<std::string> names;
        for (const sys::GpuInfo& gi : g->sampler.info().gpus) names.push_back(gi.name);
        g->installer.check(rt::detect(names, nvgpu::cudaDriverVersion()));
        s = g->installer.status();
    }
    if (s.stage == rt::Installer::Stage::Done) {
        findRuntime();
        if (!g->serverExe.empty()) return;
    }
    float bw = cw - T().hoverLift - shadow();
    ImGui::PushTextWrapPos(ImGui::GetCursorScreenPos().x + cw);
    ui::Badge("SETUP", T().warning);
    ImGui::SameLine();
    ImGui::TextUnformatted("Models run on llama.cpp, which isn't here yet.");
    using St = rt::Installer::Stage;
    if (s.stage == St::Checking) {
        ImGui::TextDisabled("Looking up its latest build...");
    } else if (s.stage == St::Found) {
        std::string size = sys::formatBytes(s.total);
        ImGui::TextDisabled("Latest: %s, %s build for this PC. %s from github.com/ggml-org/llama.cpp into runtime\\.",
                            s.tag.c_str(), rt::flavorName(s.flavor), size.c_str());
        std::string label = "DOWNLOAD RUNTIME  (" + size + ")";
        if (ui::Button(label.c_str(), kGreen, ImVec2(bw, 0))) g->installer.install(g->root + L"\\runtime");
    } else if (s.stage == St::Downloading) {
        char line[160];
        std::snprintf(line, sizeof line, "%s / %s   %.1f MB/s", sys::formatBytes(s.done).c_str(),
                      sys::formatBytes(s.total).c_str(), s.bytesPerSec / 1e6);
        ui::ProgressBar(s.total > 0 ? static_cast<float>(s.done / s.total) : 0.0f, line, bw);
        if (ui::Button("CANCEL##rt", t.danger, ImVec2(bw, 0))) g->installer.cancel();
    } else if (s.stage == St::Unpacking) {
        ImGui::TextDisabled("Unpacking...");
    } else if (s.stage == St::Failed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToImVec4(t.danger.darken(g->dark ? 0.0f : 0.3f)));
        ImGui::TextWrapped("%s", s.error.c_str());
        ImGui::PopStyleColor();
        if (ui::Button("RETRY##rt", kGreen, ImVec2(bw, 0))) {
            if (s.assets.empty()) g->installer.reset();  // look it up again
            else g->installer.install(g->root + L"\\runtime");
        }
        ImGui::TextDisabled("Or unpack llama.cpp's Windows build into runtime\\ yourself.");
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, S(4)));
}

// Deletes a folder and everything in it, for good (our own runtime files).
bool deleteTree(const std::wstring& dir) {
    if (!exists(dir)) return true;
    std::wstring from = dir + L'\0';
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    return ::SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

// The folder a path really is: Scoop links runtime\ to its "persist" folder,
// and the update swap must rename that one, not the link.
std::wstring realPath(const std::wstring& dir) {
    HANDLE h = ::CreateFileW(dir.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return dir;
    wchar_t buf[1024];
    DWORD n = ::GetFinalPathNameByHandleW(h, buf, 1024, FILE_NAME_NORMALIZED);
    ::CloseHandle(h);
    if (n == 0 || n >= 1024) return dir;
    std::wstring p(buf, n);
    if (p.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + p.substr(8);
    if (p.rfind(L"\\\\?\\", 0) == 0) return p.substr(4);
    return p;
}

// llama.cpp updates: looked up once per start. The new build unpacks into
// runtime_new\ next to the working one, and swaps in once no model is loaded.
void runtimeUpdate(float cw) {
    using St = rt::Installer::Stage;
    const neo::Theme& t = T();
    if (!g->updateChecked) {
        g->updateChecked = true;
        std::vector<std::string> names;
        for (const sys::GpuInfo& gi : g->sampler.info().gpus) names.push_back(gi.name);
        g->installer.check(rt::detect(names, nvgpu::cudaDriverVersion()));
    }
    rt::Installer::Status s = g->installer.status();
    if (g->updateDismissed && !g->updating) return;
    if (s.stage == St::Checking || s.stage == St::Idle) return;
    if (!g->updating && (s.stage != St::Found || s.tag == g->runtimeTag)) return;  // up to date, or offline
    float bw = cw - T().hoverLift - shadow();
    std::wstring live = realPath(g->root + L"\\runtime");  // the swap happens next to the real folder
    std::wstring fresh = live + L"_new";
    auto off = [](llm::State x) { return x == llm::State::Stopped || x == llm::State::Failed; };
    bool engineOff = off(g->engine.state()) && off(g->engineB.state());
    ImGui::PushTextWrapPos(ImGui::GetCursorScreenPos().x + cw);
    ui::Badge("UPDATE", kBlue);
    ImGui::SameLine();
    if (s.stage == St::Found) {
        std::string size = sys::formatBytes(s.total);
        ImGui::Text("llama.cpp %s is out (you have %s).", s.tag.c_str(), g->runtimeTag.empty() ? "an unknown build" : g->runtimeTag.c_str());
        float half = (bw - t.spacing - T().hoverLift - shadow()) / 2;
        std::string label = "UPDATE  (" + size + ")##rtu";
        if (ui::Button(label.c_str(), kGreen, ImVec2(half, 0))) {
            deleteTree(fresh);
            g->updating = true;
            g->updateError.clear();
            g->installer.install(fresh);
        }
        ImGui::SameLine();
        if (ui::Button("LATER##rtu", t.surface, ImVec2(half, 0))) g->updateDismissed = true;
    } else if (s.stage == St::Downloading) {
        char line[160];
        std::snprintf(line, sizeof line, "%s %s / %s", s.tag.c_str(), sys::formatBytes(s.done).c_str(), sys::formatBytes(s.total).c_str());
        ImGui::TextUnformatted("Downloading the new llama.cpp...");
        ui::ProgressBar(s.total > 0 ? static_cast<float>(s.done / s.total) : 0.0f, line, bw);
        if (ui::Button("CANCEL##rtu", t.danger, ImVec2(bw, 0))) {
            g->installer.cancel();
            deleteTree(fresh);
            g->updating = false;
            g->updateDismissed = true;
        }
    } else if (s.stage == St::Unpacking) {
        ImGui::TextUnformatted("Unpacking the new llama.cpp...");
    } else if (s.stage == St::Done) {
        if (!engineOff) {
            ImGui::TextUnformatted("Ready: unload the model to switch to the new llama.cpp.");
        } else {
            // Swap: runtime -> runtime_old, runtime_new -> runtime, then delete the old one.
            std::wstring old = live + L"_old";
            deleteTree(old);
            bool ok = ::MoveFileExW(live.c_str(), old.c_str(), 0) != 0;
            if (ok && !::MoveFileExW(fresh.c_str(), live.c_str(), 0)) {
                ::MoveFileExW(old.c_str(), live.c_str(), 0);  // put the working one back
                ok = false;
            }
            if (ok) deleteTree(old);
            g->updating = false;
            g->updateDismissed = true;
            g->updateError = ok ? "" : "Could not swap in the new llama.cpp (a file is in use). It's in runtime_new\\.";
            findRuntime();
        }
    } else if (s.stage == St::Failed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToImVec4(t.danger.darken(g->dark ? 0.0f : 0.3f)));
        ImGui::TextWrapped("Update failed: %s", s.error.c_str());
        ImGui::PopStyleColor();
        if (ui::Button("OK##rtu", t.surface, ImVec2(bw, 0))) {
            deleteTree(fresh);
            g->updating = false;
            g->updateDismissed = true;
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, S(4)));
}

// A model can be deleted unless one of the engines has it loaded.
bool canDelete(int i) {
    if (i < 0 || i >= static_cast<int>(g->models.size())) return false;
    auto busy = [](llm::State s) { return s == llm::State::Ready || s == llm::State::Starting; };
    const std::string& n = g->models[static_cast<size_t>(i)].name;
    if (busy(g->engine.state()) && g->loadedName == n) return false;
    if (busy(g->engineB.state()) && g->loadedB == n) return false;
    return true;
}

// The files of a model: one, or every part of a split model ("-00001-of-00003").
std::vector<std::wstring> modelFiles(const ModelFile& m) {
    std::string base;
    int part = 0, parts = 0;
    if (!hf::splitPart(m.name, part, parts, base)) return {m.path};
    // Swap the part number in the name, keeping its width: "x-00002-of-00003.gguf".
    size_t of = m.name.rfind("-of-"), dash = m.name.rfind('-', of - 1);
    int width = static_cast<int>(of - dash - 1);
    std::vector<std::wstring> out;
    std::wstring dir = m.path.substr(0, m.path.find_last_of(L'\\') + 1);
    for (int k = 1; k <= parts; ++k) {
        char num[16];
        std::snprintf(num, sizeof num, "%0*d", width, k);
        std::wstring f = dir + widen(m.name.substr(0, dash + 1) + num + m.name.substr(of));
        if (exists(f)) out.push_back(f);
    }
    return out.empty() ? std::vector<std::wstring>{m.path} : out;
}

// Moves a model to the Recycle Bin. Windows asks first if a file is too big
// for the bin and would be deleted for good (FOF_WANTNUKEWARNING).
void deleteModel(int i) {
    if (!canDelete(i)) return;
    std::wstring keepB = g->selB >= 0 && g->selB < static_cast<int>(g->models.size()) ? g->models[static_cast<size_t>(g->selB)].path : L"";
    std::wstring from;
    for (const std::wstring& f : modelFiles(g->models[static_cast<size_t>(i)])) from += f + L'\0';
    from += L'\0';
    SHFILEOPSTRUCTW op{};
    op.hwnd = ::GetActiveWindow();
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING;
    ::SHFileOperationW(&op);
    if (g->selected == i) g->selected = -1;
    scanModels();
    g->selB = -1;
    for (size_t k = 0; k < g->models.size(); ++k)
        if (g->models[k].path == keepB) g->selB = static_cast<int>(k);
}

void deleteDialog() {
    const neo::Theme& t = T();
    if (g->confirmDelete >= 0) {
        ImGui::OpenPopup("DELETE MODEL");
        g->deleteTarget = g->confirmDelete;
        g->confirmDelete = -1;
    }
    ImGui::SetNextWindowSize(ImVec2(S(560), 0));
    if (!ImGui::BeginPopupModal("DELETE MODEL", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    int i = g->deleteTarget;
    bool valid = i >= 0 && i < static_cast<int>(g->models.size());
    float inner = ImGui::GetContentRegionAvail().x;
    if (valid) {
        const ModelFile& m = g->models[static_cast<size_t>(i)];
        size_t n = modelFiles(m).size();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(m.name.c_str());
        ImGui::TextDisabled("%s%s will go to the Recycle Bin, so you can restore it from there.",
                            sys::formatBytes(m.bytes).c_str(), n > 1 ? (", all " + std::to_string(n) + " parts,").c_str() : "");
        ImGui::PopTextWrapPos();
    }
    float bw = (inner - t.spacing - T().hoverLift - shadow()) / 2;
    ui::BeginDisabled(!valid);
    if (ui::Button("DELETE##confirm", t.danger, ImVec2(bw, 0))) {
        deleteModel(i);
        ImGui::CloseCurrentPopup();
    }
    ui::EndDisabled();
    ImGui::SameLine();
    if (ui::Button("CANCEL##del", t.surface, ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void modelCard(float width, float height) {
    const neo::Theme& t = T();
    ui::BeginCard("MODEL", width, kOrange);
    float cw = cardContentW(width);
    ImVec2 at = ImGui::GetCursorScreenPos();
    llm::State st = g->engine.state();
    bool busyLoading = st == llm::State::Starting;
    bool loaded = st == llm::State::Ready || busyLoading;

    if (g->serverExe.empty()) runtimeSetup(cw);
    else runtimeUpdate(cw);
    if (!g->updateError.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorScreenPos().x + cw);
        ImGui::TextWrapped("%s", g->updateError.c_str());
        ImGui::PopTextWrapPos();
    }

    ui::BeginDisabled(loaded);
    ImGui::TextDisabled("GPU LAYERS  (99 = ALL ON GPU, 0 = CPU ONLY)");
    float autoW = S(70);
    ui::SliderInt("##ngl", &g->gpuLayers, 0, 99, "%d", cw - autoW - t.spacing - 2 * (T().hoverLift + shadow()));
    ImGui::SameLine();
    const ModelFile* sel = g->selected >= 0 ? &g->models[static_cast<size_t>(g->selected)] : nullptr;
    ui::BeginDisabled(!sel || !sel->info.ok);
    if (ui::Button("AUTO", kBlue, ImVec2(autoW, 0))) autoSettings();
    ui::EndDisabled();
    ImGui::TextDisabled("CONTEXT LENGTH");
    float ctxW = std::floor((cw - (kNumContexts - 1) * t.spacing) / kNumContexts) - T().hoverLift - shadow();
    for (int i = 0; i < kNumContexts; ++i) {
        if (i) ImGui::SameLine();
        char label[16];
        std::snprintf(label, sizeof label, "%s##ctx", kContextNames[i]);
        if (ui::Button(label, g->context == i ? t.primary : t.surface, ImVec2(ctxW, 0))) g->context = i;
    }
    ui::EndDisabled();
    if (sel && sel->info.experts > 0) {
        ui::BeginDisabled(loaded);
        ui::Toggle("MOE EXPERTS IN SYSTEM RAM##moe", &g->expertsOnCpu, kBlue);
        ui::EndDisabled();
    }
    // The fit at these settings, for the selected model.
    if (sel && sel->info.ok && !loaded) {
        gguf::Fit f = fitFor(sel->info, sel->bytes, kContexts[g->context]);
        ui::Badge(gguf::verdictText(f.verdict), verdictColor(f.verdict));
        ImGui::SameLine();
        ImGui::PushTextWrapPos(at.x + cw);
        if (f.verdict == gguf::Fit::Partial && f.expertsOnCpu)
            ImGui::TextWrapped("Fits with the MoE experts in system RAM (AUTO sets it). Needs %s of %s free",
                               gb(f.gpuBytes).c_str(), gb(freeVram()).c_str());
        else if (f.verdict == gguf::Fit::Partial)
            ImGui::TextWrapped("%d of %d layers fit on the GPU at this context (slower). Free: %s", f.gpuLayers,
                               sel->info.layers, gb(freeVram()).c_str());
        else if (f.verdict == gguf::Fit::Fits || f.verdict == gguf::Fit::Tight)
            ImGui::TextWrapped("Needs %s of %s free. Max context on GPU: %dK", gb(f.gpuBytes).c_str(),
                               gb(freeVram()).c_str(), f.maxContext / 1024);
        else
            ImGui::TextWrapped("Needs %s, only %s VRAM free", gb(f.gpuBytes).c_str(), gb(freeVram()).c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0, S(4)));

    if (loaded) {
        if (ui::Button(busyLoading ? "CANCEL##load" : "UNLOAD", t.danger, ImVec2(cw - shadow() - S(4), 0))) g->engine.stop();
    } else {
        ui::BeginDisabled(g->serverExe.empty() || g->selected < 0);
        if (ui::Button("LOAD MODEL", kGreen, ImVec2(cw - shadow() - S(4), 0))) loadModel();
        ui::EndDisabled();
    }
    ImGui::PushTextWrapPos(at.x + cw);
    if (busyLoading) ImGui::TextDisabled("Loading... %.0f s", g->engine.loadSeconds());
    else if (st == llm::State::Ready) {
        ImGui::TextDisabled("Loaded in %.1f s", g->engine.loadSeconds());
        if (g->measured > 0)
            ImGui::TextDisabled("VRAM  predicted %s, measured %s", gb(g->predicted).c_str(), gb(g->measured).c_str());
    }
    if (g->safeVulkan && st == llm::State::Ready)
        ImGui::TextDisabled("GPU driver workaround on (a newer driver may be faster)");
    else if (st == llm::State::Failed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToImVec4(t.danger.darken(g->dark ? 0.0f : 0.3f)));
        ImGui::TextWrapped("%s", g->engine.error().c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();

    ImGui::Dummy(ImVec2(0, S(4)));
    ImGui::TextDisabled("MODELS  (%d)", static_cast<int>(g->models.size()));
    float mbw = S(88);
    ImGui::SameLine(cw - 2 * mbw - t.spacing - S(8));
    ui::BeginDisabled(!canDelete(g->selected));
    if (ui::Button("DELETE##model", t.danger, ImVec2(mbw, 0))) g->confirmDelete = g->selected;
    ui::EndDisabled();
    ImGui::SameLine();
    ui::BeginDisabled(loaded);
    if (ui::Button("RESCAN", ImVec2(mbw, 0))) scanModels();
    ui::EndDisabled();
    deleteDialog();
    float listH = std::max(S(80), at.y + height - ImGui::GetCursorScreenPos().y - shadow());
    ImGui::BeginChild("##models", ImVec2(cw - shadow(), listH), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < g->models.size(); ++i) {
        const ModelFile& m = g->models[i];
        char label[32];
        std::snprintf(label, sizeof label, "##m%zu", i);
        ui::BeginDisabled(loaded);
        if (ImGui::Selectable(label, g->selected == static_cast<int>(i), 0, ImVec2(0, S(44)))) g->selected = static_cast<int>(i);
        ui::EndDisabled();
        if (ImGui::BeginPopupContextItem()) {  // right-click: show the file, or delete it
            if (ImGui::Selectable("SHOW IN FOLDER")) {
                std::wstring args = L"/select,\"" + m.path + L"\"";
                ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            }
            ImGui::BeginDisabled(!canDelete(static_cast<int>(i)));
            if (ImGui::Selectable("DELETE...")) g->confirmDelete = static_cast<int>(i);
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
        // Name and details, clipped so they never run under the fit badge.
        ui::ImGuiPainter p;
        ImVec2 mx = ImGui::GetItemRectMax(), mn = ImGui::GetItemRectMin();
        float badgeW = 0;
        if (m.info.ok) {
            gguf::Fit f = fitFor(m.info, m.bytes, kContexts[g->context]);
            const char* v = gguf::verdictText(f.verdict);
            Vec2 bs = neo::badgeSize(p, t, v);
            badgeW = bs.x + S(12);
            neo::drawBadge(p, t, {mx.x - bs.x - S(6), std::round((mn.y + mx.y - bs.y) * 0.5f), bs.x, bs.y}, v, verdictColor(f.verdict));
        }
        Color ink = loaded ? t.textMuted : t.text;
        std::string detail = sys::formatBytes(m.bytes) + "   " + (m.info.ok ? m.info.arch : std::string("unreadable header"));
        p.pushClip({mn.x, mn.y, mx.x - mn.x - badgeW, mx.y - mn.y});
        p.text({mn.x + S(4), mn.y + S(3)}, m.name.c_str(), nullptr, ink, std::round(t.fontSize * 0.9f), neo::FontRole::Heading);
        p.text({mn.x + S(4), mn.y + S(23)}, detail.c_str(), nullptr, t.textMuted, smallSize(), neo::FontRole::Body);
        p.popClip();
    }
    if (g->models.empty()) ImGui::TextWrapped("No .gguf files yet. Put models in the models\\ folder, then press RESCAN.");
    ImGui::EndChild();

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, height));
    ui::EndCard();
}

std::string shortDate(long long t) {
    std::time_t tt = static_cast<std::time_t>(t);
    const std::tm* lt = std::localtime(&tt);
    char b[32] = "";
    if (lt) std::strftime(b, sizeof b, "%b %d, %H:%M", lt);
    return b;
}

// Tokens of the context window the open chat fills: the server's exact count
// after the last finished reply, plus an estimate (about 4 characters per
// token) for anything written since. `exact` is false when estimated.
int contextUsed(bool& exact) {
    int used = 0;
    size_t from = 0;
    exact = false;
    for (size_t i = g->chat.size(); i-- > 0;) {
        const ChatLine& c = g->chat[i];
        if (c.msg.role == "assistant" && c.stats.contextTokens > 0) {
            used = c.stats.contextTokens;
            from = i + 1;
            exact = true;
            break;
        }
    }
    size_t chars = 0;
    for (size_t i = from; i < g->chat.size(); ++i) {
        const ChatLine& c = g->chat[i];
        if (c.msg.role == "assistant" && c.stats.tokens > 0) used += c.stats.tokens;  // a reply being written
        else chars += c.msg.content.size() + 24;  // + the chat template around each message
    }
    if (chars > 0) exact = false;
    if (g->chat.empty()) exact = true;
    return used + static_cast<int>(chars / 4);
}

std::string withCommas(int n) {
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return s;
}

// How full the context window is: green, then yellow past 60%, red past 85%.
void contextBar(float width) {
    const neo::Theme& t = T();
    int limit = g->engine.state() == llm::State::Ready ? g->loadedContext : kContexts[g->context];
    bool exact = false;
    int used = contextUsed(exact);
    double frac = limit > 0 ? std::min(1.0, used / static_cast<double>(limit)) : 0.0;
    Color fill = frac >= 0.85 ? t.danger : frac >= 0.6 ? t.warning : kGreen;

    ui::ImGuiPainter p;
    ImVec2 at = ImGui::GetCursorScreenPos();
    float h = S(26), bw = t.borderWidth;
    p.fillRect({at.x + shadow(), at.y + shadow(), width - shadow(), h}, t.shadow, 0);
    p.fillRect({at.x, at.y, width - shadow(), h}, t.surface, 0);
    p.fillRect({at.x + bw, at.y + bw, static_cast<float>(frac) * (width - shadow() - 2 * bw), h - 2 * bw}, fill, 0);
    p.strokeRect({at.x, at.y, width - shadow(), h}, t.border, bw, 0);

    char left[96], right[96];
    std::snprintf(left, sizeof left, "CONTEXT  %s%s / %s tokens", exact ? "" : "~", withCommas(used).c_str(),
                  withCommas(limit).c_str());
    if (frac >= 0.85) std::snprintf(right, sizeof right, "%.0f%%  nearly full: start a NEW CHAT", frac * 100.0);
    else std::snprintf(right, sizeof right, "%.0f%%", frac * 100.0);
    float fs = smallSize();
    float ty = std::round(at.y + (h - fs) * 0.5f) - S(1);
    Vec2 rs = p.measureText(right, nullptr, fs, neo::FontRole::Heading);
    p.text({at.x + S(10), ty}, left, nullptr, t.text, fs, neo::FontRole::Heading);
    p.text({at.x + width - shadow() - rs.x - S(10), ty}, right, nullptr, t.text, fs, neo::FontRole::Heading);
    ImGui::Dummy(ImVec2(width, h + shadow()));
}

// Saved chats: NEW CHAT, then the list (click opens, right-click deletes).
void historyColumn(float width, float height) {
    const neo::Theme& t = T();
    bool busy = g->engine.busy() || g->chatStreaming;
    float top = ImGui::GetCursorScreenPos().y;
    ImGui::BeginGroup();
    ui::BeginDisabled(busy || g->chat.empty());
    if (ui::Button("NEW CHAT", kGreen, ImVec2(width - T().hoverLift - shadow(), 0))) newChat();
    ui::EndDisabled();
    if (ui::Button(g->systemPrompt[0] ? "SETTINGS  *##cs" : "SETTINGS##cs", t.surface, ImVec2(width - T().hoverLift - shadow(), 0)))
        g->openChatSettings = true;
    float listH = top + height - ImGui::GetCursorScreenPos().y - shadow();
    ImGui::BeginChild("##hist", ImVec2(width - shadow(), listH), ImGuiChildFlags_Borders);
    if (g->history.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Your chats are saved here as you go. Right-click one to delete it.");
        ImGui::PopTextWrapPos();
    }
    ui::ImGuiPainter p;
    std::wstring toDelete;
    for (size_t i = 0; i < g->history.size(); ++i) {
        const chats::Chat& c = g->history[i];
        ImGui::PushID(static_cast<int>(i));
        ui::BeginDisabled(busy);
        if (ImGui::Selectable("##c", !c.file.empty() && c.file == g->cur.file, 0, ImVec2(0, S(44)))) openChat(c.file);
        if (ImGui::BeginPopupContextItem("##ctx")) {
            if (ImGui::MenuItem("Delete chat")) toDelete = c.file;
            ImGui::EndPopup();
        }
        ui::EndDisabled();
        ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        std::string sub = shortDate(c.created) + "   " + c.model;
        p.pushClip({mn.x, mn.y, mx.x - mn.x, mx.y - mn.y});
        p.text({mn.x + S(4), mn.y + S(3)}, c.title.c_str(), nullptr, busy ? t.textMuted : t.text,
               std::round(t.fontSize * 0.9f), neo::FontRole::Heading);
        p.text({mn.x + S(4), mn.y + S(23)}, sub.c_str(), nullptr, t.textMuted, smallSize(), neo::FontRole::Body);
        p.popClip();
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    if (!toDelete.empty()) deleteChat(toDelete);
}

// Links in replies open in the browser (web addresses only).
void openLink(const std::string& url) {
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return;
    ::ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void chatSettings() {
    const neo::Theme& t = T();
    if (g->openChatSettings) {
        ImGui::OpenPopup("CHAT SETTINGS");
        g->openChatSettings = false;
    }
    float w = S(620);
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    if (!ImGui::BeginPopupModal("CHAT SETTINGS", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    float inner = ImGui::GetContentRegionAvail().x;
    ImGui::TextDisabled("SYSTEM PROMPT  (the model follows it in every reply; empty = none)");
    ImGui::InputTextMultiline("##sys", g->systemPrompt, sizeof g->systemPrompt, ImVec2(inner, S(150)));
    ImGui::TextDisabled("TEMPERATURE  (0 = focused and repeatable, higher = more varied)");
    ui::SliderFloat("##temp", &g->temperature, 0.0f, 2.0f, "%.2f", inner - T().hoverLift - shadow());
    ImGui::TextDisabled("Both apply from the next message, in every chat.");
    float bw = S(120);
    if (ui::Button("RESET##cs", t.surface, ImVec2(bw, 0))) {
        g->systemPrompt[0] = 0;
        g->temperature = 0.7f;
    }
    ImGui::SameLine(inner - bw - T().hoverLift - shadow());
    if (ui::Button("DONE##cs", kGreen, ImVec2(bw, 0)) ||
        (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive()))  // Esc in a text box undoes the typing instead
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void chatCard(float width, float height) {
    const neo::Theme& t = T();
    ui::BeginCard("CHAT", width, kPink);
    float cw = cardContentW(width);
    ImVec2 at = ImGui::GetCursorScreenPos();
    llm::State st = g->engine.state();
    bool streaming = g->chatStreaming;

    float histW = std::floor(cw * 0.27f);
    historyColumn(histW, height);
    ImGui::SetCursorScreenPos(ImVec2(at.x + histW + t.spacing, at.y));
    ImGui::BeginGroup();
    float rw = cw - histW - t.spacing;

    float inputH = t.controlHeight + T().hoverLift + shadow();
    float statsH = smallSize() + S(8), barH = S(26) + shadow() + S(11);
    ImGui::BeginChild("##chat", ImVec2(rw, height - inputH - statsH - barH - S(16)), ImGuiChildFlags_Borders);
    bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - S(4);
    if (g->chat.empty()) {
        ImGui::TextDisabled(st == llm::State::Ready ? "Say something to start the chat."
                                                     : "Load a model on the left, then chat here.");
    }
    for (size_t i = 0; i < g->chat.size(); ++i) {
        const ChatLine& c = g->chat[i];
        bool user = c.msg.role == "user";
        ImGui::PushID(static_cast<int>(i));
        ui::Badge(user ? "YOU" : "MODEL", user ? kBlue : kPink);
        if (!user && c.stats.done && c.stats.tokens > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("%.1f tok/s  /  %d tokens", c.stats.tokensPerSec, c.stats.tokens);
        }
        // Actions on the newest messages: edit the last question, regenerate the last reply.
        bool idle = !streaming && !g->engine.busy();
        bool lastUser = user && (i + 1 == g->chat.size() || (i + 2 == g->chat.size()));
        bool lastReply = !user && i + 1 == g->chat.size();
        float bw = S(120), right = rw - S(30);
        if (idle && (lastUser || (lastReply && st == llm::State::Ready))) {
            ImGui::SameLine(right - bw);
            if (lastUser && ui::Button("EDIT##msg", t.surface, ImVec2(bw, 0))) editLast();
            if (lastReply && ui::Button("REGENERATE##msg", t.surface, ImVec2(bw, 0))) regenerate();
            right -= bw + t.spacing;
        }
        bool replyDone = !user && !c.msg.content.empty() && !(streaming && i + 1 == g->chat.size());
        if (replyDone) {  // copies the reply as written (Markdown)
            bool copied = g->copiedMsg == static_cast<int>(i) && ImGui::GetTime() - g->copiedTime < 1.5;
            float cw2 = S(100);
            ImGui::SameLine(right - cw2);
            if (ui::Button(copied ? "COPIED##msg" : "COPY##msg", copied ? kGreen : t.surface, ImVec2(cw2, 0))) {
                ImGui::SetClipboardText(c.msg.content.c_str());
                g->copiedMsg = static_cast<int>(i);
                g->copiedTime = ImGui::GetTime();
            }
        }
        if (c.msg.content.empty() && streaming && i + 1 == g->chat.size()) {
            ImGui::TextDisabled("thinking...");
        } else {
            neo::TextStyle ts = chatStyle();
            ts.markdown = !user;  // your own messages are shown as typed
            std::string link = ui::Markdown("##text", c.msg.content, rw - S(40), ts);
            if (!link.empty()) openLink(link);
        }
        ImGui::Dummy(ImVec2(0, S(8)));
        ImGui::PopID();
    }
    if (g->scrollDown || (streaming && atBottom && g->chatGotText)) {
        ImGui::SetScrollHereY(1.0f);
        g->scrollDown = false;
    }
    g->chatGotText = false;
    ImGui::EndChild();
    contextBar(rw);

    // Last reply's figures.
    llm::GenStats gs = !g->chat.empty() && g->chat.back().msg.role == "assistant" ? g->chat.back().stats : llm::GenStats{};
    if (gs.tokens > 0) {
        if (gs.done && gs.promptTokens > 0)
            ImGui::TextDisabled("LAST REPLY  %.1f tok/s   first token %.0f ms   prompt %d tokens at %.0f tok/s",
                                gs.tokensPerSec, gs.firstTokenMs, gs.promptTokens, gs.promptPerSec);
        else
            ImGui::TextDisabled("LAST REPLY  %.1f tok/s   first token %.0f ms   %d tokens", gs.tokensPerSec,
                                gs.firstTokenMs, gs.tokens);
    } else {
        ImGui::Dummy(ImVec2(0, smallSize()));
    }

    // Input row.
    float btnW = S(100);
    float inputW = rw - btnW - 2 * (t.spacing + T().hoverLift + shadow());
    if (g->focusInput) {
        ImGui::SetKeyboardFocusHere();
        g->focusInput = false;
    }
    bool ready = st == llm::State::Ready;
    bool enter = ui::InputText("##input", &g->input,
                               ready ? (g->cmpStage ? "Comparing models... (see COMPARE)" : "Message the model  (Enter to send)")
                                     : "Load a model first",
                               inputW, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (streaming) {
        if (ui::Button("STOP", t.danger, ImVec2(btnW, 0))) g->engine.cancel();
    } else {
        bool can = ready && !g->input.empty() && !g->engine.busy();
        ui::BeginDisabled(!can);
        if (ui::Button("SEND", kGreen, ImVec2(btnW, 0)) || (enter && can)) send();
        ui::EndDisabled();
    }
    ImGui::EndGroup();
    chatSettings();

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, height));
    ui::EndCard();
}

// One side of the comparison: model name, its figures, its reply.
void compareColumn(const char* id, const char* tag, Color color, const std::string& name, const AppState::Side& s,
                   const char* idleText, float w, float h) {
    float top = ImGui::GetCursorScreenPos().y;
    ImGui::BeginGroup();
    ui::Badge(tag, color);
    ImGui::SameLine();
    ImVec2 np = ImGui::GetCursorScreenPos();
    ImGui::PushClipRect(np, ImVec2(np.x + w - S(50), np.y + S(40)), true);
    ImGui::TextUnformatted(name.empty() ? "-" : name.c_str());
    ImGui::PopClipRect();
    const llm::GenStats& gs = s.stats;
    if (gs.tokens > 0)
        ImGui::TextDisabled("%.1f tok/s   first token %.0f ms   %d tokens%s", gs.tokensPerSec, gs.firstTokenMs, gs.tokens,
                            gs.done ? "" : "   ...");
    else ImGui::TextDisabled("%s", idleText);
    float boxH = top + h - ImGui::GetCursorScreenPos().y;
    ImGui::BeginChild(id, ImVec2(w, boxH), ImGuiChildFlags_Borders);
    std::string link = ui::Markdown("##text", s.text, ImGui::GetContentRegionAvail().x, chatStyle());
    if (!link.empty()) openLink(link);
    if (!gs.done && gs.tokens > 0 && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - S(40)) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::EndGroup();
}

void compareCard(float width, float height) {
    const neo::Theme& t = T();
    ui::BeginCard("COMPARE  /  SAME PROMPT, TWO MODELS", width, kPurple);
    float cw = cardContentW(width);
    ImVec2 at = ImGui::GetCursorScreenPos();
    float lift = t.hoverLift + shadow();
    bool readyA = g->engine.state() == llm::State::Ready;
    llm::State stB = g->engineB.state();
    bool readyB = stB == llm::State::Ready, loadedB = readyB || stB == llm::State::Starting;
    bool running = g->cmpStage != 0;

    ImGui::TextDisabled("MODEL A is the one loaded in the MODEL card: %s", readyA ? g->loadedName.c_str() : "none yet");

    // Model B: pick, load.
    ui::Badge("B", kOrange);
    ImGui::SameLine();
    float loadW = S(130);
    float comboW = at.x + cw - ImGui::GetCursorScreenPos().x - loadW - t.spacing - 2 * lift;
    ui::BeginDisabled(loadedB);
    ImGui::SetNextItemWidth(comboW);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(10), std::round((t.controlHeight - t.fontSize) * 0.5f) - S(2)));
    bool selOk = g->selB >= 0 && g->selB < static_cast<int>(g->models.size());
    if (ImGui::BeginCombo("##modelB", selOk ? g->models[static_cast<size_t>(g->selB)].name.c_str() : "Pick model B")) {
        for (size_t i = 0; i < g->models.size(); ++i)
            if (ImGui::Selectable(g->models[i].name.c_str(), g->selB == static_cast<int>(i))) g->selB = static_cast<int>(i);
        ImGui::EndCombo();
    }
    ImGui::PopStyleVar();
    ui::EndDisabled();
    ImGui::SameLine();
    if (loadedB) {
        ui::BeginDisabled(running);
        if (ui::Button(readyB ? "UNLOAD B" : "CANCEL##b", t.danger, ImVec2(loadW, 0))) g->engineB.stop();
        ui::EndDisabled();
    } else {
        ui::BeginDisabled(!selOk || g->serverExe.empty());
        if (ui::Button("LOAD B", kGreen, ImVec2(loadW, 0))) loadModelB();
        ui::EndDisabled();
    }
    if (stB == llm::State::Starting) {
        ImGui::TextDisabled("Loading B... %.0f s", g->engineB.loadSeconds());
    } else if (readyB) {
        ImGui::TextDisabled("B loaded in %.1f s, %s", g->engineB.loadSeconds(),
                            g->layersB >= 99 ? "all on the GPU" : (g->layersB > 0 ? "partly on the GPU" : "on the CPU"));
    } else if (stB == llm::State::Failed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToImVec4(t.danger.darken(g->dark ? 0.0f : 0.3f)));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextWrapped("%s", g->engineB.error().c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    } else if (selOk && g->models[static_cast<size_t>(g->selB)].info.ok) {
        const ModelFile& m = g->models[static_cast<size_t>(g->selB)];
        gguf::Fit f = gguf::estimate(m.info, m.bytes, kContexts[g->context], freeVramRaw(), freeRam());
        ui::Badge(gguf::verdictText(f.verdict), verdictColor(f.verdict));
        ImGui::SameLine();
        ImGui::TextDisabled("next to model A, at %s context: needs %s, %s free now", kContextNames[g->context],
                            gb(f.gpuBytes).c_str(), gb(freeVramRaw()).c_str());
    } else {
        ImGui::TextDisabled("Both models stay loaded together, so check that they fit.");
    }

    // Prompt.
    float runW = S(140);
    bool can = readyA && readyB && !g->cmpPrompt.empty() && !g->engine.busy() && !g->engineB.busy();
    bool enter = ui::InputText("##cmp", &g->cmpPrompt, "One prompt for both models  (Enter to run)",
                               cw - runW - t.spacing - 2 * lift, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (running) {
        if (ui::Button("STOP##cmp", t.danger, ImVec2(runW, 0))) {
            g->cmpCancel = true;
            g->engine.cancel();
            g->engineB.cancel();
        }
    } else {
        ui::BeginDisabled(!can);
        if (ui::Button("RUN BOTH", kGreen, ImVec2(runW, 0)) || (enter && can)) runCompare();
        ui::EndDisabled();
    }

    // Replies side by side.
    float summaryH = smallSize() + S(12);
    float colH = at.y + height - ImGui::GetCursorScreenPos().y - summaryH - S(4);
    float colW = std::floor((cw - t.spacing) / 2.0f);
    bool fresh = g->cmpA.stats.tokens == 0 && g->cmpA.text.empty();
    ImVec2 colAt = ImGui::GetCursorScreenPos();
    compareColumn("##ca", "A", kBlue, running || !fresh ? g->cmpNameA : g->loadedName, g->cmpA,
                  g->cmpStage == 5 ? "warming up (untimed)..." : (g->cmpStage == 1 ? "waiting for the first token..." : " "), colW, colH);
    ImGui::SetCursorScreenPos(ImVec2(colAt.x + colW + t.spacing, colAt.y));
    compareColumn("##cb", "B", kOrange, running || !fresh ? g->cmpNameB : (readyB ? g->loadedB : std::string()), g->cmpB,
                  g->cmpStage == 6 ? "warming up (untimed)..." : (g->cmpStage == 1 || g->cmpStage == 5 ? "goes when A is done" : (g->cmpStage == 2 ? "waiting for the first token..." : " ")),
                  colW, colH);
    ImGui::SetCursorScreenPos(ImVec2(colAt.x, colAt.y + colH + S(8)));

    // Verdict.
    const llm::GenStats &sa = g->cmpA.stats, &sb = g->cmpB.stats;
    if (!running && sa.done && sb.done && sa.tokensPerSec > 0 && sb.tokensPerSec > 0) {
        bool bFaster = sb.tokensPerSec >= sa.tokensPerSec;
        double x = bFaster ? sb.tokensPerSec / sa.tokensPerSec : sa.tokensPerSec / sb.tokensPerSec;
        ImGui::Text("%s is %.2fx faster  (%.1f vs %.1f tok/s).  First token: A %.0f ms, B %.0f ms.", bFaster ? "B" : "A", x,
                    bFaster ? sb.tokensPerSec : sa.tokensPerSec, bFaster ? sa.tokensPerSec : sb.tokensPerSec, sa.firstTokenMs,
                    sb.firstTokenMs);
    } else {
        ImGui::TextDisabled("The models answer one after the other, so neither slows the other down. Each warms up once, untimed.");
    }

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, height));
    ui::EndCard();
}
std::string count(double n) {
    char b[32];
    if (n >= 1e6) std::snprintf(b, sizeof b, "%.1fM", n / 1e6);
    else if (n >= 1e3) std::snprintf(b, sizeof b, "%.0fK", n / 1e3);
    else std::snprintf(b, sizeof b, "%.0f", n);
    return b;
}

void startSearch() {
    std::string q = g->query;
    g->searchJob = std::async(std::launch::async, [q] {
        std::vector<hf::Repo> r;
        std::string e;
        hf::search(q, r, e);
        return std::make_pair(r, e);
    });
    g->selRepo = -1;
    g->repo = {};
}

void openRepo(int i) {
    g->selRepo = i;
    g->repo = {};
    g->repoLoading = true;
    std::string id = g->repos[static_cast<size_t>(i)].id;
    g->repoJob = std::async(std::launch::async, [id] {
        AppState::RepoDetail d;
        if (!hf::listFiles(id, d.files, d.error)) return d;
        if (d.files.empty()) {
            d.error = "No GGUF model files in this repo";
            return d;
        }
        // The architecture is the same for every quantization, so one header is
        // enough to judge them all (each file is then scaled to its own size). Take
        // a typical file: the smallest one at least 40% of the median size, so a
        // small stray file (an add-on the filter missed) can't speak for the model.
        std::vector<double> sizes;
        for (const hf::ModelFile& f : d.files) sizes.push_back(f.size);
        std::sort(sizes.begin(), sizes.end());
        double median = sizes[sizes.size() / 2];
        size_t pick = 0;
        while (pick + 1 < d.files.size() && d.files[pick].size < 0.4 * median) ++pick;
        std::vector<std::uint8_t> head;
        std::string e;
        for (std::size_t bytes = 4u << 20; bytes <= (64u << 20); bytes *= 4) {
            if (!hf::fetchHead(id, d.files[pick].path, bytes, head, e)) {
                d.error = e;
                break;
            }
            if (gguf::parse(head.data(), head.size(), d.info) != gguf::Parse::NeedMore) break;
        }
        return d;
    });
}

bool haveLocally(const std::string& path) {
    std::string name = path.substr(path.find_last_of('/') + 1);
    for (const ModelFile& m : g->models)
        if (m.name == name) return true;
    return false;
}


void startDownload(const std::string& repo, const hf::ModelFile& f) {
    ::CreateDirectoryW((g->root + L"\\models").c_str(), nullptr);
    g->downloadSeen = false;
    g->dlDismissed = false;
    g->dlRepo = repo;
    g->dlFile = f;
    g->downloader.start(repo, f, g->root + L"\\models");
}

// Stop and remove what was downloaded of an unfinished model (its .part file
// and any finished parts of a split model).
void cancelDownload() {
    g->downloader.pause();
    for (const std::string& part : g->dlFile.parts) {
        std::wstring path = g->root + L"\\models\\" + widen(part.substr(part.find_last_of('/') + 1));
        ::DeleteFileW((path + L".part").c_str());
        if (g->dlFile.parts.size() > 1) ::DeleteFileW(path.c_str());
    }
    g->dlDismissed = true;
    scanModels();
}

std::string duration(double secs) {
    char b[32];
    int s = static_cast<int>(secs);
    if (s >= 3600) std::snprintf(b, sizeof b, "%dh %02dm", s / 3600, s / 60 % 60);
    else std::snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    return b;
}

// Download strip under the header, on every view, while a download runs, is
// paused or has just finished.
void downloadBar(float width) {
    if (g->dlDismissed) return;
    const neo::Theme& t = T();
    hf::Downloader::Progress pr = g->downloader.progress();
    bool running = g->downloader.active();
    bool paused = !running && !pr.finished && pr.error == "Paused";
    bool failed = !running && !pr.finished && !pr.error.empty() && !paused;
    if (pr.finished && !g->downloadSeen) {  // new model: list it and select it
        g->downloadSeen = true;
        scanModels();
        for (size_t i = 0; i < g->models.size(); ++i)
            if (g->models[i].name == pr.name) g->selected = static_cast<int>(i);
    }

    ui::ImGuiPainter p;
    ImVec2 at = ImGui::GetCursorScreenPos();
    float lift = t.hoverLift + shadow(), btnW = S(120);
    int buttons = pr.finished ? 1 : 2;
    float barW = width - buttons * (btnW + lift + t.spacing) - shadow();
    float h = t.controlHeight + S(8), bw = t.borderWidth;
    double frac = pr.total > 0 ? std::clamp(pr.done / pr.total, 0.0, 1.0) : 0.0;
    Color fill = pr.finished ? kGreen : failed ? t.danger : paused ? t.warning : kBlue;

    p.fillRect({at.x + shadow(), at.y + shadow(), barW, h}, t.shadow, 0);
    p.fillRect({at.x, at.y, barW, h}, t.surface, 0);
    p.fillRect({at.x + bw, at.y + bw, static_cast<float>(frac) * (barW - 2 * bw), h - 2 * bw}, fill, 0);
    p.strokeRect({at.x, at.y, barW, h}, t.border, bw, 0);

    char left[160], right[160];
    const char* what = pr.finished ? "DOWNLOADED" : failed ? "FAILED" : paused ? "PAUSED" : "DOWNLOADING";
    std::snprintf(left, sizeof left, "%s  %.0f%%   %s", what, frac * 100.0, pr.name.c_str());
    std::string done = sys::formatBytes(pr.done), total = sys::formatBytes(pr.total);
    if (pr.finished) std::snprintf(right, sizeof right, "%s   now in your models list", total.c_str());
    else if (failed) std::snprintf(right, sizeof right, "%s", pr.error.c_str());
    else if (running && pr.bytesPerSec > 0)
        std::snprintf(right, sizeof right, "%s / %s   %.1f MB/s   %s left", done.c_str(), total.c_str(),
                      pr.bytesPerSec / 1e6, duration((pr.total - pr.done) / pr.bytesPerSec).c_str());
    else std::snprintf(right, sizeof right, "%s / %s", done.c_str(), total.c_str());
    float fs = t.fontSize;
    Vec2 rs = p.measureText(right, nullptr, fs, neo::FontRole::Body);
    float ty = std::round(at.y + (h - fs) * 0.5f) - S(1);
    p.pushClip({at.x + bw, at.y, barW - 2 * bw - rs.x - S(24), h});
    p.text({at.x + S(12), ty}, left, nullptr, t.text, fs, neo::FontRole::Heading);
    p.popClip();
    p.text({at.x + barW - rs.x - S(12), ty}, right, nullptr, t.text, fs, neo::FontRole::Body);

    ImGui::SetCursorScreenPos(ImVec2(at.x + barW + shadow() + t.spacing, at.y + S(4) - S(2)));
    if (pr.finished) {
        if (ui::Button("OK##dl", t.surface, ImVec2(btnW, 0))) g->dlDismissed = true;
    } else {
        if (running) {
            if (ui::Button("PAUSE##dl", t.warning, ImVec2(btnW, 0))) g->downloader.pause();
        } else if (ui::Button(failed ? "RETRY##dl" : "RESUME##dl", kGreen, ImVec2(btnW, 0))) {
            g->downloadSeen = false;
            g->downloader.start(g->dlRepo, g->dlFile, g->root + L"\\models");
        }
        ImGui::SameLine();
        if (ui::Button("CANCEL##dl", t.danger, ImVec2(btnW, 0))) cancelDownload();
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + shadow() + S(10)));
    ImGui::Dummy(ImVec2(0, 0));
}

// Hugging Face token for gated models. The user pastes it; it's stored
// encrypted for this Windows user and sent to huggingface.co only.
void tokenDialog() {
    const neo::Theme& t = T();
    if (g->openToken) {
        ImGui::OpenPopup("HUGGING FACE TOKEN");
        g->openToken = false;
    }
    ImGui::SetNextWindowSize(ImVec2(S(620), 0));
    if (!ImGui::BeginPopupModal("HUGGING FACE TOKEN", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    float inner = ImGui::GetContentRegionAvail().x;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Some models (Llama, Gemma...) are gated: accept their terms on the model's huggingface.co page, then "
                        "paste a read token from huggingface.co/settings/tokens here. It's stored encrypted for your "
                        "Windows account and only sent to huggingface.co.");
    ImGui::PopTextWrapPos();
    ImGui::Text(hf::hasToken() ? "A token is saved." : "No token saved.");
    ImGui::SetNextItemWidth(inner);
    ImGui::InputTextWithHint("##tok", "hf_...", g->tokenInput, sizeof g->tokenInput, ImGuiInputTextFlags_Password);
    float bw = S(120), lift = T().hoverLift + shadow();
    std::string typed = g->tokenInput;
    while (!typed.empty() && (typed.back() == ' ' || typed.back() == '\n' || typed.back() == '\r')) typed.pop_back();
    while (!typed.empty() && typed.front() == ' ') typed.erase(0, 1);
    bool done = false;
    ui::BeginDisabled(typed.empty());
    if (ui::Button("SAVE##tok", kGreen, ImVec2(bw, 0))) {
        hf::setToken(typed);
        hf::saveToken(g->root + L"\\hf_token.bin", typed);
        done = true;
    }
    ui::EndDisabled();
    ImGui::SameLine();
    ui::BeginDisabled(!hf::hasToken());
    if (ui::Button("REMOVE##tok", t.danger, ImVec2(bw, 0))) {
        hf::setToken("");
        hf::saveToken(g->root + L"\\hf_token.bin", "");
        done = true;
    }
    ui::EndDisabled();
    ImGui::SameLine(inner - bw - lift + T().hoverLift);
    if (ui::Button("CLOSE##tok", t.surface, ImVec2(bw, 0)) || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive()))
        done = true;
    if (done) {
        ::SecureZeroMemory(g->tokenInput, sizeof g->tokenInput);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void findCard(float width, float height) {
    const neo::Theme& t = T();
    ui::BeginCard("FIND MODELS  /  HUGGING FACE", width, kPink);
    float cw = cardContentW(width);
    ImVec2 at = ImGui::GetCursorScreenPos();
    using namespace std::chrono_literals;
    if (g->searchJob.valid() && g->searchJob.wait_for(0s) == std::future_status::ready) {
        auto r = g->searchJob.get();
        g->repos = std::move(r.first);
        g->searchError = std::move(r.second);
    }
    if (g->repoJob.valid() && g->repoJob.wait_for(0s) == std::future_status::ready) {
        g->repo = g->repoJob.get();
        g->repoLoading = false;
    }
    hf::Downloader::Progress prog = g->downloader.progress();

    // Search row. Opening the view lists the most downloaded GGUF repos right away.
    if (g->repos.empty() && !g->searchJob.valid() && g->searchError.empty() && g->query.empty()) startSearch();
    if (g->focusInput) {
        ImGui::SetKeyboardFocusHere();
        g->focusInput = false;
    }
    float btnW = S(110);
    float lift = T().hoverLift + shadow();
    float tokW = S(110);
    bool enter = ui::InputText("##q", &g->query, "Search models, e.g. qwen 7b instruct, llama 3.1, gemma",
                               cw - btnW - tokW - 2 * t.spacing - 3 * lift, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    bool searching = g->searchJob.valid();
    ui::BeginDisabled(searching);
    if (ui::Button(searching ? "..." : "SEARCH", kBlue, ImVec2(btnW, 0)) || (enter && !searching)) startSearch();
    ui::EndDisabled();
    ImGui::SameLine();
    if (ui::Button(hf::hasToken() ? "TOKEN  *##hf" : "TOKEN##hf", t.surface, ImVec2(tokW, 0))) g->openToken = true;
    tokenDialog();

    float listH = at.y + height - ImGui::GetCursorScreenPos().y - shadow();
    float leftW = std::floor(cw * 0.38f);

    // Repos.
    ImGui::BeginChild("##repos", ImVec2(leftW, listH), ImGuiChildFlags_Borders);
    if (searching) ImGui::TextDisabled("Searching...");
    else if (!g->searchError.empty()) ImGui::TextWrapped("%s", g->searchError.c_str());
    else if (g->repos.empty()) ImGui::TextWrapped("Search for a model. Results are GGUF repos, most downloaded first.");
    for (size_t i = 0; i < g->repos.size(); ++i) {
        const hf::Repo& r = g->repos[i];
        char label[300];
        std::snprintf(label, sizeof label, "%s\n%s downloads   %s likes##r%zu", r.id.c_str(), count(r.downloads).c_str(),
                      count(r.likes).c_str(), i);
        if (ImGui::Selectable(label, g->selRepo == static_cast<int>(i), 0, ImVec2(0, S(40)))) openRepo(static_cast<int>(i));
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // Files of the selected repo, each with a fit badge.
    ImGui::BeginChild("##files", ImVec2(cw - leftW - t.spacing - shadow(), listH), ImGuiChildFlags_Borders);
    const AppState::RepoDetail& d = g->repo;
    int ctx = kContexts[g->context];
    if (g->selRepo < 0) {
        ImGui::TextWrapped("Pick a repo to see its quantizations and whether each fits your GPU, before downloading.");
    } else if (g->repoLoading) {
        ImGui::TextDisabled("Reading the file list and model header...");
    } else {
        ImGui::TextUnformatted(g->repos[static_cast<size_t>(g->selRepo)].id.c_str());
        ImGui::PushTextWrapPos(0.0f);
        if (d.info.ok)
            ImGui::TextDisabled("%s   %d layers   trained for %dK context   %.0f KB per token of context   judged at %s context",
                                d.info.arch.c_str(), d.info.layers, d.info.trainedContext / 1024,
                                gguf::kvBytesPerToken(d.info) / 1024.0, kContextNames[g->context]);
        ImGui::PopTextWrapPos();
        if (!d.error.empty()) ImGui::TextWrapped("%s", d.error.c_str());
        ImGui::Dummy(ImVec2(0, S(4)));
        ui::ImGuiPainter p;
        float rowW = ImGui::GetContentRegionAvail().x, dlW = S(110);
        for (size_t i = 0; i < d.files.size(); ++i) {
            const hf::ModelFile& f = d.files[i];
            ImGui::PushID(static_cast<int>(i));
            ImVec2 r0 = ImGui::GetCursorScreenPos();
            float rowH = t.controlHeight + lift;
            float ty = r0.y + std::round((rowH - t.fontSize) * 0.5f);
            std::string q = f.quant.empty() ? f.path.substr(f.path.find_last_of('/') + 1) : f.quant;
            if (f.parts.size() > 1) q += "  (" + std::to_string(f.parts.size()) + " parts)";
            p.pushClip({r0.x, r0.y, S(104), rowH});
            p.text({r0.x + S(6), ty}, q.c_str(), nullptr, t.text, t.fontSize, neo::FontRole::Heading);
            p.popClip();
            std::string size = gb(f.size);
            p.text({r0.x + S(112), ty}, size.c_str(), nullptr, t.textMuted, t.fontSize, neo::FontRole::Body);
            if (d.info.ok) {
                gguf::Fit fit = fitFor(d.info, f.size, ctx);
                std::string v = gguf::verdictText(fit.verdict);
                if (fit.expertsOnCpu) v = "MOE ON CPU";
                else if (fit.verdict == gguf::Fit::Partial)  // layers on the GPU, e.g. "PARTIAL 24/32"
                    v += " " + std::to_string(fit.gpuLayers) + "/" + std::to_string(d.info.layers);
                Vec2 bs = neo::badgeSize(p, t, v.c_str());
                neo::drawBadge(p, t, {r0.x + S(180), std::round(r0.y + (rowH - bs.y) * 0.5f), bs.x, bs.y}, v.c_str(),
                               verdictColor(fit.verdict));
            }
            ImGui::SetCursorScreenPos(ImVec2(r0.x + rowW - dlW - lift, r0.y));
            bool have = haveLocally(f.path);
            bool thisOne = g->downloader.active() && prog.name == f.path.substr(f.path.find_last_of('/') + 1);
            ui::BeginDisabled(have || g->downloader.active());
            if (ui::Button(have ? "HAVE IT" : (thisOne ? "GETTING" : "DOWNLOAD"), have ? t.surface : kGreen, ImVec2(dlW, 0))) {
                startDownload(g->repos[static_cast<size_t>(g->selRepo)].id, f);
            }
            ui::EndDisabled();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, height));
    ui::EndCard();
}

// Bars of a history, newest at the right, scaled to maxV.
void sparkBars(Rect r, const sys::History& h, float maxV, Color color) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    Rect in = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f).inset(t.borderWidth);
    const int n = 60;
    float step = in.w / n, barW = std::max(1.0f, std::floor(step - S(1)));
    for (int j = 0; j < n && j < h.count; ++j) {
        float v = h.at(h.count - 1 - j);
        float bh = std::round(std::clamp(v / maxV, 0.0f, 1.0f) * (in.h - S(4)));
        if (bh < 1.0f) continue;
        p.fillRect({std::round(in.right() - (j + 1) * step), in.bottom() - bh, barW, bh}, color, 0.0f);
    }
}

float g_rowW = 0.0f;  // width of statRow()s in the current card

void statRow(const char* label, const char* value, Color valueColor) {
    ui::ImGuiPainter p;
    const neo::Theme& t = T();
    float w = g_rowW;
    ImVec2 c = ImGui::GetCursorScreenPos();
    float fs = std::round(t.fontSize * 0.9f);
    textAt(p, c.x, c.y, label, t.textMuted, fs);
    Vec2 m = measure(p, value, fs, neo::FontRole::Heading);
    textAt(p, c.x + w - m.x - shadow(), c.y, value, valueColor.a ? valueColor : t.text, fs, neo::FontRole::Heading);
    ImGui::Dummy(ImVec2(w, fs + S(6)));
}

void liveCard(float width, float height) {
    const neo::Theme& t = T();
    ui::BeginCard("LIVE", width, kBlue);
    float cw = cardContentW(width);
    g_rowW = cw;
    ImVec2 at = ImGui::GetCursorScreenPos();
    ui::ImGuiPainter p;
    char buf[96];
    const Color none{0, 0, 0, 0};

    // Tokens per second: big number plus history.
    llm::GenStats gs = g->engine.stats();
    float tps = g->engine.busy() || gs.done ? static_cast<float>(gs.tokensPerSec) : 0.0f;
    std::snprintf(buf, sizeof buf, "%.1f", tps);
    float big = S(46);
    textAt(p, at.x, at.y, buf, t.text, big, neo::FontRole::Heading);
    Vec2 bm = measure(p, buf, big, neo::FontRole::Heading);
    textAt(p, at.x + bm.x + S(10), at.y + bm.y - smallSize() - S(8), "TOKENS / S", t.textMuted, smallSize());
    ImGui::Dummy(ImVec2(cw, bm.y + S(4)));
    float maxT = std::max(10.0f, std::ceil(g->tpsHist.max() / 10.0f) * 10.0f);
    ImVec2 c = ImGui::GetCursorScreenPos();
    sparkBars({c.x, c.y, cw - shadow(), S(48)}, g->tpsHist, maxT, kPink);
    ImGui::Dummy(ImVec2(cw, S(48) + shadow() + S(8)));

    // GPU.
    const nvgpu::Reading& gr = g->gpu;
    ImGui::TextDisabled("GPU");
    if (gr.ok) {
        float frac = gr.memTotal ? static_cast<float>(gr.memUsed) / static_cast<float>(gr.memTotal) : 0.0f;
        std::snprintf(buf, sizeof buf, "VRAM %s / %s", sys::formatBytes(static_cast<double>(gr.memUsed)).c_str(),
                      sys::formatBytes(static_cast<double>(gr.memTotal)).c_str());
        ui::ProgressBar(frac, buf, cw - shadow());
        std::snprintf(buf, sizeof buf, "%.0f%%", gr.load);
        statRow("Load", buf, none);
        c = ImGui::GetCursorScreenPos();
        sparkBars({c.x, c.y, cw - shadow(), S(32)}, g->gpuHist, 100.0f, kBlue);
        ImGui::Dummy(ImVec2(cw, S(32) + shadow() + S(6)));
        std::snprintf(buf, sizeof buf, "%.0f\xC2\xB0" "C", gr.tempC);
        Color tc = gr.tempC >= 85 ? t.danger : (gr.tempC >= 75 ? t.warning : none);
        statRow("Temperature", buf, tc.a ? (g->dark ? tc : tc.darken(0.35f)) : none);
        std::snprintf(buf, sizeof buf, "%.1f W", gr.powerW);
        statRow("Power", buf, none);
        std::snprintf(buf, sizeof buf, "%.0f MHz", gr.clockMhz);
        statRow("Clock", buf, none);
    } else {
        ImGui::PushTextWrapPos(at.x + cw);
        ImGui::TextDisabled(nvgpu::available() ? "Readings start when a model is loaded on the GPU (reading a sleeping GPU wakes it)."
                                               : "No NVIDIA GPU readings available on this machine.");
        ImGui::PopTextWrapPos();
    }

    // System and the server process.
    const sys::Snapshot& s = g->snap;
    ImGui::TextDisabled("SYSTEM");
    std::snprintf(buf, sizeof buf, "%.0f%%", s.cpu);
    statRow("CPU", buf, none);
    std::snprintf(buf, sizeof buf, "%s / %s", sys::formatBytes(static_cast<double>(s.memUsed)).c_str(),
                  sys::formatBytes(static_cast<double>(s.memTotal)).c_str());
    statRow("RAM", buf, none);
    if (std::uint32_t pid = g->engine.pid()) {
        for (const sys::ProcessInfo& pr : s.processes) {
            if (pr.pid != pid) continue;
            std::snprintf(buf, sizeof buf, "%.0f%% CPU  /  %s", pr.cpu, sys::formatBytes(static_cast<double>(pr.memory)).c_str());
            statRow("llama-server", buf, none);
            break;
        }
    }
    if (s.hasTemperature) {
        std::snprintf(buf, sizeof buf, "%.0f\xC2\xB0" "C", s.temperatureC);
        statRow("Thermal zone", buf, none);
    }

    // API: the server speaks the OpenAI API, so other apps can use the loaded model.
    ImGui::TextDisabled("API  (OpenAI-compatible, this PC only)");
    int port = g->engine.state() == llm::State::Ready ? g->engine.port() : 0;
    char url[64];
    std::snprintf(url, sizeof url, "http://127.0.0.1:%d/v1", port);
    ui::Toggle("FIXED PORT 8080", &g->apiFixed, kGreen);
    float copyW = S(80);
    ImGui::SameLine(cw - copyW - T().hoverLift - shadow());
    ui::BeginDisabled(port == 0);
    if (ui::Button("COPY##api", t.surface, ImVec2(copyW, 0))) ImGui::SetClipboardText(url);
    ui::EndDisabled();
    ImGui::PushTextWrapPos(at.x + cw);
    if (port == 0) ImGui::TextDisabled("Load a model to get its address.");
    else if (g->apiFixed != (port == kApiPort))
        ImGui::TextDisabled("%s   (%s at the next load)", url, g->apiFixed ? "port 8080" : "a random port");
    else ImGui::Text("%s%s", url, port == kApiPort ? "" : "   (changes each load)");
    ImGui::PopTextWrapPos();
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cw, height));
    ui::EndCard();
}

}  // namespace

// ---------------------------------------------------------------------------
// App interface
// ---------------------------------------------------------------------------

const wchar_t* AppWindowTitle() { return L"BRUTE//LLM  -  made with Neo"; }

void AppInit(float dpiScale, int argc, char** argv) {
    g = new AppState();
    g->dpi = dpiScale;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--dark") == 0) g->dark = true;
    bool autoload = false;  // --autoload: load the first model right away (for testing)
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--autoload") == 0) autoload = true;
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    (void)io;
    ImGuiStyle& style = ImGui::GetStyle();
    style.FontScaleDpi = dpiScale;
    findRuntime();
    scanModels();
    loadSettings();
    g->families = ui::ListWindowsFonts();
    applyFonts();  // UI, reading and code fonts, with emoji and CJK fallbacks
    style.FontSizeBase = g->fonts.uiSize;
    hf::setToken(hf::loadToken(g->root + L"\\hf_token.bin"));
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--dark") == 0) g->dark = true;
    applyTheme();
    refreshHistory();
    if (autoload) loadModel();
    g->sampler.sample();
    g->sampler.start(1000);
}

void AppTick() {
    g->sampler.latest(g->snap);
    pumpStreams();
    double now = ImGui::GetTime();
    if (now - g->settingsTime >= 1.0) {
        g->settingsTime = now;
        saveSettingsIfChanged();
    }
    // NVML only while a model sits on the GPU: reading a sleeping laptop GPU wakes it.
    llm::State st = g->engine.state();
    llm::State stB = g->engineB.state();
    bool onGpu = ((st == llm::State::Ready || st == llm::State::Starting) && g->gpuLayers > 0) ||
                 ((stB == llm::State::Ready || stB == llm::State::Starting) && g->layersB > 0);
    if (st == llm::State::Ready && g->lastState != llm::State::Ready) g->readyTime = now;
    // A Vulkan build that dies while loading is usually the GPU driver choking on
    // cooperative-matrix shaders (seen on AMD): retry once without them, and keep that.
    bool vulkan = !g->serverExe.empty() && exists(g->serverExe.substr(0, g->serverExe.find_last_of(L'\\')) + L"\\ggml-vulkan.dll");
    if (st == llm::State::Failed && g->lastState == llm::State::Starting && vulkan && !g->safeVulkan) {
        g->safeVulkan = true;
        loadModel();
        st = g->engine.state();
    }
    g->lastState = st;
    if (g->readyTime > 0 && now - g->readyTime > 1.5) {  // measure once things settle
        g->readyTime = -1;
        nvgpu::Reading r = nvgpu::read(0);
        if (r.ok && g->vramBefore >= 0) g->measured = std::max(0.0, static_cast<double>(r.memUsed) - g->vramBefore);
    }
    if (now - g->gpuTime >= 1.0) {
        g->gpuTime = now;
        g->gpu = onGpu ? nvgpu::read(0) : nvgpu::Reading{};
    }
    if (now - g->histTime >= 0.5) {
        g->histTime = now;
        llm::GenStats gs = g->engine.stats();
        g->tpsHist.push(g->engine.busy() ? static_cast<float>(gs.tokensPerSec) : 0.0f);
        g->gpuHist.push(g->gpu.ok ? g->gpu.load : 0.0f);
    }
}

void AppFrame() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(22), S(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), S(11)));
    ImGui::Begin("BRUTE//LLM", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);
    float avail = ImGui::GetContentRegionAvail().x;
    header(avail - cardShadow());
    downloadBar(avail - cardShadow());
    float h = ImGui::GetContentRegionAvail().y - cardChrome() - S(2);
    float gap = S(22);
    float leftW = std::floor(avail * 0.22f), rightW = std::floor(avail * 0.24f);
    float midW = avail - leftW - rightW - 2 * gap;
    modelCard(leftW - cardShadow(), h);
    ImGui::SameLine(0, gap);
    if (g->view == 0) chatCard(midW - cardShadow(), h);
    else if (g->view == 2) compareCard(midW - cardShadow(), h);
    else findCard(midW - cardShadow(), h);
    ImGui::SameLine(0, gap);
    liveCard(rightW - cardShadow(), h);
    ImGui::End();
    ImGui::PopStyleVar(3);
}

void AppAfterFrame() {
    if (g->fontsDirty) {  // fonts can only change between frames
        g->fontsDirty = false;
        applyFonts();
    }
}

void AppShutdown() {
    saveSettingsIfChanged();
    g->engine.stop();
    g->engineB.stop();
    g->sampler.stop();
    nvgpu::shutdown();
    delete g;
    g = nullptr;
}

float AppBackgroundColor(int channel) {
    Color c = ui::GetTheme().background;
    return (channel == 0 ? c.r : channel == 1 ? c.g : c.b) / 255.0f;
}
