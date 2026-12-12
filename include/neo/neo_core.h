// Neo: a neo-brutalist widget look for any C++ GUI toolkit.
//
// neo_core.h is the toolkit-independent part of the library. It knows the
// design (colors, thick borders, hard shadows, press animation) and how to
// draw every widget, but it never talks to a GUI toolkit directly. Instead it
// draws through the small `neo::Painter` interface below.
//
// To support a new toolkit (Qt, wxWidgets, SDL, ...) you write one adapter
// that implements `neo::Painter` with that toolkit's drawing calls, plus thin
// widget wrappers that feed input state into the draw functions here.
// See include/neo/neo_imgui.h for a complete adapter.
//
// No dependencies beyond the C++17 standard library.

#pragma once

#include <cstdint>

namespace neo {

// ---------------------------------------------------------------------------
// Basic types
// ---------------------------------------------------------------------------

struct Vec2 {
    float x = 0.0f, y = 0.0f;
};

struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;

    Rect offset(float dx, float dy) const { return {x + dx, y + dy, w, h}; }
    Rect expand(float d) const { return {x - d, y - d, w + 2.0f * d, h + 2.0f * d}; }
    Rect inset(float d) const { return expand(-d); }
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    Vec2 center() const { return {x + w * 0.5f, y + h * 0.5f}; }
};

struct Color {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;

    // Color::hex(0xFFD23F) -> opaque yellow.
    static constexpr Color hex(std::uint32_t rgb, std::uint8_t alpha = 255) {
        return {static_cast<std::uint8_t>((rgb >> 16) & 0xFF),
                static_cast<std::uint8_t>((rgb >> 8) & 0xFF),
                static_cast<std::uint8_t>(rgb & 0xFF), alpha};
    }
    constexpr Color withAlpha(std::uint8_t alpha) const { return {r, g, b, alpha}; }

    Color mix(Color other, float t) const;  // t = 0 -> this, t = 1 -> other
    Color lighten(float t) const { return mix(Color{255, 255, 255, a}, t); }
    Color darken(float t) const { return mix(Color{0, 0, 0, a}, t); }
};

// Which font an adapter should use for a piece of text. Body and Heading are
// the UI fonts (labels, titles); the Text* roles and Mono are for reading text
// (see neo_text.h). Adapters fall back to Body for roles they have no font for.
enum class FontRole { Body, Heading, Text, TextBold, TextItalic, TextBoldItalic, Mono };

// ---------------------------------------------------------------------------
// Theme: every color and size the look depends on
// ---------------------------------------------------------------------------

struct Theme {
    // Colors
    Color background;  // window / page background
    Color surface;     // cards, inputs, unchecked boxes
    Color text;        // text on background and surface
    Color textMuted;   // hints, secondary labels
    Color textOnFill;  // text on colored fills (buttons, badges)
    Color border;      // the thick outline
    Color shadow;      // the hard offset shadow
    Color primary;     // default button / checked / slider fill
    Color secondary;
    Color accent;
    Color success;
    Color warning;
    Color danger;
    Color track;       // empty part of sliders, toggles, progress bars
    Color disabled;    // fill of disabled widgets
    Color highlight;   // tint for hover, selection and title bars, mixed into surface

    // Sizes, in pixels
    float borderWidth = 3.0f;
    float shadowOffset = 5.0f;   // how far the hard shadow sits down-right
    float hoverLift = 2.0f;      // how far a hovered widget rises up-left
    float rounding = 0.0f;       // 0 = sharp corners (classic brutalism)
    float paddingX = 18.0f;
    float paddingY = 10.0f;
    float spacing = 14.0f;       // gap between a control and its label
    float fontSize = 18.0f;
    float headingSize = 30.0f;
    float controlHeight = 46.0f; // buttons, inputs
    float checkSize = 28.0f;     // checkbox / radio / toggle height
    float animSpeed = 18.0f;     // higher = snappier animations

    static Theme light();  // cream background, black ink, bright fills
    static Theme dark();   // near-black background, white ink, bright fills

    // Returns a copy with every size multiplied by `s` (for high-DPI screens).
    Theme scaled(float s) const;
};

// ---------------------------------------------------------------------------
// Painter: the only thing an adapter has to implement
// ---------------------------------------------------------------------------
//
// Coordinates are in pixels, origin top-left, y pointing down.
// strokeRect draws its border *inside* the rectangle.
// `end` (optional) marks the end of the string; nullptr means NUL-terminated.

class Painter {
public:
    virtual ~Painter() = default;

    virtual void fillRect(const Rect& r, Color c, float rounding) = 0;
    virtual void strokeRect(const Rect& r, Color c, float thickness, float rounding) = 0;
    virtual void fillCircle(Vec2 center, float radius, Color c) = 0;
    virtual void polyline(const Vec2* points, int count, Color c, float thickness) = 0;
    virtual void text(Vec2 topLeft, const char* s, const char* end, Color c, float size,
                      FontRole role) = 0;
    virtual Vec2 measureText(const char* s, const char* end, float size, FontRole role) = 0;

    // Optional: restrict drawing to a rectangle. Default does nothing.
    virtual void pushClip(const Rect&) {}
    virtual void popClip() {}
};

// ---------------------------------------------------------------------------
// Widget state, filled in by the adapter from its toolkit's input handling
// ---------------------------------------------------------------------------

struct WidgetState {
    float hover = 0.0f;     // 0..1, animated
    float press = 0.0f;     // 0..1, animated
    bool focused = false;   // keyboard focus is on this widget and should be shown
    bool disabled = false;
};

// Smoothly moves `current` toward `target`. Frame-rate independent.
float approach(float current, float target, float deltaSeconds, float speed);

// Rounds a rectangle to whole pixels so edges stay crisp.
Rect snap(const Rect& r);

// Picks theme.textOnFill or theme.text, whichever contrasts more with `fill`.
// Used for text on buttons, badges, card headers and progress bars.
Color readableText(const Theme& t, Color fill);

// ---------------------------------------------------------------------------
// Drawing functions: one per widget. Each takes the widget's *resting* rect,
// i.e. without the shadow. Adapters must reserve `theme.shadowOffset` extra
// pixels to the right and below, and `theme.hoverLift` above and to the left.
// ---------------------------------------------------------------------------

// The basic neo-brutalist block: hard shadow, border, fill. Everything else
// is built from this. `shadow` is the shadow offset to use (0 = flat).
// Returns the face rect where it was actually drawn (it moves on hover/press),
// so callers can place content such as labels on top of it.
Rect drawBlock(Painter& p, const Theme& t, const Rect& r, Color fill, float shadow,
               const WidgetState& s, float rounding);

Vec2 buttonSize(Painter& p, const Theme& t, const char* label);
void drawButton(Painter& p, const Theme& t, const Rect& r, const char* label, Color fill,
                const WidgetState& s);

// `box` is the square box; the label is drawn to its right.
// `checkAnim` animates 0 (unchecked) -> 1 (checked).
Vec2 checkboxSize(Painter& p, const Theme& t, const char* label);
void drawCheckbox(Painter& p, const Theme& t, const Rect& box, const char* label,
                  float checkAnim, const WidgetState& s);

Vec2 radioSize(Painter& p, const Theme& t, const char* label);
void drawRadio(Painter& p, const Theme& t, const Rect& box, const char* label, float selectAnim,
               const WidgetState& s);

// `track` is the toggle's pill; `onAnim` animates 0 (off) -> 1 (on).
Vec2 toggleSize(Painter& p, const Theme& t, const char* label);
void drawToggle(Painter& p, const Theme& t, const Rect& track, const char* label, float onAnim,
                Color onColor, const WidgetState& s);

// `area` is the whole slider area; `fraction` is 0..1.
float sliderThumbWidth(const Theme& t);
void drawSlider(Painter& p, const Theme& t, const Rect& area, float fraction, Color fill,
                const WidgetState& s);

// Rotary knob. `box` is the square knob; `caption` (may be nullptr) is drawn
// centered below it. The value arc sweeps 270 degrees, from bottom-left
// through the top to bottom-right.
Vec2 knobSize(Painter& p, const Theme& t, float diameter, const char* caption);
void drawKnob(Painter& p, const Theme& t, const Rect& box, float fraction, Color fill,
              const char* caption, const WidgetState& s);

// `overlay` may be nullptr for no text.
void drawProgress(Painter& p, const Theme& t, const Rect& r, float fraction, Color fill,
                  const char* overlay);

// Text input frame only; the toolkit draws the editable text on top.
void drawInputFrame(Painter& p, const Theme& t, const Rect& r, const WidgetState& s);

// Card with a colored title band of height cardHeaderHeight() when `title`
// is not empty. `title` may be nullptr for a plain card. The band is followed
// by a border line of theme.borderWidth.
float cardHeaderHeight(const Theme& t);
void drawCard(Painter& p, const Theme& t, const Rect& r, const char* title, Color headerFill);

Vec2 badgeSize(Painter& p, const Theme& t, const char* label);
void drawBadge(Painter& p, const Theme& t, const Rect& r, const char* label, Color fill);

void drawDivider(Painter& p, const Theme& t, float x1, float x2, float y);

// Heading with an optional highlighter-marker block behind the lower half.
Vec2 headingSize(Painter& p, const Theme& t, const char* text);
void drawHeading(Painter& p, const Theme& t, Vec2 topLeft, const char* text, Color highlight);

// Keyboard focus outline drawn around a widget's rect.
void drawFocusRing(Painter& p, const Theme& t, const Rect& r);

}  // namespace neo
