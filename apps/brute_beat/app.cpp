// BRUTE//BEAT: a drum machine and bass synth built with Neo.
//
// The UI uses Neo two ways:
//  - ready-made widgets from neo::imgui (Button, Knob, Toggle, Card, Badge...)
//  - custom widgets (step cells, piano roll, pads, meters, scope, spectrum)
//    drawn with neo's core (drawBlock) through neo::imgui::ImGuiPainter, so
//    they share the exact same look.

#include "app.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "audio_win32.h"
#include "imgui.h"
#include "neo/neo_imgui.h"
#include "synth.h"

namespace ui = neo::imgui;
using neo::Color;
using neo::Rect;
using neo::Vec2;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kBands = 24;
constexpr int kFftSize = 2048;

const Color kTrackColors[beat::kTracks] = {
    Color::hex(0xFF5C5C), Color::hex(0xFFD23F), Color::hex(0xFF6B9D), Color::hex(0x74B9FF),
    Color::hex(0x7BE495), Color::hex(0xFFA552), Color::hex(0xB28DFF)};
const ImGuiKey kDrumKeys[beat::kDrums] = {ImGuiKey_1, ImGuiKey_2, ImGuiKey_3,
                                          ImGuiKey_4, ImGuiKey_5, ImGuiKey_6};
const ImGuiKey kBassKeys[8] = {ImGuiKey_A, ImGuiKey_S, ImGuiKey_D, ImGuiKey_F,
                               ImGuiKey_G, ImGuiKey_H, ImGuiKey_J, ImGuiKey_K};
const char* const kBassKeyNames = "ASDFGHJK";

struct UndoEntry {
    int pattern;
    beat::Pattern data;
};

struct AppState {
    std::mutex mutex;  // guards song + engine (shared with the audio thread)
    beat::Song song = beat::defaultSong();
    beat::Engine engine{static_cast<float>(kSampleRate)};
    AudioOut audio;
    bool audioOk = false;

    float dpi = 1.0f;
    bool dark = false;
    bool rec = false;
    std::vector<UndoEntry> undo;
    std::uint32_t seed = 0;

    // Click-and-drag painting across cells.
    bool painting = false;
    bool paintBass = false;
    int paintRow = -1;
    int paintValue = 0;

    std::vector<double> taps;
    std::string toast;
    double toastTime = -100.0;
    bool exportRequested = false;

    std::array<float, kBands> bands{};
    std::array<float, kBands> peaks{};
    std::vector<float> scope = std::vector<float>(kFftSize);
};

AppState* g = nullptr;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

float S(float v) { return std::round(v * g->dpi); }  // scale a design pixel value
const neo::Theme& T() { return ui::GetTheme(); }
float lift() { return T().hoverLift; }
float shadow() { return T().shadowOffset; }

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

void applyTheme() { ui::SetTheme(makeTheme(g->dark, g->dpi)); }

void toast(const std::string& msg) {
    g->toast = msg;
    g->toastTime = ImGui::GetTime();
}

beat::Pattern& currentPattern() { return g->song.patterns[g->song.current]; }

void pushUndo() {
    g->undo.push_back({g->song.current, currentPattern()});
    if (g->undo.size() > 200) g->undo.erase(g->undo.begin());
}

void undo() {
    if (g->undo.empty()) {
        toast("Nothing to undo");
        return;
    }
    UndoEntry e = g->undo.back();
    g->undo.pop_back();
    g->song.patterns[e.pattern] = e.data;
    toast(std::string("Undo (pattern ") + static_cast<char>('A' + e.pattern) + ")");
}

std::uint64_t nowSample() { return g->engine.hearingNow(); }
int playStep() { return g->song.playing ? g->engine.stepAt(nowSample()) : -1; }

// 1 right after a track is triggered, fading to 0.
float flash(int track, float seconds = 0.09f) {
    float age = g->engine.secondsSinceTrigger(track, nowSample());
    return age < seconds * 4.0f ? std::exp(-age / seconds) : 0.0f;
}

void textAt(ui::ImGuiPainter& p, float x, float y, const char* s, Color c, float size,
            neo::FontRole role = neo::FontRole::Body) {
    p.text({std::round(x), std::round(y)}, s, nullptr, c, size, role);
}

Vec2 measure(ui::ImGuiPainter& p, const char* s, float size, neo::FontRole role = neo::FontRole::Body) {
    return p.measureText(s, nullptr, size, role);
}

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
    // Moves the ImGui cursor to the next slot of width w and item height ih.
    void place(float w, float ih) {
        ImGui::SetCursorScreenPos(ImVec2(x, y + std::round((h - ih) * 0.5f)));
        x += w + gap;
    }
    void skip(float w) { x += w; }
    void end() {
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::Dummy(ImVec2(std::max(1.0f, x - x0 - gap), h));
    }
};

float buttonItemH() { return T().controlHeight + lift() + shadow(); }
float knobItemH(float d, bool caption) {
    return d + (caption ? std::round(T().paddingY * 0.5f + T().fontSize * 0.78f) : 0.0f) + lift() + shadow();
}

// A neo button placed in a RowLayout, with a fixed width.
bool rowButton(RowLayout& row, const char* label, Color fill, float w, float h = 0.0f) {
    if (h <= 0.0f) h = T().controlHeight;
    row.place(w + lift() + shadow(), h + lift() + shadow());
    return ui::Button(label, fill, ImVec2(w, h));
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void togglePlay() {
    g->song.playing = !g->song.playing;
    if (!g->song.playing) g->song.queued = -1;
}

void selectPattern(int i) {
    if (g->song.playing && i != g->song.current) {
        g->song.queued = i;
        toast(std::string("Pattern ") + static_cast<char>('A' + i) + " queued for the next bar");
    } else {
        g->song.current = i;
        g->song.queued = -1;
    }
}

void hitDrum(int d) {
    g->engine.triggerDrum(d, 1.0f, g->song);
    int step = playStep();
    if (g->rec && step >= 0) {
        pushUndo();
        currentPattern().drums[d][step] = 1;
    }
}

void hitBass(int row) {
    g->engine.playBassNote(row, g->song);
    int step = playStep();
    if (g->rec && step >= 0) {
        pushUndo();
        currentPattern().bass[step] = static_cast<std::int8_t>(row);
    }
}

void tapTempo() {
    double now = ImGui::GetTime();
    if (!g->taps.empty() && now - g->taps.back() > 2.0) g->taps.clear();
    g->taps.push_back(now);
    if (g->taps.size() > 5) g->taps.erase(g->taps.begin());
    if (g->taps.size() >= 2) {
        double avg = (g->taps.back() - g->taps.front()) / (g->taps.size() - 1);
        g->song.bpm = static_cast<float>(std::min(200.0, std::max(60.0, 60.0 / avg)));
    }
}

void newGroove() {
    pushUndo();
    currentPattern() = beat::generatePattern(g->seed++ * 2654435761u + 17u);
    toast("Fresh groove generated");
}

void mutate() {
    pushUndo();
    beat::mutatePattern(currentPattern(), g->seed++ * 2246822519u + 3u);
    toast("Mutated");
}

void handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) togglePlay();
    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) undo();
        return;  // keep Ctrl+letter away from the instrument keys
    }
    for (int d = 0; d < beat::kDrums; ++d)
        if (ImGui::IsKeyPressed(kDrumKeys[d], false)) hitDrum(d);
    for (int r = 0; r < 8; ++r)
        if (ImGui::IsKeyPressed(kBassKeys[r], false)) hitBass(r);
    if (ImGui::IsKeyPressed(ImGuiKey_N, false)) newGroove();
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) mutate();
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) g->rec = !g->rec;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
        selectPattern((g->song.current + beat::kPatterns - 1) % beat::kPatterns);
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))
        selectPattern((g->song.current + 1) % beat::kPatterns);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) g->song.bpm = std::min(200.0f, std::round(g->song.bpm) + 1.0f);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) g->song.bpm = std::max(60.0f, std::round(g->song.bpm) - 1.0f);
}

// ---------------------------------------------------------------------------
// Custom widgets drawn with neo's core
// ---------------------------------------------------------------------------

// A clickable neo block (pads, track names). Returns true on press.
bool blockButton(const char* id, Rect r, Color fill, float extraPress, const char* label,
                 const char* hint, float labelSize) {
    const neo::Theme& t = T();
    ImGui::SetCursorScreenPos(ImVec2(r.x - lift(), r.y - lift()));
    ImGui::InvisibleButton(id, ImVec2(r.w + lift() + shadow(), r.h + lift() + shadow()));
    bool pressed = ImGui::IsItemActivated();
    neo::WidgetState s;
    s.hover = ImGui::IsItemHovered() ? 1.0f : 0.0f;
    s.press = std::max(ImGui::IsItemActive() ? 1.0f : 0.0f, extraPress);
    ui::ImGuiPainter p;
    Rect face = neo::drawBlock(p, t, r, fill, shadow(), s, t.rounding);
    Color ink = neo::readableText(t, fill);
    if (label) {
        Vec2 m = measure(p, label, labelSize, neo::FontRole::Heading);
        textAt(p, face.center().x - m.x * 0.5f, face.center().y - m.y * 0.5f, label, ink, labelSize,
               neo::FontRole::Heading);
    }
    if (hint) {
        float hs = std::round(t.fontSize * 0.7f);
        textAt(p, face.x + t.borderWidth + S(5), face.y + t.borderWidth + S(2), hint, ink, hs);
    }
    return pressed;
}

// Vertical level meter.
void meterV(Rect r, float level, Color fill) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    Rect face = neo::drawBlock(p, t, r, t.track, 0.0f, neo::WidgetState{}, 0.0f);
    Rect in = face.inset(t.borderWidth);
    float v = std::min(1.0f, std::sqrt(level) * 1.1f);
    float h = std::round(in.h * v);
    p.fillRect({in.x, in.bottom() - h, in.w, h}, fill, 0.0f);
}

// One cell of the drum grid. Left click toggles, right click toggles accent,
// dragging paints the same value across the row.
void stepCell(int row, int step, Rect r, Color color, int playing) {
    const neo::Theme& t = T();
    std::uint8_t& v = currentPattern().drums[row][step];
    ImGui::PushID(step);
    ImGui::SetCursorScreenPos(ImVec2(r.x - lift(), r.y - lift()));
    ImGui::InvisibleButton("##cell", ImVec2(r.w + lift() + shadow(), r.h + lift() + shadow()),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    if (ImGui::IsItemActivated()) {
        pushUndo();
        bool right = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        g->paintValue = right ? (v == 2 ? 1 : 2) : (v ? 0 : 1);
        g->painting = true;
        g->paintBass = false;
        g->paintRow = row;
        v = static_cast<std::uint8_t>(g->paintValue);
        if (v && !g->song.playing) g->engine.triggerDrum(row, v == 2 ? 1.0f : 0.68f, g->song);
    } else if (g->painting && !g->paintBass && g->paintRow == row &&
               ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        v = static_cast<std::uint8_t>(g->paintValue);
    }
    bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    ImGui::PopID();

    bool isPlayhead = step == playing;
    bool groupTint = (step / 4) % 2 == 1;
    Color fill = v ? color : (groupTint ? t.track : t.surface);
    if (isPlayhead && !v) fill = fill.mix(t.primary, 0.55f);

    neo::WidgetState s;
    s.hover = hovered ? 1.0f : 0.0f;
    // The playhead physically presses the cells it plays.
    if (isPlayhead && v) s.press = std::max(flash(row, 0.12f), 0.0f);
    ui::ImGuiPainter p;
    float sh = v ? shadow() : std::round(shadow() * 0.5f);
    Rect face = neo::drawBlock(p, t, r, fill, sh, s, t.rounding);
    if (v == 2) {  // accent: a bold dot
        Color ink = neo::readableText(t, fill);
        p.fillCircle(face.center(), std::max(2.5f, face.w * 0.14f), ink);
    }
}

// Iterative radix-2 FFT, in place.
void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        float ang = -6.28318530718f / static_cast<float>(len);
        std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (size_t k = 0; k < len / 2; ++k) {
                std::complex<float> u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Sections
// ---------------------------------------------------------------------------

struct GridGeometry {
    float nameW, btnW, cellW, cellH, cellGap, groupGap, knobD, knobGap, meterW, gap;
    float cellsX(float rowX) const { return rowX + nameW + gap + 2 * (btnW + gap); }
    float cellX(float rowX, int i) const {
        return cellsX(rowX) + i * (cellW + cellGap) + (i / 4) * groupGap;
    }
    float cellsEnd(float rowX) const { return cellX(rowX, beat::kSteps - 1) + cellW; }
};

GridGeometry gridFor(float contentW) {
    GridGeometry gg;
    gg.gap = S(10);
    gg.nameW = S(104);
    gg.btnW = S(30);
    gg.cellGap = S(6);
    gg.groupGap = S(8);
    gg.knobD = S(34);
    gg.knobGap = S(10);
    gg.meterW = S(12);
    float fixed = gg.nameW + gg.gap + 2 * (gg.btnW + gg.gap) + 15 * gg.cellGap + 3 * gg.groupGap +
                  gg.gap + 3 * (gg.knobD + gg.knobGap) + gg.meterW + shadow();
    gg.cellW = std::floor(std::min(S(54), std::max(S(18), (contentW - fixed) / beat::kSteps)));
    gg.cellH = std::round(std::min(gg.cellW * 0.86f, S(38)));
    return gg;
}

// The app logo, on the same 64-unit grid as tools/make_logos.ps1 (which makes
// the .ico), drawn in the theme's ink and shadow colors: a yellow tile with
// three equalizer bars.
void drawLogo(ui::ImGuiPainter& p, float x, float y, float size) {
    const neo::Theme& t = T();
    float s = size / 64.0f;
    auto grid = [&](float gx, float gy, float gw, float gh) { return neo::snap(Rect{x + gx * s, y + gy * s, gw * s, gh * s}); };
    auto block = [&](Rect r, Color fill, float border, float shadowUnits) {
        if (shadowUnits > 0.0f) p.fillRect(neo::snap(r.offset(shadowUnits * s, shadowUnits * s)), t.shadow, 0.0f);
        p.fillRect(r, t.border, 0.0f);
        p.fillRect(r.inset(std::max(1.0f, std::round(border * s))), fill, 0.0f);
    };
    block(grid(2, 2, 54, 54), kTrackColors[1], 4, 6);
    block(grid(10, 31, 10, 17), kTrackColors[0], 3, 0);
    block(grid(24, 13, 10, 35), kTrackColors[2], 3, 0);
    block(grid(38, 22, 10, 26), kTrackColors[3], 3, 0);
}

void header(float width) {
    const neo::Theme& t = T();
    ui::BeginCard(nullptr, width);
    ui::ImGuiPainter p;

    float knobD = S(36);
    float rowH = knobItemH(knobD, true);
    RowLayout row(rowH, t.spacing);

    // Logo.
    {
        float ls = S(44);
        row.place(ls, ls);
        ImVec2 c = ImGui::GetCursorScreenPos();
        drawLogo(p, c.x, c.y, ls);
        ImGui::Dummy(ImVec2(ls, ls));
    }

    // Title.
    Vec2 tm = measure(p, "BRUTE//BEAT", t.headingSize, neo::FontRole::Heading);
    row.place(tm.x + S(6), tm.y);
    ui::Heading("BRUTE//BEAT", t.primary);
    row.skip(S(14));

    // Transport.
    if (rowButton(row, g->song.playing ? "STOP" : "PLAY", g->song.playing ? t.danger : t.success, S(96)))
        togglePlay();
    if (rowButton(row, "REC", g->rec ? t.danger : t.surface, S(64))) g->rec = !g->rec;
    row.skip(S(6));

    row.place(knobD + lift() + shadow() + S(6), rowH);
    ui::Knob("BPM", &g->song.bpm, 60.0f, 200.0f, "%.0f", knobD, t.primary, 122.0f);

    // Big BPM readout.
    {
        char bpm[16];
        std::snprintf(bpm, sizeof bpm, "%.0f", g->song.bpm);
        float size = std::round(t.headingSize * 1.05f);
        Vec2 m = measure(p, "000", size, neo::FontRole::Heading);
        row.place(m.x + S(4), m.y);
        ImVec2 at = ImGui::GetCursorScreenPos();
        Vec2 bm = measure(p, bpm, size, neo::FontRole::Heading);
        textAt(p, at.x + m.x - bm.x, at.y, bpm, t.text, size, neo::FontRole::Heading);
        ImGui::Dummy(ImVec2(m.x, m.y));
    }

    row.place(knobD + lift() + shadow() + S(14), rowH);
    ui::Knob("SWING", &g->song.swing, 0.0f, 0.5f, "%.2f", knobD, t.accent, 0.1f);
    if (rowButton(row, "TAP", t.surface, S(56))) tapTempo();
    row.skip(S(14));

    // Pattern slots.
    for (int i = 0; i < beat::kPatterns; ++i) {
        char label[16];
        std::snprintf(label, sizeof label, "%c##pat", 'A' + i);
        bool queuedBlink = g->song.queued == i && std::fmod(ImGui::GetTime(), 0.5) < 0.25;
        Color fill = g->song.current == i ? t.primary : (queuedBlink ? t.warning : t.surface);
        if (rowButton(row, label, fill, S(38))) selectPattern(i);
    }
    if (rowButton(row, "DUP", t.surface, S(56))) {
        int dst = (g->song.current + 1) % beat::kPatterns;
        g->song.patterns[dst] = currentPattern();
        toast(std::string("Copied ") + static_cast<char>('A' + g->song.current) + " to " +
              static_cast<char>('A' + dst));
    }
    row.skip(S(14));

    if (rowButton(row, "EXPORT WAV", t.success, S(124))) g->exportRequested = true;
    row.skip(S(10));

    float toggleH = t.checkSize + lift() + shadow();
    row.place(S(110), toggleH);
    if (ui::Toggle("DARK", &g->dark, t.secondary)) applyTheme();
    row.end();
    ui::EndCard();
}

void sequencer(float width) {
    const neo::Theme& t = T();
    char title[96];
    std::snprintf(title, sizeof title, "STEP SEQUENCER  /  PATTERN %c%s", 'A' + g->song.current,
                  g->song.queued >= 0 ? "  >  NEXT BAR: " : "");
    std::string titleStr = title;
    if (g->song.queued >= 0) titleStr += static_cast<char>('A' + g->song.queued);
    ui::BeginCard(titleStr.c_str(), width, t.primary);
    ui::ImGuiPainter p;

    float contentW = width - 2.0f * (t.borderWidth + t.paddingX);
    GridGeometry gg = gridFor(contentW);
    int playing = playStep();

    // Presets row.
    {
        float bh = S(30);
        RowLayout row(bh + lift() + shadow(), S(8));
        float ls = std::round(t.fontSize * 0.8f);
        Vec2 lm = measure(p, "PRESETS", ls);
        row.place(lm.x, lm.y);
        ImVec2 at = ImGui::GetCursorScreenPos();
        textAt(p, at.x, at.y, "PRESETS", t.textMuted, ls);
        ImGui::Dummy(ImVec2(lm.x, lm.y));
        for (int i = 0; i < beat::kPresets; ++i) {
            if (rowButton(row, beat::kPresetNames[i], t.surface, S(92), bh)) {
                pushUndo();
                currentPattern() = beat::presetPattern(i);
                toast(std::string("Loaded preset ") + beat::kPresetNames[i]);
            }
        }
        row.skip(S(18));
        if (rowButton(row, "NEW GROOVE", t.accent, S(118), bh)) newGroove();
        if (rowButton(row, "MUTATE", t.secondary, S(84), bh)) mutate();
        if (rowButton(row, "UNDO", t.surface, S(64), bh)) undo();
        if (rowButton(row, "CLEAR", t.surface, S(64), bh)) {
            pushUndo();
            currentPattern() = beat::Pattern();
            toast("Pattern cleared (Ctrl+Z to undo)");
        }
        row.end();
    }

    // Column headers: step numbers, playhead marker, knob labels.
    float rowX = ImGui::GetCursorScreenPos().x;
    float y = ImGui::GetCursorScreenPos().y + S(4);
    float hs = std::round(t.fontSize * 0.72f);
    for (int i = 0; i < beat::kSteps; ++i) {
        char n[4];
        std::snprintf(n, sizeof n, "%d", i + 1);
        Vec2 m = measure(p, n, hs);
        float cx = gg.cellX(rowX, i) + gg.cellW * 0.5f;
        if (i == playing) {
            p.fillRect(neo::snap({gg.cellX(rowX, i), y - S(2), gg.cellW, m.y + S(4)}), t.border, 0.0f);
            textAt(p, cx - m.x * 0.5f, y, n, t.background, hs);
        } else {
            textAt(p, cx - m.x * 0.5f, y, n, i % 4 == 0 ? t.text : t.textMuted, hs);
        }
    }
    const char* knobNames[3] = {"VOL", "TUNE", "DECAY"};
    float knobsX = gg.cellsEnd(rowX) + gg.gap + shadow();
    for (int k = 0; k < 3; ++k) {
        Vec2 m = measure(p, knobNames[k], hs);
        float cx = knobsX + k * (gg.knobD + gg.knobGap) + gg.knobD * 0.5f + lift();
        textAt(p, cx - m.x * 0.5f, y, knobNames[k], t.textMuted, hs);
    }
    y += hs + S(12);

    // Track rows.
    float rowGap = shadow() + S(4);
    for (int d = 0; d < beat::kDrums; ++d) {
        ImGui::PushID(d);
        Color color = kTrackColors[d];
        beat::TrackParams& tr = g->song.tracks[d];
        float x = rowX;

        char hint[4];
        std::snprintf(hint, sizeof hint, "%d", d + 1);
        if (blockButton("##name", {x, y, gg.nameW, gg.cellH}, color, flash(d, 0.08f), beat::kDrumNames[d],
                        hint, std::round(t.fontSize * 0.9f)))
            hitDrum(d);
        x += gg.nameW + gg.gap;

        ImGui::SetCursorScreenPos(ImVec2(x - lift(), y - lift()));
        if (ui::Button("M##mute", tr.mute ? t.danger : t.surface, ImVec2(gg.btnW, gg.cellH))) tr.mute = !tr.mute;
        x += gg.btnW + gg.gap;
        ImGui::SetCursorScreenPos(ImVec2(x - lift(), y - lift()));
        if (ui::Button("S##solo", tr.solo ? t.primary : t.surface, ImVec2(gg.btnW, gg.cellH))) tr.solo = !tr.solo;

        for (int i = 0; i < beat::kSteps; ++i)
            stepCell(d, i, {gg.cellX(rowX, i), y, gg.cellW, gg.cellH}, color, playing);

        float kx = knobsX;
        float ky = y + std::round((gg.cellH - gg.knobD) * 0.5f) - lift();
        ImGui::SetCursorScreenPos(ImVec2(kx, ky));
        ui::Knob("##vol", &tr.volume, 0.0f, 1.0f, "Volume %.2f", gg.knobD, color, 0.8f);
        ImGui::SetCursorScreenPos(ImVec2(kx + gg.knobD + gg.knobGap, ky));
        ui::Knob("##tune", &tr.tune, -12.0f, 12.0f, "Tune %+.1f st", gg.knobD, color, 0.0f);
        ImGui::SetCursorScreenPos(ImVec2(kx + 2 * (gg.knobD + gg.knobGap), ky));
        ui::Knob("##decay", &tr.decay, 0.0f, 1.0f, "Decay %.2f", gg.knobD, color, 0.5f);

        float mx = kx + 3 * (gg.knobD + gg.knobGap) + lift();
        meterV({mx, y, gg.meterW, gg.cellH}, g->engine.level(d), color);

        ImGui::PopID();
        y += gg.cellH + rowGap;
    }
    ImGui::SetCursorScreenPos(ImVec2(rowX, ImGui::GetCursorScreenPos().y));
    ImGui::Dummy(ImVec2(contentW, y - ImGui::GetCursorScreenPos().y - rowGap + shadow()));
    ui::EndCard();
}

void bassSynth(float width) {
    const neo::Theme& t = T();
    Color purple = kTrackColors[beat::kBassTrack];
    ui::BeginCard("BASS SYNTH  /  PIANO ROLL", width, purple);
    ui::ImGuiPainter p;
    beat::BassParams& b = g->song.bass;
    float contentW = width - 2.0f * (t.borderWidth + t.paddingX);
    GridGeometry gg = gridFor(contentW);
    int playing = playStep();
    beat::Pattern& pat = currentPattern();

    // Controls row: mute/solo, key, scale, octave, bassline tools.
    {
        float bh = S(28);
        RowLayout row(bh + lift() + shadow(), S(8));
        float ls = std::round(t.fontSize * 0.8f);
        // w > 0: a value display of fixed width, in full-contrast text.
        auto label = [&](const char* s, float w = 0.0f) {
            Vec2 m = measure(p, s, ls);
            float lw = w > 0 ? w : m.x;
            row.place(lw, m.y);
            ImVec2 at = ImGui::GetCursorScreenPos();
            textAt(p, at.x + (lw - m.x) * 0.5f, at.y, s, w > 0 ? t.text : t.textMuted, ls);
            ImGui::Dummy(ImVec2(lw, m.y));
        };
        if (rowButton(row, "M##bm", b.mute ? t.danger : t.surface, gg.btnW, bh)) b.mute = !b.mute;
        if (rowButton(row, "S##bs", b.solo ? t.primary : t.surface, gg.btnW, bh)) b.solo = !b.solo;
        row.skip(S(8));
        label("KEY");
        if (rowButton(row, "<##key", t.surface, S(28), bh)) b.root = (b.root + 11) % 12;
        label(beat::kNoteNames[b.root], S(30));
        if (rowButton(row, ">##key", t.surface, S(28), bh)) b.root = (b.root + 1) % 12;
        row.skip(S(8));
        label("SCALE");
        if (rowButton(row, "<##scale", t.surface, S(28), bh)) b.scale = (b.scale + beat::kScales - 1) % beat::kScales;
        label(beat::kScaleNames[b.scale], S(100));
        if (rowButton(row, ">##scale", t.surface, S(28), bh)) b.scale = (b.scale + 1) % beat::kScales;
        row.skip(S(8));
        label("OCT");
        if (rowButton(row, "-##oct", t.surface, S(28), bh)) b.octave = std::max(-1, b.octave - 1);
        char oct[8];
        std::snprintf(oct, sizeof oct, "%+d", b.octave);
        label(oct, S(26));
        if (rowButton(row, "+##oct", t.surface, S(28), bh)) b.octave = std::min(1, b.octave + 1);
        row.skip(S(14));
        if (rowButton(row, "NEW BASSLINE", purple, S(128), bh)) {
            pushUndo();
            beat::Pattern fresh = beat::generatePattern(g->seed++ * 747796405u + 11u);
            pat.bass = fresh.bass;
            toast("New bassline");
        }
        if (rowButton(row, "CLEAR##bass", t.surface, S(70), bh)) {
            pushUndo();
            pat.bass.fill(-1);
        }
        row.end();
    }

    // Piano roll grid, aligned with the drum steps above.
    float rowX = ImGui::GetCursorScreenPos().x;
    float top = ImGui::GetCursorScreenPos().y + S(4);
    float rh = std::round(std::max(S(13), gg.cellH * 0.4f));
    float rgap = S(2);
    const int scaleCount = b.scale == 0 ? 5 : 7;
    float gridX0 = gg.cellsX(rowX) - S(4);
    float gridX1 = gg.cellsEnd(rowX) + S(4);
    float gridH = beat::kBassRows * (rh + rgap) - rgap;

    // Background: root rows tinted, the playhead column highlighted.
    p.fillRect({gridX0, top - S(4), gridX1 - gridX0, gridH + S(8)}, t.track.mix(t.surface, 0.4f), 0.0f);
    for (int r = 0; r < beat::kBassRows; ++r) {
        float ry = top + (beat::kBassRows - 1 - r) * (rh + rgap);
        if (r % scaleCount == 0) p.fillRect({gridX0, ry, gridX1 - gridX0, rh}, purple.withAlpha(60), 0.0f);
        int midi = beat::bassRowToMidi(b, r);
        std::string name = beat::midiName(midi);
        float ls = std::round(t.fontSize * 0.72f);
        Vec2 m = measure(p, name.c_str(), ls);
        textAt(p, gridX0 - S(10) - m.x, ry + (rh - m.y) * 0.5f, name.c_str(),
               r % scaleCount == 0 ? t.text : t.textMuted, ls);
    }
    if (playing >= 0) {
        p.fillRect({gg.cellX(rowX, playing) - S(2), top - S(4), gg.cellW + S(4), gridH + S(8)},
                   t.primary.withAlpha(110), 0.0f);
    }
    p.strokeRect({gridX0, top - S(4), gridX1 - gridX0, gridH + S(8)}, t.border, t.borderWidth * 0.67f, 0.0f);

    for (int i = 0; i < beat::kSteps; ++i) {
        for (int r = 0; r < beat::kBassRows; ++r) {
            Rect cell{gg.cellX(rowX, i), top + (beat::kBassRows - 1 - r) * (rh + rgap), gg.cellW, rh};
            ImGui::PushID(i * 64 + r);
            ImGui::SetCursorScreenPos(ImVec2(cell.x, cell.y));
            ImGui::InvisibleButton("##note", ImVec2(cell.w, cell.h));
            if (ImGui::IsItemActivated()) {
                pushUndo();
                g->painting = true;
                g->paintBass = true;
                if (pat.bass[i] == r) {
                    g->paintValue = -1;
                    pat.bass[i] = -1;
                } else {
                    g->paintValue = 1;
                    pat.bass[i] = static_cast<std::int8_t>(r);
                    if (!g->song.playing) g->engine.playBassNote(r, g->song);
                }
            } else if (g->painting && g->paintBass &&
                       ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                if (g->paintValue < 0 && pat.bass[i] == r) pat.bass[i] = -1;
                if (g->paintValue > 0 && pat.bass[i] != r) pat.bass[i] = static_cast<std::int8_t>(r);
            }
            bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            ImGui::PopID();

            if (pat.bass[i] == r) {
                neo::WidgetState s;
                s.hover = hovered ? 1.0f : 0.0f;
                if (i == playing) s.press = flash(beat::kBassTrack, 0.12f);
                neo::drawBlock(p, t, cell, purple, std::max(2.0f, std::round(shadow() * 0.6f)), s, 0.0f);
            } else if (hovered) {
                p.strokeRect(cell, t.border, std::max(2.0f, t.borderWidth * 0.67f), 0.0f);
            }
        }
    }

    // Synth knobs on the left (under the track names), two rows of three,
    // leaving room for the note labels next to the grid.
    float labelRoom = S(40);
    float colW = std::floor((gridX0 - labelRoom - rowX) / 3.0f);
    float kd = std::min(S(38), colW - lift() - shadow() - S(4));
    struct K { const char* name; float* v; float min, max; const char* fmt; float reset; };
    K knobs[6] = {{"CUTOFF", &b.cutoff, 0, 1, "%.2f", 0.32f}, {"RESO", &b.resonance, 0, 1, "%.2f", 0.55f},
                  {"ENV", &b.envAmount, 0, 1, "%.2f", 0.6f},  {"DECAY", &b.decay, 0, 1, "%.2f", 0.35f},
                  {"GLIDE", &b.glide, 0, 1, "%.2f", 0.12f},   {"VOL", &b.volume, 0, 1, "%.2f", 0.75f}};
    float kh = knobItemH(kd, true);
    for (int k = 0; k < 6; ++k) {
        int c = k % 3, rr = k / 3;
        float kw = neo::knobSize(p, t, kd, knobs[k].name).x;
        ImGui::SetCursorScreenPos(ImVec2(rowX + c * colW + std::round((colW - kw - lift() - shadow()) * 0.5f),
                                         top + rr * (kh + S(10))));
        ui::Knob(knobs[k].name, knobs[k].v, knobs[k].min, knobs[k].max, knobs[k].fmt, kd, purple, knobs[k].reset);
    }

    // Level meter in the same column as the drum meters.
    float meterX = gg.cellsEnd(rowX) + gg.gap + shadow() + 3 * (gg.knobD + gg.knobGap) + lift();
    meterV({meterX, top - S(4), gg.meterW, gridH + S(8)}, g->engine.level(beat::kBassTrack), purple);

    ImGui::SetCursorScreenPos(ImVec2(rowX, top));
    ImGui::Dummy(ImVec2(contentW, std::max(gridH + S(8), 2 * (kh + S(10)))));
    ui::EndCard();
}

void scopeAndSpectrum(float width) {
    const neo::Theme& t = T();
    ui::BeginCard("OSCILLOSCOPE  /  SPECTRUM", width, kTrackColors[3]);
    ui::ImGuiPainter p;
    float contentW = width - 2.0f * (t.borderWidth + t.paddingX);
    float h = S(124);
    float gapX = S(16);
    float halfW = std::floor((contentW - gapX) * 0.5f);
    ImVec2 origin = ImGui::GetCursorScreenPos();
    g->engine.copyScope(g->scope.data(), kFftSize);

    // Oscilloscope (left) with a rising-edge trigger so the wave stands still.
    {
        ImVec2 at = origin;
        Rect r{at.x, at.y, halfW - shadow(), h};
        Rect face = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f);
        Rect in = face.inset(t.borderWidth + S(4));
        for (int k = 1; k < 4; ++k)
            p.fillRect({in.x, std::round(in.y + in.h * k / 4.0f), in.w, 1.0f}, t.track, 0.0f);
        int start = 0;
        for (int i = kFftSize / 2; i > 1; --i)
            if (g->scope[i - 1] < 0.0f && g->scope[i] >= 0.0f) { start = i; break; }
        const int span = 700;
        if (start + span > kFftSize) start = kFftSize - span;
        const int points = std::min(140, static_cast<int>(in.w / S(2)));
        std::vector<Vec2> pts(points);
        for (int k = 0; k < points; ++k) {
            float v = g->scope[start + k * span / points];
            pts[k] = {in.x + in.w * k / (points - 1), in.center().y - std::max(-1.0f, std::min(1.0f, v)) * in.h * 0.48f};
        }
        p.polyline(pts.data(), points, t.primary, S(7));
        p.polyline(pts.data(), points, t.text, S(2.5f));
    }

    // Spectrum (right): FFT of the last 2048 samples, grouped into log-spaced bands.
    {
        std::vector<std::complex<float>> buf(kFftSize);
        for (int i = 0; i < kFftSize; ++i) {
            float w = 0.5f - 0.5f * std::cos(6.28318530718f * i / (kFftSize - 1));
            buf[i] = {g->scope[i] * w, 0.0f};
        }
        fft(buf);
        float dt = ImGui::GetIO().DeltaTime;
        for (int bnd = 0; bnd < kBands; ++bnd) {
            float f0 = 40.0f * std::pow(400.0f, static_cast<float>(bnd) / kBands);
            float f1 = 40.0f * std::pow(400.0f, static_cast<float>(bnd + 1) / kBands);
            int i0 = std::max(1, static_cast<int>(f0 * kFftSize / kSampleRate));
            int i1 = std::max(i0 + 1, static_cast<int>(f1 * kFftSize / kSampleRate));
            float mag = 0.0f;
            for (int i = i0; i < i1 && i < kFftSize / 2; ++i) mag = std::max(mag, std::abs(buf[i]));
            float db = 20.0f * std::log10(mag / (kFftSize * 0.25f) + 1e-6f);
            float v = std::min(1.0f, std::max(0.0f, (db + 60.0f) / 60.0f));
            g->bands[bnd] = std::max(v, g->bands[bnd] - dt * 1.8f);
            g->peaks[bnd] = std::max(g->bands[bnd], g->peaks[bnd] - dt * 0.35f);
        }

        Rect r{origin.x + halfW + gapX, origin.y, halfW - shadow(), h};
        Rect face = neo::drawBlock(p, t, r, t.surface, shadow(), neo::WidgetState{}, 0.0f);
        Rect in = face.inset(t.borderWidth + S(4));
        float gap = S(2);
        float bw = std::floor((in.w - gap * (kBands - 1)) / kBands);
        float edge = std::max(1.0f, std::round(t.borderWidth * 0.6f));
        for (int bnd = 0; bnd < kBands; ++bnd) {
            float x = in.x + bnd * (bw + gap);
            float bh = std::round(in.h * g->bands[bnd]);
            float pos = static_cast<float>(bnd) / (kBands - 1) * (beat::kTracks - 1);
            int ci = std::min(static_cast<int>(pos), beat::kTracks - 2);
            Color c = kTrackColors[ci].mix(kTrackColors[ci + 1], pos - ci);
            if (bh >= 2 * edge + 1) {  // thin-bordered bar
                Rect bar{x, in.bottom() - bh, bw, bh};
                p.fillRect(bar, t.border, 0.0f);
                p.fillRect(bar.inset(edge), c, 0.0f);
            }
            float py = std::round(in.bottom() - in.h * g->peaks[bnd]);
            p.fillRect({x, py - S(3), bw, S(3)}, t.border, 0.0f);
        }
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(contentW, h + shadow()));
    ui::EndCard();
}

void pads(float width) {
    const neo::Theme& t = T();
    ui::BeginCard("PADS  /  KEYS 1-6 AND A-K", width, kTrackColors[2]);
    float contentW = width - 2.0f * (t.borderWidth + t.paddingX);
    ImVec2 at = ImGui::GetCursorScreenPos();
    float gap = S(12);
    float padW = std::floor((contentW - 2 * gap - shadow()) / 3.0f);
    float padH = S(56);
    for (int d = 0; d < beat::kDrums; ++d) {
        int c = d % 3, r = d / 3;
        Rect pr{at.x + lift() + c * (padW + gap), at.y + lift() + r * (padH + gap), padW, padH};
        char hint[4];
        std::snprintf(hint, sizeof hint, "%d", d + 1);
        ImGui::PushID(100 + d);
        if (blockButton("##pad", pr, kTrackColors[d], flash(d, 0.07f), beat::kDrumNames[d], hint,
                        std::round(t.fontSize * 1.05f)))
            hitDrum(d);
        ImGui::PopID();
    }
    float keysY = at.y + lift() + 2 * (padH + gap) + S(4);
    float kgap = S(8);
    float keyW = std::floor((contentW - 7 * kgap - shadow()) / 8.0f);
    float keyH = S(44);
    for (int k = 0; k < 8; ++k) {
        std::string note = beat::midiName(beat::bassRowToMidi(g->song.bass, k));
        char hint[2] = {kBassKeyNames[k], 0};
        ImGui::PushID(200 + k);
        Rect kr{at.x + lift() + k * (keyW + kgap), keysY, keyW, keyH};
        if (blockButton("##key", kr, k == 0 ? kTrackColors[beat::kBassTrack] : kTrackColors[beat::kBassTrack].lighten(0.45f),
                        0.0f, note.c_str(), hint, std::round(t.fontSize * 0.85f)))
            hitBass(k);
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(contentW, keysY + keyH + shadow() - at.y));
    ui::EndCard();
}

void mixerFx(float width) {
    const neo::Theme& t = T();
    ui::BeginCard("MIXER  /  FX", width, kTrackColors[4]);
    ui::ImGuiPainter p;
    float contentW = width - 2.0f * (t.borderWidth + t.paddingX);
    beat::FxParams& fx = g->song.fx;
    float kd = S(44);
    float kh = knobItemH(kd, true);
    RowLayout row(kh, S(12));
    auto knob = [&](const char* name, float* v, float mn, float mx, const char* fmt, float reset, Color c) {
        row.place(std::max(kd, S(58)) + lift() + shadow(), kh);
        ui::Knob(name, v, mn, mx, fmt, kd, c, reset);
    };
    knob("DELAY", &fx.delayMix, 0, 1, "%.2f", 0.2f, kTrackColors[3]);
    knob("FEEDBK", &fx.delayFeedback, 0, 0.9f, "%.2f", 0.45f, kTrackColors[3]);
    {
        char label[24];
        std::snprintf(label, sizeof label, "%s##div", beat::kDelayNames[fx.delayDivision]);
        if (rowButton(row, label, t.surface, S(64))) fx.delayDivision = (fx.delayDivision + 1) % 4;
    }
    knob("DRIVE", &fx.drive, 0, 1, "%.2f", 0.15f, kTrackColors[0]);
    knob("MASTER", &fx.master, 0, 1, "%.2f", 0.8f, kTrackColors[4]);
    row.end();

    // Output meter.
    ImVec2 at = ImGui::GetCursorScreenPos();
    float mh = S(22);
    Rect r{at.x, at.y + S(4), contentW - shadow(), mh};
    Rect face = neo::drawBlock(p, t, r, t.track, shadow(), neo::WidgetState{}, 0.0f);
    Rect in = face.inset(t.borderWidth);
    float lv = std::min(1.0f, g->engine.masterLevel());
    float w = std::round(in.w * lv);
    Color c = lv > 0.92f ? t.danger : (lv > 0.7f ? t.warning : t.success);
    p.fillRect({in.x, in.y, w, in.h}, c, 0.0f);
    float ls = std::round(t.fontSize * 0.75f);
    textAt(p, in.x + S(8), in.y + (in.h - ls) * 0.5f, "OUT", neo::readableText(t, w > S(40) ? c : t.track), ls);
    ImGui::Dummy(ImVec2(contentW, mh + shadow() + S(4)));
    ui::EndCard();
}

void statusBar(float width) {
    const neo::Theme& t = T();
    ui::ImGuiPainter p;
    float ls = std::round(t.fontSize * 0.8f);
    ImVec2 at = ImGui::GetCursorScreenPos();
    char audio[96];
    if (g->audioOk)
        std::snprintf(audio, sizeof audio, "AUDIO %d Hz  /  %d ms latency", kSampleRate,
                      g->audio.latencyFrames() * 1000 / kSampleRate);
    else
        std::snprintf(audio, sizeof audio, "NO AUDIO DEVICE FOUND");
    const char* keys =
        "SPACE play   1-6 drums   A-K bass   R rec   N new groove   M mutate   LEFT/RIGHT pattern   "
        "UP/DOWN tempo   CTRL+Z undo   right-click step = accent   drag = paint   double-click knob = reset";
    textAt(p, at.x, at.y, keys, t.textMuted, ls);
    Vec2 am = measure(p, audio, ls);
    textAt(p, at.x + width - am.x - shadow(), at.y, audio, g->audioOk ? t.textMuted : t.danger, ls);
    ImGui::Dummy(ImVec2(width, ls));
}

}  // namespace

// ---------------------------------------------------------------------------
// App entry points
// ---------------------------------------------------------------------------

const wchar_t* AppWindowTitle() { return L"BRUTE//BEAT  -  made with Neo"; }

// Flags: --dark, --play.
void AppInit(float dpiScale, int argc, char** argv) {
    g = new AppState();
    g->dpi = dpiScale;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dark") == 0) g->dark = true;
        if (std::strcmp(argv[i], "--play") == 0) g->song.playing = true;
    }
    g->seed = static_cast<std::uint32_t>(::GetTickCount());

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

    g->audioOk = g->audio.start(kSampleRate, 512, 4, [](float* out, int frames) {
        std::lock_guard<std::mutex> lock(g->mutex);
        g->engine.render(g->song, out, frames);
    });
    std::lock_guard<std::mutex> lock(g->mutex);
    g->engine.setOutputLatency(g->audioOk ? g->audio.latencyFrames() : 0);
}

void AppFrame() {
    std::lock_guard<std::mutex> lock(g->mutex);
    const neo::Theme& t = T();

    if (!ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1)) g->painting = false;
    handleShortcuts();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(22), S(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), S(11)));
    ImGui::Begin("BRUTE//BEAT", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

    float avail = ImGui::GetContentRegionAvail().x;
    float cardShadow = std::round(t.shadowOffset * 1.6f);
    header(avail - cardShadow);

    float gap = S(22);
    float leftW = std::floor(avail * 0.655f);
    float rightW = avail - leftW - gap;

    ImGui::BeginGroup();
    sequencer(leftW - cardShadow);
    bassSynth(leftW - cardShadow);
    ImGui::EndGroup();
    ImGui::SameLine(0, gap);
    ImGui::BeginGroup();
    scopeAndSpectrum(rightW - cardShadow);
    pads(rightW - cardShadow);
    mixerFx(rightW - cardShadow);
    ImGui::EndGroup();

    statusBar(avail);

    // Toast message, bottom-right, fading out.
    double age = ImGui::GetTime() - g->toastTime;
    if (age < 3.0 && !g->toast.empty()) {
        ui::ImGuiPainter p(ImGui::GetForegroundDrawList());
        float fs = t.fontSize;
        Vec2 m = measure(p, g->toast.c_str(), fs);
        float slide = static_cast<float>(std::min(1.0, age * 8.0));
        Rect r{vp->WorkPos.x + vp->WorkSize.x - m.x - S(60) - shadow(),
               vp->WorkPos.y + vp->WorkSize.y - S(80) + (1.0f - slide) * S(30), m.x + S(36), m.y + S(20)};
        Rect face = neo::drawBlock(p, t, r, t.primary, shadow(), neo::WidgetState{}, 0.0f);
        textAt(p, face.x + S(18), face.y + S(10), g->toast.c_str(), neo::readableText(t, t.primary), fs);
    }

    ImGui::End();
    ImGui::PopStyleVar(3);
}

void AppTick() {}

void AppAfterFrame() {
    if (!g->exportRequested) return;
    g->exportRequested = false;
    beat::Song copy;
    {
        std::lock_guard<std::mutex> lock(g->mutex);
        copy = g->song;
    }
    std::filesystem::path path = std::filesystem::absolute("brute_beat_export.wav");
    bool ok = beat::exportWav(copy, path.string(), 4);
    toast(ok ? "Saved 4 bars to " + path.string() : "Could not write " + path.string());
}

void AppShutdown() {
    g->audio.stop();
    delete g;
    g = nullptr;
}

float AppBackgroundColor(int channel) {
    Color c = ui::GetTheme().background;
    return (channel == 0 ? c.r : channel == 1 ? c.g : c.b) / 255.0f;
}
