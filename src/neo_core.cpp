// Neo core: toolkit-independent drawing of every widget.
// Everything here is plain C++17 and only draws through neo::Painter.

#include "neo/neo_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace neo {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

std::uint8_t lerpByte(std::uint8_t a, std::uint8_t b, float t) {
    return static_cast<std::uint8_t>(std::lround(a + (b - a) * t));
}

float clamp01(float v) { return std::min(1.0f, std::max(0.0f, v)); }

bool hasText(const char* s) { return s != nullptr && s[0] != '\0'; }

Vec2 snapPoint(Vec2 v) { return {std::round(v.x), std::round(v.y)}; }

// How far the face of a block moves from its resting position.
// Negative = lifted up-left (hover), positive = pushed onto its shadow (press).
float faceOffset(const Theme& t, const WidgetState& s, float shadow) {
    if (s.disabled) return 0.0f;
    float lift = t.hoverLift * s.hover * (1.0f - s.press);
    return -lift + shadow * s.press;
}

Rect blockImpl(Painter& p, const Theme& t, const Rect& r, Color fill, float shadow,
               Color shadowColor, const WidgetState& s, float rounding) {
    if (s.disabled) fill = t.disabled;
    if (shadow > 0.0f) p.fillRect(snap(r.offset(shadow, shadow)), shadowColor, rounding);

    float d = faceOffset(t, s, shadow);
    Rect face = snap(r.offset(d, d));
    // Border drawn as a filled rect under the fill: crisp in every toolkit,
    // no need to know how each one positions stroked lines.
    p.fillRect(face, t.border, rounding);
    p.fillRect(face.inset(t.borderWidth), fill, std::max(0.0f, rounding - t.borderWidth));
    if (s.focused) drawFocusRing(p, t, face);
    return face;
}

void drawLabelRightOf(Painter& p, const Theme& t, const Rect& box, const char* label,
                      bool disabled) {
    if (!hasText(label)) return;
    Vec2 m = p.measureText(label, nullptr, t.fontSize, FontRole::Body);
    Vec2 pos{box.right() + t.spacing, box.center().y - m.y * 0.5f};
    p.text(snapPoint(pos), label, nullptr, disabled ? t.textMuted : t.text, t.fontSize,
           FontRole::Body);
}

Vec2 sizeWithLabel(Painter& p, const Theme& t, float boxW, float boxH, const char* label) {
    if (!hasText(label)) return {boxW, boxH};
    Vec2 m = p.measureText(label, nullptr, t.fontSize, FontRole::Body);
    return {boxW + t.spacing + m.x, std::max(boxH, m.y)};
}

}  // namespace

Color Color::mix(Color o, float t) const {
    t = clamp01(t);
    return {lerpByte(r, o.r, t), lerpByte(g, o.g, t), lerpByte(b, o.b, t), lerpByte(a, o.a, t)};
}

float approach(float current, float target, float dt, float speed) {
    float next = current + (target - current) * (1.0f - std::exp(-speed * dt));
    return std::fabs(next - target) < 0.001f ? target : next;
}

Rect snap(const Rect& r) {
    float x0 = std::round(r.x), y0 = std::round(r.y);
    float x1 = std::round(r.x + r.w), y1 = std::round(r.y + r.h);
    return {x0, y0, x1 - x0, y1 - y0};
}

static float luminance(Color c) {
    return (0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b) / 255.0f;
}

Color readableText(const Theme& t, Color fill) {
    float lf = luminance(fill);
    float onFill = std::fabs(luminance(t.textOnFill) - lf);
    float normal = std::fabs(luminance(t.text) - lf);
    if (std::max(onFill, normal) >= 0.4f) return onFill >= normal ? t.textOnFill : t.text;
    // Neither theme ink stands out (e.g. black text and a black fill in the
    // light theme): fall back to plain black or white.
    return lf > 0.45f ? Color::hex(0x000000) : Color::hex(0xFFFFFF);
}

// ---------------------------------------------------------------------------
// Themes
// ---------------------------------------------------------------------------

Theme Theme::light() {
    Theme t;
    t.background = Color::hex(0xFFF4E0);
    t.surface = Color::hex(0xFFFFFF);
    t.text = Color::hex(0x000000);
    t.textMuted = Color::hex(0x5A5A5A);
    t.textOnFill = Color::hex(0x000000);
    t.border = Color::hex(0x000000);
    t.shadow = Color::hex(0x000000);
    t.primary = Color::hex(0xFFD23F);
    t.secondary = Color::hex(0x74B9FF);
    t.accent = Color::hex(0xFF6B9D);
    t.success = Color::hex(0x7BE495);
    t.warning = Color::hex(0xFFA552);
    t.danger = Color::hex(0xFF5C5C);
    t.track = Color::hex(0xEDE3CF);
    t.disabled = Color::hex(0xD4D4D4);
    t.highlight = t.primary;  // pale yellow on white
    return t;
}

Theme Theme::dark() {
    Theme t;
    // The light theme inverted: warm espresso instead of cream, cream ink instead of
    // black, so the loud fills and violet shadows pop the way they do on paper.
    t.background = Color::hex(0x17130F);
    t.surface = Color::hex(0x272019);
    t.text = Color::hex(0xFFF4E0);
    t.textMuted = Color::hex(0xCDBFA8);
    t.textOnFill = Color::hex(0x000000);
    t.border = Color::hex(0xFFF4E0);
    t.shadow = Color::hex(0x8566FF);  // colored shadow: black vanishes, white glares
    t.primary = Color::hex(0xFFD23F);
    t.secondary = Color::hex(0x74B9FF);
    t.accent = Color::hex(0xFF6B9D);
    t.success = Color::hex(0x7BE495);
    t.warning = Color::hex(0xFFA552);
    t.danger = Color::hex(0xFF5C5C);
    t.track = Color::hex(0x3D342A);
    t.disabled = Color::hex(0x4B4137);
    t.highlight = t.shadow;  // yellow mixed into dark turns olive; violet stays rich
    return t;
}

Theme Theme::scaled(float s) const {
    Theme t = *this;
    for (float* v : {&t.borderWidth, &t.shadowOffset, &t.hoverLift, &t.rounding, &t.paddingX,
                     &t.paddingY, &t.spacing, &t.fontSize, &t.headingSize, &t.controlHeight,
                     &t.checkSize}) {
        *v = std::round(*v * s);
    }
    return t;
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------

Rect drawBlock(Painter& p, const Theme& t, const Rect& r, Color fill, float shadow,
               const WidgetState& s, float rounding) {
    return blockImpl(p, t, r, fill, shadow, t.shadow, s, rounding);
}

void drawFocusRing(Painter& p, const Theme& t, const Rect& r) {
    float gap = std::max(2.0f, t.borderWidth);
    p.strokeRect(snap(r.expand(gap + 2.0f)), t.border, 2.0f, t.rounding > 0 ? t.rounding + gap : 0);
}

// Button ---------------------------------------------------------------------

Vec2 buttonSize(Painter& p, const Theme& t, const char* label) {
    Vec2 m = p.measureText(label, nullptr, t.fontSize, FontRole::Body);
    return {std::round(m.x + 2.0f * t.paddingX),
            std::round(std::max(t.controlHeight, m.y + 2.0f * t.paddingY))};
}

void drawButton(Painter& p, const Theme& t, const Rect& r, const char* label, Color fill,
                const WidgetState& s) {
    Rect face = drawBlock(p, t, r, fill, t.shadowOffset, s, t.rounding);
    if (!hasText(label)) return;
    Vec2 m = p.measureText(label, nullptr, t.fontSize, FontRole::Body);
    Vec2 c = face.center();
    p.text(snapPoint({c.x - m.x * 0.5f, c.y - m.y * 0.5f}), label, nullptr,
           s.disabled ? t.textMuted : readableText(t, fill), t.fontSize, FontRole::Body);
}

// Checkbox -------------------------------------------------------------------

Vec2 checkboxSize(Painter& p, const Theme& t, const char* label) {
    return sizeWithLabel(p, t, t.checkSize, t.checkSize, label);
}

void drawCheckbox(Painter& p, const Theme& t, const Rect& box, const char* label, float checkAnim,
                  const WidgetState& s) {
    float shadow = std::round(t.shadowOffset * 0.7f);
    Color fill = t.surface.mix(t.primary, checkAnim);
    Rect face = drawBlock(p, t, box, fill, shadow, s, t.rounding * 0.5f);

    if (checkAnim > 0.01f) {
        // Check mark drawn as a polyline that "writes itself" as checkAnim grows.
        Vec2 a{face.x + face.w * 0.22f, face.y + face.h * 0.52f};
        Vec2 b{face.x + face.w * 0.42f, face.y + face.h * 0.72f};
        Vec2 c{face.x + face.w * 0.79f, face.y + face.h * 0.29f};
        float l1 = std::hypot(b.x - a.x, b.y - a.y);
        float l2 = std::hypot(c.x - b.x, c.y - b.y);
        float len = clamp01(checkAnim) * (l1 + l2);
        Vec2 pts[3] = {a, b, c};
        int count = 3;
        if (len <= l1) {
            float k = len / l1;
            pts[1] = {a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k};
            count = 2;
        } else {
            float k = (len - l1) / l2;
            pts[2] = {b.x + (c.x - b.x) * k, b.y + (c.y - b.y) * k};
        }
        p.polyline(pts, count, s.disabled ? t.textMuted : readableText(t, t.primary),
                   std::max(2.0f, t.borderWidth * 1.15f));
    }
    drawLabelRightOf(p, t, box, label, s.disabled);
}

// Radio ----------------------------------------------------------------------

Vec2 radioSize(Painter& p, const Theme& t, const char* label) {
    return sizeWithLabel(p, t, t.checkSize, t.checkSize, label);
}

void drawRadio(Painter& p, const Theme& t, const Rect& box, const char* label, float selectAnim,
               const WidgetState& s) {
    float shadow = std::round(t.shadowOffset * 0.7f);
    float radius = box.w * 0.5f;
    Vec2 c = box.center();
    p.fillCircle({c.x + shadow, c.y + shadow}, radius, t.shadow);

    float d = faceOffset(t, s, shadow);
    Vec2 fc{c.x + d, c.y + d};
    Color fill = s.disabled ? t.disabled : t.surface.mix(t.primary, selectAnim);
    p.fillCircle(fc, radius, t.border);
    p.fillCircle(fc, radius - t.borderWidth, fill);
    if (selectAnim > 0.01f) {
        p.fillCircle(fc, (radius - t.borderWidth) * 0.48f * clamp01(selectAnim),
                     s.disabled ? t.textMuted : readableText(t, t.primary));
    }
    if (s.focused) drawFocusRing(p, t, box.offset(d, d));
    drawLabelRightOf(p, t, box, label, s.disabled);
}

// Toggle ---------------------------------------------------------------------

Vec2 toggleSize(Painter& p, const Theme& t, const char* label) {
    return sizeWithLabel(p, t, std::round(t.checkSize * 1.9f), t.checkSize, label);
}

void drawToggle(Painter& p, const Theme& t, const Rect& track, const char* label, float onAnim,
                Color onColor, const WidgetState& s) {
    float shadow = std::round(t.shadowOffset * 0.7f);
    Color fill = t.track.mix(onColor, onAnim);
    Rect face = drawBlock(p, t, track, fill, shadow, s, t.rounding > 0 ? track.h * 0.5f : 0.0f);

    float gap = std::max(2.0f, std::round(t.borderWidth * 0.7f));
    float knob = face.h - 2.0f * (t.borderWidth + gap);
    float x0 = face.x + t.borderWidth + gap;
    float x1 = face.right() - t.borderWidth - gap - knob;
    Rect k = snap({x0 + (x1 - x0) * clamp01(onAnim), face.y + t.borderWidth + gap, knob, knob});
    float kr = t.rounding > 0 ? knob * 0.5f : 0.0f;
    float kb = std::max(2.0f, std::round(t.borderWidth * 0.7f));
    p.fillRect(k, t.border, kr);
    p.fillRect(k.inset(kb), s.disabled ? t.disabled : t.surface, std::max(0.0f, kr - kb));

    drawLabelRightOf(p, t, track, label, s.disabled);
}

// Slider ---------------------------------------------------------------------

float sliderThumbWidth(const Theme& t) { return std::round(t.checkSize * 0.75f); }

void drawSlider(Painter& p, const Theme& t, const Rect& area, float fraction, Color fill,
                const WidgetState& s) {
    fraction = clamp01(fraction);
    float tw = sliderThumbWidth(t);
    float th = std::round(t.checkSize * 0.55f);
    Rect track = snap({area.x, area.center().y - th * 0.5f, area.w, th});

    // Track (never lifts or presses; only the thumb does).
    WidgetState still;
    still.disabled = s.disabled;
    Rect tf = drawBlock(p, t, track, t.track, std::round(t.shadowOffset * 0.6f), still, 0.0f);

    // Filled part up to the thumb's center.
    float cx = area.x + tw * 0.5f + fraction * (area.w - tw);
    Rect inner = tf.inset(t.borderWidth);
    if (cx > inner.x) {
        p.fillRect(snap({inner.x, inner.y, std::min(cx, inner.right()) - inner.x, inner.h}),
                   s.disabled ? t.disabled : fill, 0.0f);
    }

    // Thumb.
    float thh = std::round(t.checkSize * 1.15f);
    Rect thumb = snap({cx - tw * 0.5f, area.center().y - thh * 0.5f, tw, thh});
    Rect face = drawBlock(p, t, thumb, t.surface, std::round(t.shadowOffset * 0.7f), s,
                          t.rounding * 0.5f);
    float gw = std::max(2.0f, std::round(t.borderWidth * 0.7f));
    p.fillRect(snap({face.center().x - gw * 0.5f, face.y + face.h * 0.3f, gw, face.h * 0.4f}),
               t.border, 0.0f);
}

// Knob -----------------------------------------------------------------------

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kKnobStart = 0.75f * kPi;  // 135 degrees: bottom-left (y points down)
constexpr float kKnobSweep = 1.5f * kPi;   // 270 degrees

void drawArc(Painter& p, Vec2 c, float r, float a0, float a1, Color col, float thickness) {
    if (a1 - a0 < 0.001f) return;
    int n = std::max(2, static_cast<int>((a1 - a0) / (kPi / 28.0f)) + 1);
    Vec2 pts[64];
    n = std::min(n, 64);
    for (int i = 0; i < n; ++i) {
        float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(n - 1);
        pts[i] = {c.x + std::cos(a) * r, c.y + std::sin(a) * r};
    }
    p.polyline(pts, n, col, thickness);
}

float captionSize(const Theme& t) { return std::round(t.fontSize * 0.78f); }

}  // namespace

Vec2 knobSize(Painter& p, const Theme& t, float diameter, const char* caption) {
    if (!hasText(caption)) return {diameter, diameter};
    Vec2 m = p.measureText(caption, nullptr, captionSize(t), FontRole::Body);
    return {std::max(diameter, std::round(m.x)), std::round(diameter + t.paddingY * 0.5f + m.y)};
}

void drawKnob(Painter& p, const Theme& t, const Rect& box, float fraction, Color fill,
              const char* caption, const WidgetState& s) {
    fraction = clamp01(fraction);
    float shadow = std::round(t.shadowOffset * 0.6f);
    float radius = std::floor(box.w * 0.5f);
    Vec2 c = snapPoint(box.center());
    if (s.disabled) fill = t.disabled;

    p.fillCircle({c.x + shadow, c.y + shadow}, radius, t.shadow);
    // Knobs only sink halfway when grabbed, so the value stays easy to read.
    WidgetState half = s;
    half.press *= 0.5f;
    float d = faceOffset(t, half, shadow);
    Vec2 fc{c.x + d, c.y + d};
    p.fillCircle(fc, radius, t.border);
    p.fillCircle(fc, radius - t.borderWidth, t.surface);

    // Value ring.
    float ringW = std::max(3.0f, std::round(radius * 0.2f));
    float ringR = radius - t.borderWidth - ringW * 0.5f - std::max(1.0f, t.borderWidth * 0.5f);
    float valueA = kKnobStart + kKnobSweep * fraction;
    drawArc(p, fc, ringR, kKnobStart, kKnobStart + kKnobSweep, t.track, ringW);
    drawArc(p, fc, ringR, kKnobStart, valueA, fill, ringW);

    // Cap with a pointer line.
    float capR = std::round(radius * 0.46f);
    float kb = std::max(2.0f, std::round(t.borderWidth * 0.7f));
    p.fillCircle(fc, capR, t.border);
    p.fillCircle(fc, capR - kb, fill);
    Vec2 tip{fc.x + std::cos(valueA) * (capR - kb * 0.5f), fc.y + std::sin(valueA) * (capR - kb * 0.5f)};
    Vec2 line[2] = {fc, tip};
    p.polyline(line, 2, t.border, kb);
    if (s.focused) drawFocusRing(p, t, box.offset(d, d));

    if (hasText(caption)) {
        float size = captionSize(t);
        Vec2 m = p.measureText(caption, nullptr, size, FontRole::Body);
        p.text(snapPoint({c.x - m.x * 0.5f, box.bottom() + t.paddingY * 0.5f}), caption, nullptr,
               s.disabled ? t.textMuted : t.text, size, FontRole::Body);
    }
}

// Progress -------------------------------------------------------------------

void drawProgress(Painter& p, const Theme& t, const Rect& r, float fraction, Color fill,
                  const char* overlay) {
    fraction = clamp01(fraction);
    Rect face = drawBlock(p, t, r, t.track, std::round(t.shadowOffset * 0.8f), WidgetState{},
                          t.rounding);
    Rect inner = face.inset(t.borderWidth);
    float edge = std::round(inner.x + inner.w * fraction);
    if (edge > inner.x) p.fillRect({inner.x, inner.y, edge - inner.x, inner.h}, fill, 0.0f);
    if (fraction > 0.0f && fraction < 1.0f) {
        p.fillRect(snap({edge, inner.y, std::min(t.borderWidth, inner.right() - edge), inner.h}),
                   t.border, 0.0f);
    }

    if (hasText(overlay)) {
        // Draw the text twice, clipped to each side, so it stays readable
        // over both the filled and the empty part.
        Vec2 m = p.measureText(overlay, nullptr, t.fontSize, FontRole::Body);
        Vec2 pos = snapPoint({face.center().x - m.x * 0.5f, face.center().y - m.y * 0.5f});
        p.pushClip({inner.x, inner.y, edge - inner.x, inner.h});
        p.text(pos, overlay, nullptr, readableText(t, fill), t.fontSize, FontRole::Body);
        p.popClip();
        p.pushClip({edge, inner.y, inner.right() - edge, inner.h});
        p.text(pos, overlay, nullptr, readableText(t, t.track), t.fontSize, FontRole::Body);
        p.popClip();
    }
}

// Input ----------------------------------------------------------------------

void drawInputFrame(Painter& p, const Theme& t, const Rect& r, const WidgetState& s) {
    // Resting: small shadow. Editing (focused): full shadow in the primary color.
    WidgetState st = s;
    st.focused = false;
    st.press = 0.0f;
    bool editing = s.focused && !s.disabled;
    float shadow = std::round(editing ? t.shadowOffset : t.shadowOffset * 0.5f);
    blockImpl(p, t, r, t.surface, shadow, editing ? t.primary.darken(0.05f) : t.shadow, st,
              t.rounding);
}

// Card -----------------------------------------------------------------------

float cardHeaderHeight(const Theme& t) {
    return std::round(t.fontSize * 1.15f + t.paddingY * 2.0f);
}

void drawCard(Painter& p, const Theme& t, const Rect& r, const char* title, Color headerFill) {
    Rect face = drawBlock(p, t, r, t.surface, std::round(t.shadowOffset * 1.6f), WidgetState{},
                          t.rounding);
    if (!hasText(title)) return;

    float hh = cardHeaderHeight(t);
    float bw = t.borderWidth;
    float inner = std::max(0.0f, t.rounding - bw);
    p.pushClip({face.x + bw, face.y + bw, face.w - 2.0f * bw, hh});
    p.fillRect({face.x + bw, face.y + bw, face.w - 2.0f * bw, hh + inner}, headerFill, inner);
    p.popClip();
    p.fillRect({face.x, face.y + bw + hh, face.w, bw}, t.border, 0.0f);

    float size = std::round(t.fontSize * 1.15f);
    Vec2 m = p.measureText(title, nullptr, size, FontRole::Heading);
    p.text(snapPoint({face.x + bw + t.paddingX, face.y + bw + (hh - m.y) * 0.5f}), title, nullptr,
           readableText(t, headerFill), size, FontRole::Heading);
}

// Badge ----------------------------------------------------------------------

Vec2 badgeSize(Painter& p, const Theme& t, const char* label) {
    Vec2 m = p.measureText(label, nullptr, std::round(t.fontSize * 0.8f), FontRole::Body);
    return {std::round(m.x + t.paddingX), std::round(m.y + t.paddingY * 0.9f)};
}

void drawBadge(Painter& p, const Theme& t, const Rect& r, const char* label, Color fill) {
    Rect face = drawBlock(p, t, r, fill, std::round(t.shadowOffset * 0.5f), WidgetState{},
                          t.rounding > 0 ? r.h * 0.5f : 0.0f);
    float size = std::round(t.fontSize * 0.8f);
    Vec2 m = p.measureText(label, nullptr, size, FontRole::Body);
    Vec2 c = face.center();
    p.text(snapPoint({c.x - m.x * 0.5f, c.y - m.y * 0.5f}), label, nullptr,
           readableText(t, fill), size, FontRole::Body);
}

// Divider and heading --------------------------------------------------------

void drawDivider(Painter& p, const Theme& t, float x1, float x2, float y) {
    p.fillRect(snap({x1, y - t.borderWidth * 0.5f, x2 - x1, t.borderWidth}), t.border, 0.0f);
}

Vec2 headingSize(Painter& p, const Theme& t, const char* text) {
    return p.measureText(text, nullptr, t.headingSize, FontRole::Heading);
}

void drawHeading(Painter& p, const Theme& t, Vec2 pos, const char* text, Color highlight) {
    Vec2 m = headingSize(p, t, text);
    if (highlight.a > 0) {
        // A thick marker stroke under the letters (not behind them, so the
        // text stays readable whatever the highlight color is).
        p.fillRect(snap({pos.x - 4.0f, pos.y + m.y * 0.80f, m.x + 8.0f, m.y * 0.20f}), highlight,
                   0.0f);
    }
    p.text(snapPoint(pos), text, nullptr, t.text, t.headingSize, FontRole::Heading);
}

}  // namespace neo
