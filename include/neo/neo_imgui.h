// Neo adapter for Dear ImGui.
//
// Gives you neo-brutalist widgets that work like normal ImGui widgets:
//
//     neo::imgui::SetTheme(neo::Theme::light());
//     ...
//     if (neo::imgui::Button("Save")) save();
//     neo::imgui::Checkbox("Autosave", &autosave);
//
// They mix freely with ImGui's own widgets, and SetTheme() also restyles
// those so the whole window matches.
//
// Requires Dear ImGui 1.92 or newer. Uses only ImGui's public API, so it
// works with any ImGui backend (DirectX, OpenGL, Vulkan, Metal, SDL, GLFW...).

#pragma once

#include <cmath>
#include <string>
#include <vector>

#include "imgui.h"
#include "neo/neo_core.h"
#include "neo/neo_text.h"

namespace neo::imgui {

// ---------------------------------------------------------------------------
// Painter: neo's drawing calls mapped onto an ImDrawList.
// You can also use it directly to draw your own neo-style shapes.
// ---------------------------------------------------------------------------

class ImGuiPainter final : public neo::Painter {
public:
    explicit ImGuiPainter(ImDrawList* drawList = nullptr);  // nullptr = current window

    void fillRect(const Rect& r, Color c, float rounding) override;
    void strokeRect(const Rect& r, Color c, float thickness, float rounding) override;
    void fillCircle(Vec2 center, float radius, Color c) override;
    void polyline(const Vec2* points, int count, Color c, float thickness) override;
    void text(Vec2 topLeft, const char* s, const char* end, Color c, float size,
              FontRole role) override;
    Vec2 measureText(const char* s, const char* end, float size, FontRole role) override;
    void pushClip(const Rect& r) override;
    void popClip() override;

private:
    ImDrawList* dl_;
};

ImU32 ToImU32(Color c);
ImVec4 ToImVec4(Color c);

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

// Sets the theme used by every neo widget, and restyles ImGui's own widgets
// and windows to match. Call once at startup, or any time to switch themes.
void SetTheme(const Theme& theme);
const Theme& GetTheme();

// Fonts for normal text and for headings/card titles. nullptr = current font.
// Any size works: neo asks ImGui for the size it needs.
void SetFonts(ImFont* body, ImFont* heading);

// Every font role (see FontRole). nullptr entries fall back to body.
struct FontSet {
    ImFont* body = nullptr;            // UI labels
    ImFont* heading = nullptr;         // card titles, big numbers
    ImFont* text = nullptr;            // reading text (Markdown), regular weight
    ImFont* textBold = nullptr;
    ImFont* textItalic = nullptr;
    ImFont* textBoldItalic = nullptr;
    ImFont* mono = nullptr;            // code
};
void SetFonts(const FontSet& fonts);
ImFont* GetFont(FontRole role);

#ifdef _WIN32
// Loads Windows' own fonts for every role: Segoe UI (bold for the UI, black
// for headings, regular/bold/italic for reading) and Consolas for code, with
// symbol, emoji and Chinese/Japanese fallbacks merged in (each file read once).
// Call after ImGui::CreateContext, outside a frame (before the first one, or
// between frames to change fonts: the previous set is removed). Empty entries
// in `files` use the defaults. Returns the set it also passed to SetFonts.
struct FontFiles {
    std::string body, heading, text, textBold, textItalic, textBoldItalic, mono;  // full paths
};
FontSet LoadWindowsFonts(const FontFiles& files = {});

// Installed font families (scalable ones), from the registry, sorted by name.
struct FontFamily {
    std::string name;                 // "Segoe UI"
    std::vector<std::string> styles;  // "Regular", "Bold", "Italic", "Semibold"...
    std::vector<std::string> paths;   // file for each style
    // File for the first style of `wanted` the family has, else Regular, else any.
    std::string path(const std::vector<std::string>& wanted) const;
};
std::vector<FontFamily> ListWindowsFonts();
#endif

// Like ImGui::BeginDisabled, but neo widgets also switch to their disabled look.
void BeginDisabled(bool disabled = true);
void EndDisabled();

// ---------------------------------------------------------------------------
// Widgets. Like ImGui: return true when clicked / changed.
// Labels support ImGui's "##id" suffix to hide part of the label.
// Width 0 = automatic; negative width = fill the available width.
// ---------------------------------------------------------------------------

bool Button(const char* label, const ImVec2& size = ImVec2(0, 0));
bool Button(const char* label, Color fill, const ImVec2& size = ImVec2(0, 0));

bool Checkbox(const char* label, bool* value);
bool RadioButton(const char* label, int* current, int value);
bool Toggle(const char* label, bool* value);
bool Toggle(const char* label, bool* value, Color onColor);

// The label (if any) is shown above the slider, with the value on the right.
bool SliderFloat(const char* label, float* value, float min, float max,
                 const char* format = "%.1f", float width = 0.0f);
bool SliderInt(const char* label, int* value, int min, int max, const char* format = "%d",
               float width = 0.0f);

// Rotary knob. Drag up/down (or use the mouse wheel) to change it; hold Shift
// for fine control; double-click to reset to `resetValue` (if not NAN).
// The caption below shows the label, and the value while hovered or dragged.
// With a hidden label ("##id") there is no caption and the value is shown in
// a tooltip instead.
// diameter 0 = theme default. fill transparent = theme primary.
bool Knob(const char* label, float* value, float min, float max, const char* format = "%.2f",
          float diameter = 0.0f, Color fill = Color{0, 0, 0, 0}, float resetValue = NAN);

// overlay: nullptr = show percentage, "" = no text.
void ProgressBar(float fraction, const char* overlay = nullptr, float width = 0.0f,
                 Color fill = Color{0, 0, 0, 0} /* transparent = theme primary */);

// The label (if any) is shown above the field. `hint` is shown when empty.
bool InputText(const char* label, char* buf, size_t bufSize, const char* hint = nullptr,
               float width = 0.0f, ImGuiInputTextFlags flags = 0);
bool InputText(const char* label, std::string* str, const char* hint = nullptr,
               float width = 0.0f, ImGuiInputTextFlags flags = 0);

// Cards group other widgets on a raised panel. Cards can be nested.
// width 0 = fill the available width.
void BeginCard(const char* title = nullptr, float width = 0.0f);
void BeginCard(const char* title, float width, Color headerFill);
void EndCard();

// Markdown (or plain text with style.markdown = false), wrapped to `width`
// (0 = available width). The text can be selected with the mouse (double-click
// for a word) and copied with Ctrl+C or the right-click menu; fenced code
// blocks get a COPY button. Returns the URL of a link the user clicked, or "".
// Layout is cached per id, so it's cheap to call every frame, even while the
// text grows (streaming).
std::string Markdown(const char* id, const std::string& text, float width = 0.0f,
                     const TextStyle& style = {});

void Badge(const char* text, Color fill);
void Heading(const char* text);
void Heading(const char* text, Color highlight);
void Divider();

}  // namespace neo::imgui
