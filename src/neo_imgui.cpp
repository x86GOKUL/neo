// Neo adapter for Dear ImGui: implementation.
// Only ImGui's public API is used (no imgui_internal.h).

#include "neo/neo_imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

namespace neo::imgui {

namespace {

struct CardFrame {
    ImDrawListSplitter splitter;
    ImDrawList* drawList = nullptr;
    ImVec2 pos;
    float width = 0.0f;
    float contentRight = 0.0f;
    std::string title;
    Color headerFill;
};

struct Context {
    Theme theme = Theme::light();
    ImFont* bodyFont = nullptr;
    ImFont* headingFont = nullptr;
    std::vector<bool> disabledStack;
    // unique_ptr: ImDrawListSplitter must not be copied or moved.
    std::vector<std::unique_ptr<CardFrame>> cards;
};

Context& ctx() {
    static Context c;
    return c;
}

bool isDisabled() {
    for (bool d : ctx().disabledStack)
        if (d) return true;
    return false;
}

// Text before "##", the way ImGui displays labels.
std::string visibleText(const char* label) {
    const char* hidden = std::strstr(label, "##");
    return hidden ? std::string(label, hidden) : std::string(label);
}

// Space reserved around a widget: lift above/left, shadow below/right.
float lift() { return ctx().theme.hoverLift; }
float shadow() { return ctx().theme.shadowOffset; }

// Width available from the cursor, respecting the card we are inside.
float availableWidth() {
    float avail = ImGui::GetContentRegionAvail().x;
    if (!ctx().cards.empty()) {
        float inCard = ctx().cards.back()->contentRight - ImGui::GetCursorScreenPos().x;
        avail = std::min(avail, inCard);
    }
    return std::max(1.0f, avail);
}

float resolveWidth(float requested, float autoWidth) {
    if (requested > 0.0f) return requested;
    if (requested < 0.0f || autoWidth <= 0.0f) return availableWidth() - lift() - shadow();
    return autoWidth;
}

// Per-widget animated values, kept in ImGui's state storage.
float* animSlot(ImGuiID id, int slot, float initial) {
    ImGui::PushID(static_cast<int>(id));
    ImGuiID key = ImGui::GetID(slot);
    ImGui::PopID();
    return ImGui::GetStateStorage()->GetFloatRef(key, initial);
}

float animate(ImGuiID id, int slot, float target) {
    float* v = animSlot(id, slot, target);
    *v = approach(*v, target, ImGui::GetIO().DeltaTime, ctx().theme.animSpeed);
    return *v;
}

// Hover/press state for the item just submitted.
WidgetState lastItemState(bool pressable = true) {
    ImGuiID id = ImGui::GetItemID();
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    WidgetState s;
    s.disabled = isDisabled();
    s.hover = animate(id, 1, hovered ? 1.0f : 0.0f);
    s.press = animate(id, 2, pressable && held && hovered ? 1.0f : 0.0f);
    // Keyboard focus is shown by ImGui's own nav rectangle (themed in SetTheme).
    s.focused = false;
    return s;
}

// Submits an interactive item of the widget's size plus lift and shadow room.
bool interactiveItem(const char* id, float w, float h) {
    return ImGui::InvisibleButton(id, ImVec2(w + lift() + shadow(), h + lift() + shadow()),
                                  ImGuiButtonFlags_EnableNav);
}

// Draws a small label line above a field (slider, input) and reserves its space.
// Returns the label's top-left so a value can be drawn on the same line later.
ImVec2 fieldLabel(ImGuiPainter& p, const std::string& text, float width) {
    const Theme& t = ctx().theme;
    ImVec2 pos = ImGui::GetCursorScreenPos();
    Vec2 m = p.measureText(text.c_str(), nullptr, t.fontSize, FontRole::Body);
    ImGui::Dummy(ImVec2(width + lift() + shadow(), m.y + t.paddingY * 0.4f));
    return ImVec2(pos.x + lift(), pos.y);
}

Color colorOr(Color c, Color fallback) { return c.a == 0 ? fallback : c; }

void applyImGuiStyle(const Theme& t) {
    ImGuiStyle& st = ImGui::GetStyle();
    ImVec4* c = st.Colors;
    auto v = ToImVec4;

    c[ImGuiCol_Text] = v(t.text);
    c[ImGuiCol_TextDisabled] = v(t.textMuted);
    c[ImGuiCol_WindowBg] = v(t.background);
    c[ImGuiCol_ChildBg] = v(t.background.withAlpha(0));
    c[ImGuiCol_PopupBg] = v(t.surface);
    c[ImGuiCol_Border] = v(t.border);
    c[ImGuiCol_BorderShadow] = v(t.shadow.withAlpha(0));
    c[ImGuiCol_FrameBg] = v(t.surface);
    c[ImGuiCol_FrameBgHovered] = v(t.surface.mix(t.primary, 0.2f));
    c[ImGuiCol_FrameBgActive] = v(t.surface.mix(t.primary, 0.4f));
    c[ImGuiCol_TitleBg] = v(t.surface);
    c[ImGuiCol_TitleBgActive] = v(t.surface.mix(t.primary, 0.35f));
    c[ImGuiCol_TitleBgCollapsed] = v(t.surface);
    c[ImGuiCol_MenuBarBg] = v(t.surface);
    c[ImGuiCol_ScrollbarBg] = v(t.background);
    c[ImGuiCol_ScrollbarGrab] = v(t.border);
    c[ImGuiCol_ScrollbarGrabHovered] = v(t.border.mix(t.primary, 0.4f));
    c[ImGuiCol_ScrollbarGrabActive] = v(t.primary);
    c[ImGuiCol_CheckMark] = v(readableText(t, t.primary));
    // The grab sits under the slider's value text, so it must be a fill that
    // the text stays readable on, not the border color.
    c[ImGuiCol_SliderGrab] = v(t.primary);
    c[ImGuiCol_SliderGrabActive] = v(t.primary.darken(0.15f));
    // Native ImGui widgets use a single text color, so keep their fills
    // close to the surface for readable text in both light and dark themes.
    c[ImGuiCol_Button] = v(t.surface);
    c[ImGuiCol_ButtonHovered] = v(t.surface.mix(t.primary, 0.3f));
    c[ImGuiCol_ButtonActive] = v(t.surface.mix(t.primary, 0.55f));
    c[ImGuiCol_Header] = v(t.surface.mix(t.primary, 0.3f));
    c[ImGuiCol_HeaderHovered] = v(t.surface.mix(t.primary, 0.45f));
    c[ImGuiCol_HeaderActive] = v(t.surface.mix(t.primary, 0.6f));
    c[ImGuiCol_Separator] = v(t.border);
    c[ImGuiCol_SeparatorHovered] = v(t.primary);
    c[ImGuiCol_SeparatorActive] = v(t.primary);
    c[ImGuiCol_ResizeGrip] = v(t.border.withAlpha(60));
    c[ImGuiCol_ResizeGripHovered] = v(t.primary);
    c[ImGuiCol_ResizeGripActive] = v(t.primary);
    c[ImGuiCol_Tab] = v(t.surface);
    c[ImGuiCol_TabHovered] = v(t.surface.mix(t.primary, 0.45f));
    c[ImGuiCol_TabSelected] = v(t.surface.mix(t.primary, 0.6f));
    c[ImGuiCol_PlotLines] = v(t.text);
    c[ImGuiCol_PlotHistogram] = v(t.primary);
    c[ImGuiCol_TableHeaderBg] = v(t.surface.mix(t.primary, 0.3f));
    c[ImGuiCol_TableBorderStrong] = v(t.border);
    c[ImGuiCol_TableBorderLight] = v(t.border.withAlpha(90));
    c[ImGuiCol_TextSelectedBg] = v(t.primary.withAlpha(150));
    c[ImGuiCol_NavCursor] = v(t.border);
    c[ImGuiCol_InputTextCursor] = v(t.text);
    c[ImGuiCol_TabSelectedOverline] = v(t.border);
    c[ImGuiCol_TabDimmed] = v(t.surface);
    c[ImGuiCol_TabDimmedSelected] = v(t.surface.mix(t.primary, 0.4f));
    c[ImGuiCol_TabDimmedSelectedOverline] = v(t.border);
    c[ImGuiCol_PlotLinesHovered] = v(t.primary);
    c[ImGuiCol_PlotHistogramHovered] = v(t.primary.darken(0.15f));
    c[ImGuiCol_TableRowBg] = v(t.surface.withAlpha(0));
    c[ImGuiCol_TableRowBgAlt] = v(t.text.withAlpha(15));
    c[ImGuiCol_TextLink] = v(t.secondary.mix(t.text, 0.35f));
    c[ImGuiCol_TreeLines] = v(t.border);
    c[ImGuiCol_DragDropTarget] = v(t.primary);
    c[ImGuiCol_ModalWindowDimBg] = v(Color{0, 0, 0, 90});
#if IMGUI_VERSION_NUM >= 19310
    // Colors added in newer ImGui versions.
    c[ImGuiCol_CheckboxSelectedBg] = v(t.primary);
    c[ImGuiCol_DragDropTargetBg] = v(t.primary.withAlpha(60));
    c[ImGuiCol_UnsavedMarker] = v(t.danger);
#endif

    float bw = t.borderWidth;
    st.WindowBorderSize = bw;
    st.ChildBorderSize = bw;
    st.PopupBorderSize = bw;
    st.FrameBorderSize = std::max(1.0f, std::round(bw * 0.67f));
    st.WindowRounding = t.rounding;
    st.ChildRounding = t.rounding;
    st.FrameRounding = t.rounding * 0.5f;
    st.PopupRounding = t.rounding;
    st.GrabRounding = t.rounding * 0.5f;
    st.ScrollbarRounding = t.rounding;
    st.TabRounding = t.rounding * 0.5f;
    st.WindowPadding = ImVec2(t.paddingX * 1.3f, t.paddingY * 1.8f);
    st.FramePadding = ImVec2(t.paddingX * 0.55f, t.paddingY * 0.55f);
    st.ItemSpacing = ImVec2(t.spacing, std::round(t.spacing * 0.85f));
    st.ItemInnerSpacing = ImVec2(t.spacing * 0.6f, t.spacing * 0.5f);
    st.ScrollbarSize = std::round(t.checkSize * 0.6f);
    st.GrabMinSize = std::round(t.checkSize * 0.45f);
}

}  // namespace

// ---------------------------------------------------------------------------
// Color conversion
// ---------------------------------------------------------------------------

ImU32 ToImU32(Color c) { return IM_COL32(c.r, c.g, c.b, c.a); }

ImVec4 ToImVec4(Color c) {
    return ImVec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f);
}

// ---------------------------------------------------------------------------
// Painter
// ---------------------------------------------------------------------------

ImGuiPainter::ImGuiPainter(ImDrawList* drawList)
    : dl_(drawList ? drawList : ImGui::GetWindowDrawList()) {}

void ImGuiPainter::fillRect(const Rect& r, Color c, float rounding) {
    if (c.a == 0 || r.w <= 0.0f || r.h <= 0.0f) return;
    dl_->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.right(), r.bottom()), ToImU32(c), rounding);
}

void ImGuiPainter::strokeRect(const Rect& r, Color c, float thickness, float rounding) {
    if (c.a == 0) return;
    // ImGui centers the stroke 0.5px inside the given rect; neo wants the
    // whole stroke inside the rect.
    float k = thickness * 0.5f - 0.5f;
    ImVec2 a(r.x + k, r.y + k), b(r.right() - k, r.bottom() - k);
#if IMGUI_VERSION_NUM >= 19280
    dl_->AddRect(a, b, ToImU32(c), rounding, thickness);
#else
    dl_->AddRect(a, b, ToImU32(c), rounding, 0, thickness);
#endif
}

void ImGuiPainter::fillCircle(Vec2 center, float radius, Color c) {
    if (c.a == 0 || radius <= 0.0f) return;
    dl_->AddCircleFilled(ImVec2(center.x, center.y), radius, ToImU32(c));
}

void ImGuiPainter::polyline(const Vec2* points, int count, Color c, float thickness) {
    if (c.a == 0 || count < 2) return;
    ImVec2 local[16];
    std::vector<ImVec2> heap;
    ImVec2* pts = local;
    if (count > 16) {
        heap.resize(count);
        pts = heap.data();
    }
    for (int i = 0; i < count; ++i) pts[i] = ImVec2(points[i].x, points[i].y);
#if IMGUI_VERSION_NUM >= 19280
    dl_->AddPolyline(pts, count, ToImU32(c), thickness);
#else
    dl_->AddPolyline(pts, count, ToImU32(c), 0, thickness);
#endif
}

static ImFont* fontFor(FontRole role) {
    ImFont* f = role == FontRole::Heading ? ctx().headingFont : ctx().bodyFont;
    if (!f) f = ctx().bodyFont;
    return f ? f : ImGui::GetFont();
}

void ImGuiPainter::text(Vec2 pos, const char* s, const char* end, Color c, float size,
                        FontRole role) {
    if (c.a == 0 || !s) return;
    dl_->AddText(fontFor(role), size, ImVec2(pos.x, pos.y), ToImU32(c), s, end);
}

Vec2 ImGuiPainter::measureText(const char* s, const char* end, float size, FontRole role) {
    if (!s) return {};
    ImVec2 m = fontFor(role)->CalcTextSizeA(size, FLT_MAX, 0.0f, s, end);
    return {m.x, m.y};
}

void ImGuiPainter::pushClip(const Rect& r) {
    dl_->PushClipRect(ImVec2(r.x, r.y), ImVec2(r.right(), r.bottom()), true);
}

void ImGuiPainter::popClip() { dl_->PopClipRect(); }

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

void SetTheme(const Theme& theme) {
    ctx().theme = theme;
    applyImGuiStyle(theme);
}

const Theme& GetTheme() { return ctx().theme; }

void SetFonts(ImFont* body, ImFont* heading) {
    ctx().bodyFont = body;
    ctx().headingFont = heading;
}

void BeginDisabled(bool disabled) {
    ctx().disabledStack.push_back(disabled);
    ImGui::BeginDisabled(disabled);
}

void EndDisabled() {
    IM_ASSERT(!ctx().disabledStack.empty() && "EndDisabled() without BeginDisabled()");
    ctx().disabledStack.pop_back();
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------

bool Button(const char* label, const ImVec2& size) {
    return Button(label, ctx().theme.primary, size);
}

bool Button(const char* label, Color fill, const ImVec2& size) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    Vec2 natural = buttonSize(p, t, text.c_str());
    float w = resolveWidth(size.x, natural.x);
    float h = size.y > 0.0f ? size.y : natural.y;

    ImVec2 pos = ImGui::GetCursorScreenPos();
    bool clicked = interactiveItem(label, w, h);
    WidgetState s = lastItemState();
    drawButton(p, t, {pos.x + lift(), pos.y + lift(), w, h}, text.c_str(), fill, s);
    return clicked;
}

// Shared by Checkbox, RadioButton and Toggle: a box/track on the left and a
// label on the right, vertically centered.
template <typename DrawFn>
static bool labeledControl(const char* label, Vec2 size, float boxW, DrawFn draw) {
    const Theme& t = ctx().theme;
    ImVec2 pos = ImGui::GetCursorScreenPos();
    bool clicked = interactiveItem(label, size.x, size.y);
    WidgetState s = lastItemState();
    Rect box{pos.x + lift(), pos.y + lift() + (size.y - t.checkSize) * 0.5f, boxW, t.checkSize};
    draw(box, s, ImGui::GetItemID(), clicked);
    return clicked;
}

bool Checkbox(const char* label, bool* value) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    Vec2 size = checkboxSize(p, t, text.c_str());
    return labeledControl(label, size, t.checkSize,
                          [&](Rect box, WidgetState s, ImGuiID id, bool clicked) {
                              if (clicked) *value = !*value;
                              float a = animate(id, 3, *value ? 1.0f : 0.0f);
                              drawCheckbox(p, t, box, text.c_str(), a, s);
                          });
}

bool RadioButton(const char* label, int* current, int value) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    Vec2 size = radioSize(p, t, text.c_str());
    bool changed = false;
    labeledControl(label, size, t.checkSize,
                   [&](Rect box, WidgetState s, ImGuiID id, bool clicked) {
                       if (clicked && *current != value) {
                           *current = value;
                           changed = true;
                       }
                       float a = animate(id, 3, *current == value ? 1.0f : 0.0f);
                       drawRadio(p, t, box, text.c_str(), a, s);
                   });
    return changed;
}

bool Toggle(const char* label, bool* value) { return Toggle(label, value, ctx().theme.success); }

bool Toggle(const char* label, bool* value, Color onColor) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    Vec2 size = toggleSize(p, t, text.c_str());
    float trackW = std::round(t.checkSize * 1.9f);
    return labeledControl(label, size, trackW,
                          [&](Rect box, WidgetState s, ImGuiID id, bool clicked) {
                              if (clicked) *value = !*value;
                              float a = animate(id, 3, *value ? 1.0f : 0.0f);
                              drawToggle(p, t, box, text.c_str(), a, onColor, s);
                          });
}

// Slider ---------------------------------------------------------------------

template <typename T>
static bool sliderImpl(const char* label, T* value, T min, T max, const char* format,
                       float width) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    float w = resolveWidth(width, 0.0f);

    ImVec2 labelPos{};
    if (!text.empty()) labelPos = fieldLabel(p, text, w);

    float areaH = std::round(t.checkSize * 1.15f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    interactiveItem(label, w, areaH);
    bool changed = false;
    float x0 = pos.x + lift();
    float tw = sliderThumbWidth(t);
    if (ImGui::IsItemActive() && max > min) {
        float frac = (ImGui::GetIO().MousePos.x - (x0 + tw * 0.5f)) / std::max(1.0f, w - tw);
        frac = std::min(1.0f, std::max(0.0f, frac));
        double raw = static_cast<double>(min) + frac * (static_cast<double>(max) - min);
        T next = static_cast<T>(std::is_integral<T>::value ? std::lround(raw) : raw);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }
    WidgetState s = lastItemState();
    float frac = max > min ? static_cast<float>((static_cast<double>(*value) - min) /
                                                (static_cast<double>(max) - min))
                           : 0.0f;
    drawSlider(p, t, {x0, pos.y + lift(), w, areaH}, frac, t.primary, s);

    if (!text.empty()) {
        char buf[64];
        std::snprintf(buf, sizeof buf, format, *value);
        Color c = s.disabled ? t.textMuted : t.text;
        p.text({labelPos.x, labelPos.y}, text.c_str(), nullptr, c, t.fontSize, FontRole::Body);
        Vec2 vm = p.measureText(buf, nullptr, t.fontSize, FontRole::Body);
        p.text({std::round(labelPos.x + w - vm.x), labelPos.y}, buf, nullptr, c, t.fontSize,
               FontRole::Body);
    }
    return changed;
}

bool SliderFloat(const char* label, float* value, float min, float max, const char* format,
                 float width) {
    return sliderImpl(label, value, min, max, format, width);
}

bool SliderInt(const char* label, int* value, int min, int max, const char* format, float width) {
    return sliderImpl(label, value, min, max, format, width);
}

// Knob -----------------------------------------------------------------------

bool Knob(const char* label, float* value, float min, float max, const char* format,
          float diameter, Color fill, float resetValue) {
    const Theme& t = ctx().theme;
    ImGuiIO& io = ImGui::GetIO();
    ImGuiPainter p;
    std::string text = visibleText(label);
    float d = diameter > 0.0f ? diameter : std::round(t.checkSize * 1.6f);
    Vec2 size = knobSize(p, t, d, text.empty() ? nullptr : text.c_str());

    ImVec2 pos = ImGui::GetCursorScreenPos();
    interactiveItem(label, size.x, size.y);
    bool changed = false;
    float range = max - min;
    float next = *value;
    if (ImGui::IsItemActive() && range > 0.0f) {
        float pixelsForFullRange = io.KeyShift ? 1000.0f : 200.0f;
        next -= (io.MouseDelta.y - io.MouseDelta.x * 0.5f) * range / pixelsForFullRange;
    }
    if (ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY) && io.MouseWheel != 0.0f && range > 0.0f)
        next += io.MouseWheel * range / (io.KeyShift ? 200.0f : 40.0f);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && !std::isnan(resetValue))
        next = resetValue;
    next = std::min(max, std::max(min, next));
    if (next != *value) {
        *value = next;
        changed = true;
    }

    WidgetState s = lastItemState();
    char buf[64];
    const char* caption = text.empty() ? nullptr : text.c_str();
    if (ImGui::IsItemActive() || ImGui::IsItemHovered()) {
        std::snprintf(buf, sizeof buf, format, *value);
        if (caption) caption = buf;           // show the value in place of the label
        else ImGui::SetTooltip("%s", buf);    // no caption area: use a tooltip
    }
    float frac = range > 0.0f ? (*value - min) / range : 0.0f;
    float x = pos.x + lift() + std::round((size.x - d) * 0.5f);
    drawKnob(p, t, {x, pos.y + lift(), d, d}, frac, colorOr(fill, t.primary), caption, s);
    return changed;
}

// Progress -------------------------------------------------------------------

void ProgressBar(float fraction, const char* overlay, float width, Color fill) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    float w = resolveWidth(width, 0.0f);
    float h = std::round(t.controlHeight * 0.75f);
    char buf[32];
    if (!overlay) {
        std::snprintf(buf, sizeof buf, "%d%%",
                      static_cast<int>(std::lround(std::min(1.0f, std::max(0.0f, fraction)) * 100)));
        overlay = buf;
    }
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w + lift() + shadow(), h + lift() + shadow()));
    drawProgress(p, t, {pos.x + lift(), pos.y + lift(), w, h}, fraction, colorOr(fill, t.primary),
                 overlay);
}

// Input ----------------------------------------------------------------------

static int stringResizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

static bool inputImpl(const char* label, char* buf, size_t bufSize, const char* hint, float width,
                      ImGuiInputTextFlags flags, ImGuiInputTextCallback cb, void* userData) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    std::string text = visibleText(label);
    float w = resolveWidth(width, 0.0f);
    float h = t.controlHeight;

    if (!text.empty()) {
        ImVec2 lp = fieldLabel(p, text, w);
        p.text({lp.x, lp.y}, text.c_str(), nullptr, isDisabled() ? t.textMuted : t.text,
               t.fontSize, FontRole::Body);
    }

    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // ImGui draws the editable text on layer 1; we draw our frame on layer 0
    // afterwards, once we know whether the field is hovered or being edited.
    ImDrawListSplitter splitter;
    splitter.Split(dl, 2);
    splitter.SetCurrentChannel(dl, 1);

    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ToImU32(isDisabled() ? t.textMuted : t.text));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(t.paddingX * 0.8f, std::max(0.0f, (h - ImGui::GetFontSize()) * 0.5f)));
    ImGui::SetCursorScreenPos(ImVec2(pos.x + lift(), pos.y + lift()));
    ImGui::SetNextItemWidth(w);
    ImGui::PushID(label);
    bool changed = hint ? ImGui::InputTextWithHint("##neo_input", hint, buf, bufSize, flags, cb, userData)
                        : ImGui::InputText("##neo_input", buf, bufSize, flags, cb, userData);
    ImGui::PopID();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);

    WidgetState s = lastItemState(false);
    s.focused = ImGui::IsItemActive();
    splitter.SetCurrentChannel(dl, 0);
    drawInputFrame(p, t, {pos.x + lift(), pos.y + lift(), w, h}, s);
    splitter.Merge(dl);

    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(ImVec2(w + lift() + shadow(), h + lift() + shadow()));
    return changed;
}

bool InputText(const char* label, char* buf, size_t bufSize, const char* hint, float width,
               ImGuiInputTextFlags flags) {
    return inputImpl(label, buf, bufSize, hint, width, flags, nullptr, nullptr);
}

bool InputText(const char* label, std::string* str, const char* hint, float width,
               ImGuiInputTextFlags flags) {
    return inputImpl(label, str->data(), str->capacity() + 1, hint, width,
                     flags | ImGuiInputTextFlags_CallbackResize, stringResizeCallback, str);
}

// Card -----------------------------------------------------------------------

static float cardShadow() { return std::round(ctx().theme.shadowOffset * 1.6f); }

void BeginCard(const char* title, float width) { BeginCard(title, width, ctx().theme.primary); }

void BeginCard(const char* title, float width, Color headerFill) {
    const Theme& t = ctx().theme;
    auto frame = std::make_unique<CardFrame>();
    frame->pos = ImGui::GetCursorScreenPos();
    frame->width = width > 0.0f ? width : availableWidth() - cardShadow();
    frame->title = title ? title : "";
    frame->headerFill = headerFill;
    frame->contentRight = frame->pos.x + frame->width - t.borderWidth - t.paddingX;
    frame->drawList = ImGui::GetWindowDrawList();

    // Contents go on layer 1; the card itself is drawn on layer 0 in EndCard,
    // when its height is known.
    frame->splitter.Split(frame->drawList, 2);
    frame->splitter.SetCurrentChannel(frame->drawList, 1);

    float top = frame->pos.y + t.borderWidth + t.paddingY * 1.6f;
    if (!frame->title.empty()) top += cardHeaderHeight(t) + t.borderWidth;
    ImGui::SetCursorScreenPos(ImVec2(frame->pos.x + t.borderWidth + t.paddingX, top));
    ImGui::BeginGroup();
    ctx().cards.push_back(std::move(frame));
}

void EndCard() {
    IM_ASSERT(!ctx().cards.empty() && "EndCard() without BeginCard()");
    const Theme& t = ctx().theme;
    ImGui::EndGroup();
    std::unique_ptr<CardFrame> frame = std::move(ctx().cards.back());
    ctx().cards.pop_back();

    float bottom = ImGui::GetItemRectMax().y + t.paddingY * 1.6f + t.borderWidth;
    float h = std::round(bottom - frame->pos.y);

    frame->splitter.SetCurrentChannel(frame->drawList, 0);
    ImGuiPainter p(frame->drawList);
    drawCard(p, t, {frame->pos.x, frame->pos.y, frame->width, h},
             frame->title.empty() ? nullptr : frame->title.c_str(), frame->headerFill);
    frame->splitter.Merge(frame->drawList);

    ImGui::SetCursorScreenPos(frame->pos);
    ImGui::Dummy(ImVec2(frame->width + cardShadow(), h + cardShadow()));
}

// Small pieces ---------------------------------------------------------------

void Badge(const char* text, Color fill) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    Vec2 size = badgeSize(p, t, text);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float sh = std::round(t.shadowOffset * 0.5f);
    ImGui::Dummy(ImVec2(size.x + sh, size.y + sh));
    drawBadge(p, t, {pos.x, pos.y, size.x, size.y}, text, fill);
}

void Heading(const char* text) { Heading(text, Color{0, 0, 0, 0}); }

void Heading(const char* text, Color highlight) {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    Vec2 size = headingSize(p, t, text);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size.x + 4.0f, size.y));
    drawHeading(p, t, {pos.x, pos.y}, text, highlight);
}

void Divider() {
    const Theme& t = ctx().theme;
    ImGuiPainter p;
    float w = availableWidth();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float h = t.borderWidth + t.spacing;
    ImGui::Dummy(ImVec2(w, h));
    drawDivider(p, t, pos.x, pos.x + w, pos.y + h * 0.5f);
}

}  // namespace neo::imgui
