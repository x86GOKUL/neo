// Neo tests. No window or GPU needed.
//
// Part 1 checks the toolkit-independent core through a recording Painter:
// this is also a tiny example of an adapter.
// Part 2 runs real Dear ImGui frames headlessly and feeds simulated mouse and
// keyboard input to the neo::imgui widgets.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "imgui.h"
#include "neo/neo_core.h"
#include "neo/neo_imgui.h"
#include "neo/neo_text.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                    \
    } while (0)

static bool near(float a, float b, float eps = 0.5f) { return std::fabs(a - b) <= eps; }
static bool same(neo::Color a, neo::Color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

// ---------------------------------------------------------------------------
// Part 1: core
// ---------------------------------------------------------------------------

struct RecordingPainter : neo::Painter {
    struct Fill { neo::Rect r; neo::Color c; };
    std::vector<Fill> fills;
    std::vector<std::string> texts;

    void fillRect(const neo::Rect& r, neo::Color c, float) override { fills.push_back({r, c}); }
    void strokeRect(const neo::Rect&, neo::Color, float, float) override {}
    void fillCircle(neo::Vec2, float, neo::Color) override {}
    void polyline(const neo::Vec2*, int, neo::Color, float) override {}
    void text(neo::Vec2, const char* s, const char*, neo::Color, float, neo::FontRole) override {
        texts.emplace_back(s);
    }
    neo::Vec2 measureText(const char* s, const char*, float size, neo::FontRole) override {
        return {static_cast<float>(std::char_traits<char>::length(s)) * size * 0.5f, size};
    }
};

static void testCore() {
    std::printf("core\n");
    neo::Theme t = neo::Theme::light();
    neo::Rect r{100, 100, 120, 44};
    const float S = t.shadowOffset, L = t.hoverLift;

    {  // Resting button: shadow at +S, then border, then fill inset by borderWidth.
        RecordingPainter p;
        neo::drawButton(p, t, r, "OK", t.primary, neo::WidgetState{});
        CHECK(p.fills.size() == 3);
        CHECK(near(p.fills[0].r.x, r.x + S) && near(p.fills[0].r.y, r.y + S));
        CHECK(same(p.fills[0].c, t.shadow));
        CHECK(near(p.fills[1].r.x, r.x) && near(p.fills[1].r.w, r.w));
        CHECK(same(p.fills[1].c, t.border));
        CHECK(near(p.fills[2].r.x, r.x + t.borderWidth));
        CHECK(same(p.fills[2].c, t.primary));
        CHECK(p.texts.size() == 1 && p.texts[0] == "OK");
    }
    {  // Fully pressed: face slides exactly onto the shadow.
        RecordingPainter p;
        neo::WidgetState s;
        s.press = 1.0f;
        s.hover = 1.0f;
        neo::drawButton(p, t, r, "OK", t.primary, s);
        CHECK(near(p.fills[1].r.x, p.fills[0].r.x) && near(p.fills[1].r.y, p.fills[0].r.y));
    }
    {  // Hovered: face lifts up-left.
        RecordingPainter p;
        neo::WidgetState s;
        s.hover = 1.0f;
        neo::drawButton(p, t, r, "OK", t.primary, s);
        CHECK(near(p.fills[1].r.x, r.x - L) && near(p.fills[1].r.y, r.y - L));
    }
    {  // Disabled: gray fill, no movement.
        RecordingPainter p;
        neo::WidgetState s;
        s.disabled = true;
        s.hover = 1.0f;
        s.press = 1.0f;
        neo::drawButton(p, t, r, "OK", t.primary, s);
        CHECK(same(p.fills[2].c, t.disabled));
        CHECK(near(p.fills[1].r.x, r.x));
    }
    {  // Text color follows the fill: black on yellow, white on dark gray.
        neo::Theme d = neo::Theme::dark();
        CHECK(same(neo::readableText(t, t.primary), t.textOnFill));
        CHECK(same(neo::readableText(d, d.primary), d.textOnFill));
        CHECK(same(neo::readableText(d, d.track), d.text));
        // Light theme on a black fill: both theme inks are black, so white is used.
        CHECK(same(neo::readableText(t, t.border), neo::Color::hex(0xFFFFFF)));
        CHECK(same(neo::readableText(d, d.border), d.textOnFill));
    }
    {  // Helpers.
        float v = 0.0f;
        for (int i = 0; i < 120; ++i) v = neo::approach(v, 1.0f, 1.0f / 60.0f, t.animSpeed);
        CHECK(v == 1.0f);
        CHECK(near(t.scaled(2.0f).borderWidth, t.borderWidth * 2.0f));
        neo::Rect s = neo::snap({0.4f, 0.6f, 10.2f, 10.2f});
        CHECK(s.x == 0.0f && s.y == 1.0f && s.w == 11.0f && s.h == 10.0f);
        CHECK(same(neo::Color::hex(0xFFD23F), neo::Color{0xFF, 0xD2, 0x3F, 0xFF}));
    }
}

// ---------------------------------------------------------------------------
// Part 2: Dear ImGui adapter, headless
// ---------------------------------------------------------------------------

namespace ui = neo::imgui;

static void runFrame(const std::function<void()>& body) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(900, 700));
    ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    body();
    ImGui::End();
    ImGui::Render();
}

struct ItemRect {
    ImVec2 min, max;
    ImVec2 center() const { return ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f); }
};

// Moves the mouse to `at`, presses and releases, one event per frame (the
// way real input arrives). Returns how many frames `body` reported true.
static int clickAt(ImVec2 at, const std::function<bool()>& body) {
    ImGuiIO& io = ImGui::GetIO();
    int hits = 0;
    io.AddMousePosEvent(at.x, at.y);
    runFrame([&] { hits += body() ? 1 : 0; });
    io.AddMouseButtonEvent(0, true);
    runFrame([&] { hits += body() ? 1 : 0; });
    io.AddMouseButtonEvent(0, false);
    runFrame([&] { hits += body() ? 1 : 0; });
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    runFrame([&] { hits += body() ? 1 : 0; });
    return hits;
}

// Runs one frame to find where a widget is laid out.
static ItemRect locate(const std::function<void()>& body) {
    ItemRect r;
    runFrame([&] {
        body();
        r.min = ImGui::GetItemRectMin();
        r.max = ImGui::GetItemRectMax();
    });
    return r;
}

static void testImGui() {
    std::printf("imgui adapter\n");
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(900, 700);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    unsigned char* pixels = nullptr;
    int tw = 0, th = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &tw, &th);
    ui::SetTheme(neo::Theme::light());

    {  // Button fires exactly once per click.
        auto body = [] { return ui::Button("Click me"); };
        ItemRect r = locate([&] { body(); });
        CHECK(r.max.x > r.min.x && r.max.y > r.min.y);
        CHECK(clickAt(r.center(), body) == 1);
    }
    {  // Clicking elsewhere does nothing.
        auto body = [] { return ui::Button("Click me"); };
        CHECK(clickAt(ImVec2(850, 650), body) == 0);
    }
    {  // Disabled button never fires.
        auto body = [] {
            ui::BeginDisabled();
            bool b = ui::Button("Nope");
            ui::EndDisabled();
            return b;
        };
        ItemRect r = locate([&] { body(); });
        CHECK(clickAt(r.center(), body) == 0);
    }
    {  // Checkbox toggles on, then off.
        bool v = false;
        auto body = [&] { return ui::Checkbox("Check", &v); };
        ItemRect r = locate([&] { body(); });
        CHECK(clickAt(r.center(), body) == 1);
        CHECK(v == true);
        clickAt(r.center(), body);
        CHECK(v == false);
    }
    {  // Toggle.
        bool v = false;
        auto body = [&] { return ui::Toggle("Toggle", &v); };
        ItemRect r = locate([&] { body(); });
        clickAt(r.center(), body);
        CHECK(v == true);
    }
    {  // Radio group: clicking the second option selects it.
        int choice = 0;
        ItemRect second;
        auto body = [&] {
            bool c = ui::RadioButton("A", &choice, 0);
            c |= ui::RadioButton("B", &choice, 1);
            return c;
        };
        runFrame([&] {
            ui::RadioButton("A", &choice, 0);
            ui::RadioButton("B", &choice, 1);
            second = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        });
        CHECK(clickAt(second.center(), body) == 1);
        CHECK(choice == 1);
    }
    {  // Slider: press at the far left = min, drag to the far right = max.
        float v = 50.0f;
        auto body = [&] { return ui::SliderFloat("##s", &v, 0.0f, 100.0f, "%.0f", 400.0f); };
        ItemRect r = locate([&] { body(); });
        float midY = r.center().y;
        io.AddMousePosEvent(r.min.x + 1, midY);
        runFrame([&] { body(); });
        io.AddMouseButtonEvent(0, true);
        runFrame([&] { body(); });
        CHECK(near(v, 0.0f, 0.01f));
        io.AddMousePosEvent(r.max.x + 50, midY);
        runFrame([&] { body(); });
        CHECK(near(v, 100.0f, 0.01f));
        io.AddMousePosEvent(r.min.x + 2.0f + 200.0f, midY);  // about half way
        runFrame([&] { body(); });
        CHECK(v > 40.0f && v < 60.0f);
        io.AddMouseButtonEvent(0, false);
        runFrame([&] { body(); });
    }
    {  // Integer slider snaps to whole values in range.
        int q = 3;
        auto body = [&] { return ui::SliderInt("##q", &q, 1, 5, "%d", 300.0f); };
        ItemRect r = locate([&] { body(); });
        io.AddMousePosEvent(r.max.x - 2, r.center().y);  // inside, past the last step
        runFrame([&] { body(); });
        io.AddMouseButtonEvent(0, true);
        runFrame([&] { body(); });
        CHECK(q == 5);
        io.AddMouseButtonEvent(0, false);
        runFrame([&] { body(); });
    }
    {  // Knob: drag up raises the value, clamps at max; double-click resets.
        float k = 0.5f;
        auto body = [&] { return ui::Knob("##k", &k, 0.0f, 1.0f, "%.2f", 50.0f, neo::Color{}, 0.25f); };
        ItemRect r = locate([&] { body(); });
        io.AddMousePosEvent(r.center().x, r.center().y);
        runFrame([&] { body(); });
        io.AddMouseButtonEvent(0, true);
        runFrame([&] { body(); });
        io.AddMousePosEvent(r.center().x, r.center().y - 40.0f);  // 40 px up = +0.2
        runFrame([&] { body(); });
        CHECK(near(k, 0.7f, 0.02f));
        io.AddMousePosEvent(r.center().x, r.center().y - 400.0f);
        runFrame([&] { body(); });
        CHECK(k == 1.0f);
        io.AddMouseButtonEvent(0, false);
        runFrame([&] { body(); });
        io.AddMousePosEvent(r.center().x, r.center().y);
        runFrame([&] { body(); });
        for (int i = 0; i < 2; ++i) {
            io.AddMouseButtonEvent(0, true);
            runFrame([&] { body(); });
            io.AddMouseButtonEvent(0, false);
            runFrame([&] { body(); });
        }
        CHECK(near(k, 0.25f, 0.001f));
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        runFrame([&] { body(); });
    }
    {  // Core knob draws its caption.
        RecordingPainter p;
        neo::drawKnob(p, neo::Theme::light(), {0, 0, 50, 50}, 0.5f, neo::Theme::light().primary,
                      "VOL", neo::WidgetState{});
        CHECK(p.texts.size() == 1 && p.texts[0] == "VOL");
    }
    {  // InputText with std::string: click, type, and grow past the initial capacity.
        std::string s;
        auto body = [&] { return ui::InputText("##name", &s, "hint", 400.0f); };
        ItemRect r = locate([&] { body(); });
        clickAt(r.center(), [&] { return body(); });
        // Clicking again keeps focus (clickAt moved the mouse away after release).
        io.AddMousePosEvent(r.center().x, r.center().y);
        io.AddMouseButtonEvent(0, true);
        runFrame([&] { body(); });
        io.AddMouseButtonEvent(0, false);
        runFrame([&] { body(); });
        io.AddInputCharactersUTF8("hi");
        runFrame([&] { body(); });
        CHECK(s == "hi");
        std::string longText(200, 'x');
        io.AddInputCharactersUTF8(longText.c_str());
        runFrame([&] { body(); });
        CHECK(s.size() == 202);
    }
    {  // Keyboard: Tab to the button, then Space and Enter each activate it once.
        int hits = 0;
        auto body = [&] {
            if (ui::Button("Keyboard")) ++hits;
        };
        auto tap = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            runFrame(body);
            io.AddKeyEvent(key, false);
            runFrame(body);
            runFrame(body);
        };
        runFrame(body);
        tap(ImGuiKey_Tab);
        CHECK(hits == 0);
        tap(ImGuiKey_Space);
        CHECK(hits == 1);
        tap(ImGuiKey_Enter);
        CHECK(hits == 2);
    }
    {  // Cards: nested, widgets stay inside the card width, size is reported.
        ItemRect outer, button;
        runFrame([&] {
            ui::BeginCard("Outer", 500.0f);
            ui::BeginCard(nullptr, 0.0f);
            ui::Button("Wide", ImVec2(-1, 0));
            button = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
            ui::EndCard();
            ui::EndCard();
            outer = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        });
        float shadow = std::round(ui::GetTheme().shadowOffset * 1.6f);
        CHECK(near(outer.max.x - outer.min.x, 500.0f + shadow));
        CHECK(button.max.x <= outer.min.x + 500.0f);
        CHECK(button.min.x > outer.min.x);
    }
    {  // Switching themes at runtime restyles native ImGui too.
        ui::SetTheme(neo::Theme::dark());
        ImVec4 bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
        neo::Color want = neo::Theme::dark().background;
        CHECK(near(bg.x * 255.0f, want.r) && near(bg.y * 255.0f, want.g));
        ui::SetTheme(neo::Theme::light());
    }

    ImGui::DestroyContext();
}

// ---------------------------------------------------------------------------
// Part 3: rich text (Markdown layout, hit testing)
// ---------------------------------------------------------------------------

struct MonoPainter : neo::Painter {  // every character is size/2 wide
    void fillRect(const neo::Rect&, neo::Color, float) override {}
    void strokeRect(const neo::Rect&, neo::Color, float, float) override {}
    void fillCircle(neo::Vec2, float, neo::Color) override {}
    void polyline(const neo::Vec2*, int, neo::Color, float) override {}
    void text(neo::Vec2, const char*, const char*, neo::Color, float, neo::FontRole) override {}
    neo::Vec2 measureText(const char* s, const char* end, float size, neo::FontRole) override {
        size_t n = end ? static_cast<size_t>(end - s) : std::char_traits<char>::length(s);
        return {static_cast<float>(n) * size * 0.5f, size};
    }
};

static bool hasRun(const neo::RichText& rt, const std::string& text, neo::FontRole role) {
    for (const neo::TextRun& r : rt.runs)
        if (r.text.find(text) != std::string::npos && r.role == role) return true;
    return false;
}

static void testText() {
    std::printf("text\n");
    MonoPainter p;
    neo::Theme t = neo::Theme::light();
    t.fontSize = 20;  // characters are 10 px wide
    {  // Line spacing and code size are adjustable.
        const char* two = "one\ntwo\nthree";
        neo::TextStyle tight, loose;
        tight.lineSpacing = 1.0f;
        loose.lineSpacing = 2.0f;
        float h1 = neo::layoutMarkdown(p, t, two, 1000, tight).height, h2 = neo::layoutMarkdown(p, t, two, 1000, loose).height;
        CHECK(h2 > h1 * 1.8f);
        neo::TextStyle big;
        big.codeScale = 1.5f;
        neo::RichText a = neo::layoutMarkdown(p, t, "`code`", 1000), b = neo::layoutMarkdown(p, t, "`code`", 1000, big);
        CHECK(!a.runs.empty() && !b.runs.empty() && b.runs[0].size > a.runs[0].size * 1.5f);
    }
    {  // Inline styles and the copied text.
        neo::RichText rt = neo::layoutMarkdown(p, t, "Hello **bold** *it* `code` ~~gone~~", 1000);
        CHECK(rt.plain == "Hello bold it code gone");
        CHECK(hasRun(rt, "bold", neo::FontRole::TextBold) && hasRun(rt, "it", neo::FontRole::TextItalic));
        CHECK(hasRun(rt, "code", neo::FontRole::Mono) && hasRun(rt, "Hello", neo::FontRole::Text));
        bool struck = false;
        for (const neo::TextRun& r : rt.runs) struck = struck || (r.text == "gone" && r.strike);
        CHECK(struck);
        CHECK(!rt.boxes.empty());  // the inline code background
    }
    {  // snake_case and 2 * 3 are not markup.
        neo::RichText rt = neo::layoutMarkdown(p, t, "my_var_name and 2 * 3 * 4", 1000);
        CHECK(rt.plain == "my_var_name and 2 * 3 * 4");
        CHECK(!hasRun(rt, "var", neo::FontRole::TextItalic));
    }
    {  // Wrapping at spaces: each line fits; the copy keeps spaces, not line breaks.
        neo::RichText rt = neo::layoutMarkdown(p, t, "aaaa bbbb cccc dddd", 95);  // 9 characters per line
        float maxRight = 0;
        for (const neo::TextRun& r : rt.runs) maxRight = std::max(maxRight, r.box.right());
        CHECK(maxRight <= 95.5f);
        CHECK(rt.plain == "aaaa bbbb cccc dddd");
        CHECK(rt.height > 20 * 1.4f * 1.5f);  // more than one line
    }
    {  // A word longer than the line is broken.
        neo::RichText rt = neo::layoutMarkdown(p, t, "abcdefghijklmnopqrstuvwxyz", 100);
        CHECK(rt.plain == "abcdefghijklmnopqrstuvwxyz" && rt.runs.size() >= 3);
    }
    {  // Blocks: heading, list, code with its own copy text, table, quote, rule, link.
        std::string md = "# Title\n\n- one\n- two\n  - nested\n1. first\n\n```cpp\nint x = 1;\nreturn x;\n```\n\n"
                         "| A | B |\n|---|---|\n| 1 | 2 |\n\n> quoted\n\n---\nSee [docs](https://example.com) or https://x.org.";
        neo::RichText rt = neo::layoutMarkdown(p, t, md, 600);
        CHECK(hasRun(rt, "Title", neo::FontRole::Heading));
        CHECK(rt.code.size() == 1 && rt.code[0].lang == "cpp" && rt.code[0].code == "int x = 1;\nreturn x;");
        CHECK(rt.plain.find("int x = 1;\nreturn x;") != std::string::npos);
        CHECK(rt.plain.find("A\tB\n1\t2") != std::string::npos);
        CHECK(hasRun(rt, "quoted", neo::FontRole::TextItalic));
        CHECK(rt.links.size() == 2 && rt.links[0] == "https://example.com" && rt.links[1] == "https://x.org");
        float nestedX = -1, oneX = -1;
        for (const neo::TextRun& r : rt.runs) {
            if (r.text == "nested") nestedX = r.box.x;
            if (r.text == "one") oneX = r.box.x;
        }
        CHECK(nestedX > oneX && oneX > 0);  // list text indented, nested further
        CHECK(rt.plain.find("1. first") != std::string::npos);  // copied lists keep their numbers
    }
    {  // Streaming: an unclosed code fence runs to the end and is still a code block.
        neo::RichText rt = neo::layoutMarkdown(p, t, "Here:\n```python\nprint(1)", 600);
        CHECK(rt.code.size() == 1 && rt.code[0].code == "print(1)");
    }
    {  // Plain mode: no markup, newlines kept.
        neo::TextStyle st;
        st.markdown = false;
        neo::RichText rt = neo::layoutMarkdown(p, t, "**not bold**\nline 2", 600, st);
        CHECK(rt.plain == "**not bold**\nline 2");
    }
    {  // Hit testing and words.
        neo::RichText rt = neo::layoutMarkdown(p, t, "hello world", 1000);
        CHECK(neo::richTextHit(p, rt, {0, 5}) == 0);
        CHECK(neo::richTextHit(p, rt, {31, 5}) == 3);    // nearest boundary after "hel"
        CHECK(neo::richTextHit(p, rt, {900, 5}) == 11);  // past the end of the line
        int a = 0, b = 0;
        neo::richTextWord(rt, 8, a, b);
        CHECK(a == 6 && b == 11);
        CHECK(neo::richTextRunAt(rt, {5, 5}) >= 0 && neo::richTextRunAt(rt, {5, 500}) < 0);
    }
}

int main() {
    testCore();
    testText();
    testImGui();
    std::printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
