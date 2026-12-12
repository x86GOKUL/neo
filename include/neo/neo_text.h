// Rich text for Neo: Markdown laid out into lines, drawn with any Painter.
//
//     neo::RichText rt = neo::layoutMarkdown(painter, theme, text, width);
//     neo::drawRichText(painter, theme, rt, origin, selStart, selEnd);
//
// Supports what chat models write: paragraphs (a newline is a line break),
// # headings, **bold**, *italic*, ~~strike~~, `code`, ```fenced code```,
// - and 1. lists (nested by indent), > quotes, --- rules, | tables |, and
// [links](url) / bare http(s) links. Unclosed markup (text still streaming in)
// is shown as far as it goes.
//
// Every piece of text knows its place in `plain`, the text as it would be
// copied, so a toolkit adapter can add mouse selection and copying.
#pragma once

#include <string>
#include <vector>

#include "neo/neo_core.h"

namespace neo {

struct TextRun {
    Rect box;              // where it's drawn (box.y = top of the line)
    std::string text;
    FontRole role = FontRole::Text;
    float size = 0;
    Color color;
    bool underline = false, strike = false;
    int start = 0;         // offset of `text` in RichText::plain
    int link = -1;         // index into RichText::links, or -1
};

struct RichBox {           // backgrounds and lines: code blocks, quote bars, table cells, rules
    Rect r;
    Color fill;
    Color border{0, 0, 0, 0};
    float borderWidth = 0;
};

struct RichCode {          // a fenced code block, for a COPY button
    Rect box;
    std::string code, lang;
};

struct RichText {
    std::vector<RichBox> boxes;    // drawn first, in order
    std::vector<TextRun> runs;
    std::vector<RichCode> code;
    std::vector<std::string> links;
    std::string plain;             // the visible text, as copied
    float width = 0, height = 0;
};

struct TextStyle {
    float size = 0;           // 0 = theme.fontSize
    bool markdown = true;     // false: plain text (still wrapped and selectable)
    Color color{0, 0, 0, 0};  // transparent = theme.text
    float lineSpacing = 1.45f; // line height, in multiples of the size
    float codeScale = 0.92f;   // code size relative to the text size
};

RichText layoutMarkdown(Painter& p, const Theme& t, const std::string& text, float width,
                        const TextStyle& style = {});

// selStart..selEnd (offsets into rt.plain) is highlighted; equal = no selection.
void drawRichText(Painter& p, const Theme& t, const RichText& rt, Vec2 origin, int selStart = 0,
                  int selEnd = 0);

// The offset in rt.plain nearest to `local` (relative to the text's top-left).
int richTextHit(Painter& p, const RichText& rt, Vec2 local);
// The run under `local`, or -1.
int richTextRunAt(const RichText& rt, Vec2 local);
// Word around an offset (for double-click): [start, end).
void richTextWord(const RichText& rt, int at, int& start, int& end);

}  // namespace neo
