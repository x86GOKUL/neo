#include "neo/neo_text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace neo {
namespace {

enum : unsigned { kBold = 1, kItalic = 2, kCode = 4, kStrike = 8 };

struct Span {
    std::string text;
    unsigned style = 0;
    int link = -1;
};

bool isWordChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

size_t nextChar(const std::string& s, size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}

// Inline markup of one line -> spans.
void parseInline(const std::string& s, std::vector<Span>& out, std::vector<std::string>& links) {
    unsigned style = 0;
    std::string cur;
    auto flush = [&](int link = -1) {
        if (!cur.empty()) out.push_back({cur, style, link});
        cur.clear();
    };
    size_t i = 0, n = s.size();
    auto at = [&](size_t k) -> unsigned char { return k < n ? static_cast<unsigned char>(s[k]) : 0; };
    while (i < n) {
        unsigned char c = at(i);
        unsigned char prev = i > 0 ? at(i - 1) : ' ';
        if (c == '\\' && i + 1 < n && std::ispunct(at(i + 1))) {
            cur += s[i + 1];
            i += 2;
        } else if (c == '`') {
            size_t ticks = 0;
            while (at(i + ticks) == '`') ++ticks;
            std::string fence(ticks, '`');
            size_t close = s.find(fence, i + ticks);
            flush();
            std::string code = s.substr(i + ticks, close == std::string::npos ? std::string::npos : close - i - ticks);
            if (code.size() >= 2 && code.front() == ' ' && code.back() == ' ') code = code.substr(1, code.size() - 2);
            out.push_back({code, style | kCode, -1});
            i = close == std::string::npos ? n : close + ticks;
        } else if ((c == '*' || c == '_') && at(i + 1) == c) {
            bool open = !(style & kBold);
            bool ok = c == '*' || (open ? !isWordChar(prev) : !isWordChar(at(i + 2)));
            if (ok && open && (at(i + 2) == ' ' || at(i + 2) == 0)) ok = false;  // "** " is not markup
            if (ok) {
                flush();
                style ^= kBold;
            } else {
                cur += s.substr(i, 2);
            }
            i += 2;
        } else if (c == '~' && at(i + 1) == '~') {
            flush();
            style ^= kStrike;
            i += 2;
        } else if (c == '*' || c == '_') {
            bool open = !(style & kItalic);
            bool ok = open ? (at(i + 1) != ' ' && at(i + 1) != 0) : prev != ' ';
            if (c == '_') ok = ok && (open ? !isWordChar(prev) : !isWordChar(at(i + 1)));
            if (ok) {
                flush();
                style ^= kItalic;
            } else {
                cur += static_cast<char>(c);
            }
            ++i;
        } else if (c == '[') {
            size_t mid = s.find("](", i);
            size_t close = mid == std::string::npos ? std::string::npos : s.find(')', mid + 2);
            if (close != std::string::npos && s.find('\n', i) > close) {
                flush();
                links.push_back(s.substr(mid + 2, close - mid - 2));
                cur = s.substr(i + 1, mid - i - 1);
                flush(static_cast<int>(links.size()) - 1);
                i = close + 1;
            } else {
                cur += static_cast<char>(c);
                ++i;
            }
        } else if ((c == 'h') && !isWordChar(prev) && (s.compare(i, 7, "http://") == 0 || s.compare(i, 8, "https://") == 0)) {
            size_t end = i;
            while (end < n && at(end) != ' ' && at(end) != '\t') ++end;
            while (end > i && std::strchr(".,;:!?)\"'*_", s[end - 1])) --end;  // trailing punctuation isn't part of it
            flush();
            links.push_back(s.substr(i, end - i));
            cur = links.back();
            flush(static_cast<int>(links.size()) - 1);
            i = end;
        } else {
            cur += static_cast<char>(c);
            ++i;
        }
    }
    flush();
}

struct Layout {
    Painter& p;
    const Theme& t;
    RichText& rt;
    float base;  // body text size
    Color ink;
    float spacing = 1.45f, codeScale = 0.92f;

    float x0 = 0, right = 0, y = 0, cx = 0, lineH = 0;
    bool lineEmpty = true, wrapped = false;
    int lastCodeBox = -1;

    FontRole roleFor(unsigned style, FontRole plainRole) const {
        if (style & kCode) return FontRole::Mono;
        bool b = (style & kBold) != 0 || plainRole == FontRole::TextBold || plainRole == FontRole::Heading;
        bool it = (style & kItalic) != 0 || plainRole == FontRole::TextItalic;
        if (plainRole == FontRole::Heading) return FontRole::Heading;
        if (b && it) return FontRole::TextBoldItalic;
        if (b) return FontRole::TextBold;
        if (it) return FontRole::TextItalic;
        return plainRole;
    }

    void startLine(float size) {
        cx = x0;
        lineH = std::round(size * spacing);
        lineEmpty = true;
        wrapped = false;
        lastCodeBox = -1;
    }
    void endLine(bool hardBreak) {
        y += lineH;
        cx = x0;
        lineEmpty = true;
        lastCodeBox = -1;
        if (hardBreak) rt.plain += '\n';
    }

    void place(const std::string& s, FontRole role, float size, Color c, unsigned style, int link, float w) {
        float textSize = (style & kCode) ? std::round(size * codeScale) : size;
        if (style & kCode) {  // background behind inline code, merged along the line
            Rect bg{cx - 2, y + 2, w + 4, lineH - 4};
            if (lastCodeBox >= 0 && std::fabs(rt.boxes[lastCodeBox].r.right() - 2 - cx) < 0.5f)
                rt.boxes[lastCodeBox].r.w = bg.right() - rt.boxes[lastCodeBox].r.x;
            else {
                rt.boxes.push_back({bg, t.track, {0, 0, 0, 0}, 0});
                lastCodeBox = static_cast<int>(rt.boxes.size()) - 1;
            }
        } else {
            lastCodeBox = -1;
        }
        bool u = link >= 0, st = (style & kStrike) != 0;
        if (!rt.runs.empty()) {
            TextRun& last = rt.runs.back();
            if (last.box.y == y && last.role == role && last.size == textSize && last.link == link && last.underline == u &&
                last.strike == st && std::fabs(last.box.right() - cx) < 0.5f &&
                last.start + static_cast<int>(last.text.size()) == static_cast<int>(rt.plain.size()) &&
                last.color.r == c.r && last.color.g == c.g && last.color.b == c.b && last.color.a == c.a) {
                last.text += s;
                last.box.w += w;
                rt.plain += s;
                cx += w;
                lineEmpty = false;
                return;
            }
        }
        TextRun r;
        r.box = {cx, y, w, lineH};
        r.text = s;
        r.role = role;
        r.size = textSize;
        r.color = c;
        r.underline = u;
        r.strike = st;
        r.link = link;
        r.start = static_cast<int>(rt.plain.size());
        rt.runs.push_back(r);
        rt.plain += s;
        cx += w;
        lineEmpty = false;
    }

    float measure(const std::string& s, size_t a, size_t b, FontRole role, float size) {
        return p.measureText(s.c_str() + a, s.c_str() + b, size, role).x;
    }

    // Flows spans between x0 and right, from y. Leaves y below the last line.
    void flow(const std::vector<Span>& spans, float size, FontRole plainRole, Color c) {
        startLine(size);
        for (const Span& sp : spans) {
            FontRole role = roleFor(sp.style, plainRole);
            float msize = (sp.style & kCode) ? std::round(size * codeScale) : size;
            Color col = sp.link >= 0 ? t.secondary.darken(0.25f) : c;
            const std::string& s = sp.text;
            size_t i = 0;
            while (i < s.size()) {
                bool space = s[i] == ' ';
                size_t j = i;
                while (j < s.size() && (s[j] == ' ') == space) ++j;
                if (space) {
                    float w = measure(s, i, j, role, msize);
                    if (wrapped && lineEmpty) {
                        rt.plain += s.substr(i, j - i);  // spaces at a wrap point aren't drawn
                    } else if (cx + w > right && !lineEmpty) {
                        rt.plain += s.substr(i, j - i);
                        endLine(false);
                        wrapped = true;
                    } else {
                        place(s.substr(i, j - i), role, size, col, sp.style, sp.link, w);
                    }
                } else {
                    size_t a = i;
                    while (a < j) {
                        float w = measure(s, a, j, role, msize);
                        if (cx + w <= right || (lineEmpty && w <= right - x0)) {
                            if (cx + w > right) {  // only when it fits on a line of its own
                                endLine(false);
                                wrapped = true;
                            }
                            place(s.substr(a, j - a), role, size, col, sp.style, sp.link, w);
                            break;
                        }
                        if (!lineEmpty && w <= right - x0) {
                            endLine(false);
                            wrapped = true;
                            continue;
                        }
                        // Longer than a whole line: break it where it reaches the edge.
                        size_t b = a, fit = a;
                        while (b < j) {
                            size_t nb = nextChar(s, b);
                            if (cx + measure(s, a, nb, role, msize) > right) break;
                            fit = b = nb;
                        }
                        if (fit == a) fit = nextChar(s, a);  // at least one character per line
                        place(s.substr(a, fit - a), role, size, col, sp.style, sp.link, measure(s, a, fit, role, msize));
                        a = fit;
                        if (a < j) {
                            endLine(false);
                            wrapped = true;
                        }
                    }
                }
                i = j;
            }
        }
        endLine(false);
    }

    void line(const std::string& text, bool markdown, float size, FontRole role, Color c) {
        std::vector<Span> spans;
        if (markdown) parseInline(text, spans, rt.links);
        else spans.push_back({text, 0, -1});
        flow(spans, size, role, c);
    }
};

// ---------------------------------------------------------------------------
// Block structure
// ---------------------------------------------------------------------------

std::string trimLeft(const std::string& s, size_t& indent) {
    size_t i = 0;
    indent = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
        indent += s[i] == '\t' ? 4 : 1;
        ++i;
    }
    return s.substr(i);
}

bool isRule(const std::string& s) {
    if (s.size() < 3) return false;
    char c = s[0];
    if (c != '-' && c != '*' && c != '_') return false;
    int count = 0;
    for (char x : s) {
        if (x == c) ++count;
        else if (x != ' ') return false;
    }
    return count >= 3;
}

// "- item", "* item", "+ item", "12. item", "3) item" -> marker length (0 if not a list item)
size_t listMarker(const std::string& s, bool& ordered) {
    ordered = false;
    if (s.size() >= 2 && (s[0] == '-' || s[0] == '*' || s[0] == '+') && s[1] == ' ') return 2;
    size_t i = 0;
    while (i < s.size() && i < 9 && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    if (i > 0 && i + 1 < s.size() && (s[i] == '.' || s[i] == ')') && s[i + 1] == ' ') {
        ordered = true;
        return i + 2;
    }
    return 0;
}

std::vector<std::string> tableCells(const std::string& line) {
    std::vector<std::string> cells;
    std::string s = line;
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r')) s.pop_back();
    size_t a = s.empty() || s[0] != '|' ? 0 : 1;
    if (!s.empty() && s.back() == '|') s.pop_back();
    std::string cur;
    for (size_t i = a; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '|') {
            cur += '|';
            ++i;
        } else if (s[i] == '|') {
            cells.push_back(cur);
            cur.clear();
        } else {
            cur += s[i];
        }
    }
    cells.push_back(cur);
    for (std::string& c : cells) {
        size_t b = c.find_first_not_of(' '), e = c.find_last_not_of(' ');
        c = b == std::string::npos ? "" : c.substr(b, e - b + 1);
    }
    return cells;
}

bool isTableSeparator(const std::string& s) {
    if (s.find('-') == std::string::npos || s.find('|') == std::string::npos) return false;
    for (char c : s)
        if (c != '|' && c != '-' && c != ':' && c != ' ' && c != '\r') return false;
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

RichText layoutMarkdown(Painter& p, const Theme& t, const std::string& text, float width, const TextStyle& style) {
    RichText rt;
    rt.width = width;
    float size = style.size > 0 ? style.size : t.fontSize;
    Color ink = style.color.a ? style.color : t.text;
    Layout L{p, t, rt, size, ink};
    L.spacing = std::clamp(style.lineSpacing, 1.0f, 3.0f);
    L.codeScale = std::clamp(style.codeScale, 0.5f, 2.0f);
    float gap = std::round(size * 0.55f);
    float pad = std::round(size * 0.6f);

    std::vector<std::string> lines;
    for (size_t a = 0; a <= text.size();) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        std::string l = text.substr(a, b - a);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(l);
        a = b + 1;
    }

    auto blockGap = [&] {
        if (L.y > 0) L.y += gap;
        if (!rt.plain.empty() && rt.plain.back() != '\n') rt.plain += '\n';
        if (!rt.plain.empty()) rt.plain += '\n';
    };

    if (!style.markdown) {
        for (size_t i = 0; i < lines.size(); ++i) {
            L.x0 = 0;
            L.right = width;
            L.line(lines[i], false, size, FontRole::Text, ink);
            if (i + 1 < lines.size()) rt.plain += '\n';
        }
        rt.height = L.y;
        return rt;
    }

    bool inPara = false;  // consecutive text lines form one paragraph (no gap between them)
    for (size_t i = 0; i < lines.size(); ++i) {
        size_t indent = 0;
        std::string s = trimLeft(lines[i], indent);
        if (s.empty()) {
            inPara = false;
            continue;
        }
        L.x0 = 0;
        L.right = width;

        // Fenced code block.
        if (s.compare(0, 3, "```") == 0 || s.compare(0, 3, "~~~") == 0) {
            std::string fence = s.substr(0, 3), lang = s.substr(3);
            while (!lang.empty() && lang.back() == ' ') lang.pop_back();
            std::string code;
            size_t j = i + 1;
            for (; j < lines.size(); ++j) {
                size_t ind2 = 0;
                if (trimLeft(lines[j], ind2).compare(0, 3, fence) == 0) break;
                code += (j > i + 1 ? "\n" : "") + lines[j];
            }
            blockGap();
            inPara = false;
            float headH = std::round(size * 1.7f);
            float top = L.y;
            size_t boxIndex = rt.boxes.size();
            rt.boxes.push_back({});  // filled in below, once the height is known
            float bw = std::max(1.0f, std::round(t.borderWidth * 0.67f));
            if (!lang.empty()) {
                float ls = std::round(size * 0.8f);
                L.x0 = pad;
                L.right = width - pad;
                L.y = top + std::round((headH - ls * L.spacing) * 0.5f);
                L.flow({{lang, 0, -1}}, ls, FontRole::TextBold, t.textMuted);
                rt.plain += '\n';
            }
            L.x0 = pad;
            L.right = width - pad;
            L.y = top + headH;
            size_t codeStart = rt.plain.size();
            std::vector<std::string> codeLines;
            for (size_t a = 0; a <= code.size();) {
                size_t b = code.find('\n', a);
                if (b == std::string::npos) b = code.size();
                codeLines.push_back(code.substr(a, b - a));
                a = b + 1;
            }
            for (size_t k = 0; k < codeLines.size(); ++k) {
                std::string cl = codeLines[k];
                for (size_t tab; (tab = cl.find('\t')) != std::string::npos;) cl.replace(tab, 1, "    ");
                L.flow({{cl.empty() ? " " : cl, kCode, -1}}, size, FontRole::Mono, ink);
                if (k + 1 < codeLines.size()) rt.plain += '\n';
            }
            // Inline-code backgrounds aren't wanted inside the block: drop them.
            rt.boxes.erase(std::remove_if(rt.boxes.begin() + static_cast<long>(boxIndex) + 1, rt.boxes.end(),
                                          [&](const RichBox& b) { return b.r.y >= top; }),
                           rt.boxes.end());
            (void)codeStart;
            float bottom = L.y + pad;
            Color fill = t.track.mix(t.surface, 0.35f);
            rt.boxes[boxIndex] = {{0, top, width, bottom - top}, fill, t.border, bw};
            rt.boxes.push_back({{0, top + headH - bw, width, bw}, t.border, {0, 0, 0, 0}, 0});  // under the header
            rt.code.push_back({{0, top, width, bottom - top}, code, lang});
            L.y = bottom;
            i = j;  // skip the closing fence (or run to the end while streaming)
            continue;
        }

        // Rule.
        if (isRule(s) && indent < 4) {
            blockGap();
            inPara = false;
            rt.boxes.push_back({{0, L.y + gap * 0.5f, width, std::max(2.0f, t.borderWidth * 0.67f)}, t.border, {0, 0, 0, 0}, 0});
            L.y += gap;
            continue;
        }

        // Heading.
        if (s[0] == '#') {
            size_t level = 0;
            while (level < s.size() && s[level] == '#') ++level;
            if (level <= 6 && level < s.size() && s[level] == ' ') {
                blockGap();
                inPara = false;
                static const float kScale[] = {1.6f, 1.35f, 1.18f, 1.06f, 1.0f, 1.0f};
                float hs = std::round(size * kScale[level - 1]);
                std::string body = s.substr(level + 1);
                while (!body.empty() && (body.back() == '#' || body.back() == ' ')) body.pop_back();
                L.line(body, true, hs, level <= 2 ? FontRole::Heading : FontRole::TextBold, ink);
                continue;
            }
        }

        // Table: a header row followed by a |---|---| separator.
        if (s[0] == '|' && i + 1 < lines.size() && isTableSeparator(lines[i + 1])) {
            blockGap();
            inPara = false;
            std::vector<std::vector<std::string>> rows{tableCells(s)};
            size_t j = i + 2;
            for (; j < lines.size(); ++j) {
                size_t ind2 = 0;
                std::string r = trimLeft(lines[j], ind2);
                if (r.empty() || r[0] != '|') break;
                rows.push_back(tableCells(r));
            }
            size_t cols = rows[0].size();
            float cpad = std::round(size * 0.5f);
            float bw = std::max(1.0f, std::round(t.borderWidth * 0.67f));
            // Natural widths (one line per cell), shrunk to fit if needed.
            std::vector<float> natural(cols, 0), colW(cols, 0);
            for (size_t r = 0; r < rows.size(); ++r)
                for (size_t c = 0; c < cols && c < rows[r].size(); ++c) {
                    std::vector<Span> spans;
                    parseInline(rows[r][c], spans, rt.links);
                    float w = 0;
                    for (const Span& sp : spans)
                        w += p.measureText(sp.text.c_str(), nullptr, size, L.roleFor(sp.style, r == 0 ? FontRole::TextBold : FontRole::Text)).x;
                    natural[c] = std::max(natural[c], w + 2 * cpad + 2);
                }
            rt.links.clear();  // measured only; the real pass below adds them again
            float total = 0;
            for (float w : natural) total += w;
            if (total <= width) {
                colW = natural;
            } else {
                float share = width / static_cast<float>(cols), left = width, need = 0;
                for (size_t c = 0; c < cols; ++c) {
                    colW[c] = std::min(natural[c], share);
                    left -= colW[c];
                    need += natural[c] - colW[c];
                }
                for (size_t c = 0; c < cols && need > 0; ++c) colW[c] += left * (natural[c] - colW[c]) / need;
            }
            float tableW = 0;
            for (float w : colW) tableW += w;
            for (size_t r = 0; r < rows.size(); ++r) {
                float top = L.y, rowBottom = top;
                float x = 0;
                size_t firstBox = rt.boxes.size();
                for (size_t c = 0; c < cols; ++c) {
                    L.x0 = x + cpad;
                    L.right = x + colW[c] - cpad;
                    L.y = top + cpad * 0.5f;
                    std::string cell = c < rows[r].size() ? rows[r][c] : "";
                    L.line(cell.empty() ? " " : cell, true, size, r == 0 ? FontRole::TextBold : FontRole::Text, ink);
                    rowBottom = std::max(rowBottom, L.y + cpad * 0.5f);
                    if (c + 1 < cols) rt.plain += '\t';
                    x += colW[c];
                }
                rt.plain += '\n';
                // Cell outlines (and the header's fill), behind the text.
                std::vector<RichBox> cells;
                x = 0;
                for (size_t c = 0; c < cols; ++c) {
                    cells.push_back({{x, top, colW[c] + bw, rowBottom - top + bw}, r == 0 ? t.track : Color{0, 0, 0, 0}, t.border, bw});
                    x += colW[c];
                }
                rt.boxes.insert(rt.boxes.begin() + static_cast<long>(firstBox), cells.begin(), cells.end());
                L.y = rowBottom;
            }
            L.y += bw;
            (void)tableW;
            i = j - 1;
            continue;
        }

        // Quote.
        if (s[0] == '>') {
            std::string body = s.size() > 1 && s[1] == ' ' ? s.substr(2) : s.substr(1);
            if (!inPara) blockGap();
            inPara = true;
            float top = L.y;
            L.x0 = std::round(size * 0.9f);
            L.line(body.empty() ? " " : body, true, size, FontRole::TextItalic, ink.mix(t.textMuted, 0.4f));
            rt.boxes.push_back({{0, top, std::max(3.0f, t.borderWidth), L.y - top}, t.textMuted, {0, 0, 0, 0}, 0});
            continue;
        }

        // List item.
        bool ordered = false;
        if (size_t ml = listMarker(s, ordered)) {
            if (!inPara) blockGap();
            else rt.plain += '\n';
            inPara = true;
            float step = std::round(size * 1.3f);
            float left = static_cast<float>(std::min<size_t>(indent / 2, 6)) * step;
            std::string marker = ordered ? s.substr(0, ml - 1) : "\xE2\x80\xA2";  // the number, or a bullet
            float mw = std::max(p.measureText(marker.c_str(), nullptr, size, FontRole::TextBold).x + std::round(size * 0.5f), step);
            L.x0 = left;
            L.right = width;
            float top = L.y;
            L.startLine(size);
            L.place(marker, FontRole::TextBold, size, ordered ? ink : t.textMuted, 0, -1,
                    p.measureText(marker.c_str(), nullptr, size, FontRole::TextBold).x);
            rt.plain += ' ';
            L.y = top;
            L.x0 = left + mw;
            L.line(s.substr(ml), true, size, FontRole::Text, ink);
            continue;
        }

        // Paragraph line (a newline in the text is a line break).
        if (!inPara) blockGap();
        else rt.plain += '\n';
        inPara = true;
        L.x0 = 0;
        L.line(lines[i].substr(std::min(indent, lines[i].size())), true, size, FontRole::Text, ink);
    }
    rt.height = L.y;
    return rt;
}

// ---------------------------------------------------------------------------
// Drawing and hit testing
// ---------------------------------------------------------------------------

namespace {
float prefixWidth(Painter& p, const TextRun& r, int chars) {
    chars = std::clamp(chars, 0, static_cast<int>(r.text.size()));
    return p.measureText(r.text.c_str(), r.text.c_str() + chars, r.size, r.role).x;
}
}  // namespace

void drawRichText(Painter& p, const Theme& t, const RichText& rt, Vec2 o, int selStart, int selEnd) {
    if (selStart > selEnd) std::swap(selStart, selEnd);
    for (const RichBox& b : rt.boxes) {
        Rect r{o.x + b.r.x, o.y + b.r.y, b.r.w, b.r.h};
        if (b.fill.a) p.fillRect(r, b.fill, 0);
        if (b.border.a && b.borderWidth > 0) p.strokeRect(r, b.border, b.borderWidth, 0);
    }
    Color hl = t.primary.withAlpha(140);
    for (const TextRun& r : rt.runs) {
        int len = static_cast<int>(r.text.size());
        if (selEnd > r.start && selStart < r.start + len) {
            float x1 = prefixWidth(p, r, selStart - r.start), x2 = prefixWidth(p, r, selEnd - r.start);
            p.fillRect({o.x + r.box.x + x1, o.y + r.box.y, x2 - x1, r.box.h}, hl, 0);
        }
        float th = p.measureText("Ag", nullptr, r.size, r.role).y;
        float ty = std::round(o.y + r.box.y + (r.box.h - th) * 0.5f);
        p.text({o.x + r.box.x, ty}, r.text.c_str(), r.text.c_str() + len, r.color, r.size, r.role);
        float lw = std::max(1.0f, std::round(r.size / 14.0f));
        if (r.underline) p.fillRect({o.x + r.box.x, ty + th - lw, r.box.w, lw}, r.color, 0);
        if (r.strike) p.fillRect({o.x + r.box.x, ty + std::round(th * 0.55f), r.box.w, lw}, r.color, 0);
    }
}

int richTextRunAt(const RichText& rt, Vec2 q) {
    for (size_t i = 0; i < rt.runs.size(); ++i) {
        const Rect& b = rt.runs[i].box;
        if (q.x >= b.x && q.x < b.right() && q.y >= b.y && q.y < b.bottom()) return static_cast<int>(i);
    }
    return -1;
}

int richTextHit(Painter& p, const RichText& rt, Vec2 q) {
    if (rt.runs.empty()) return 0;
    // The line: runs whose band contains q.y, else the nearest band.
    float bestD = 1e30f, lineY = 0;
    for (const TextRun& r : rt.runs) {
        float d = q.y < r.box.y ? r.box.y - q.y : (q.y >= r.box.bottom() ? q.y - r.box.bottom() + 0.01f : 0.0f);
        if (d < bestD) {
            bestD = d;
            lineY = r.box.y;
        }
    }
    const TextRun* first = nullptr;
    const TextRun* last = nullptr;
    for (const TextRun& r : rt.runs) {
        if (r.box.y != lineY) continue;
        if (!first || r.box.x < first->box.x) first = &r;
        if (!last || r.box.right() > last->box.right()) last = &r;
        if (q.x >= r.box.x && q.x < r.box.right()) {
            // Nearest character boundary inside this run.
            int bestI = 0;
            float bestDx = 1e30f;
            for (size_t i = 0;;) {
                float x = r.box.x + prefixWidth(p, r, static_cast<int>(i));
                float dx = std::fabs(x - q.x);
                if (dx < bestDx) {
                    bestDx = dx;
                    bestI = static_cast<int>(i);
                }
                if (i >= r.text.size() || x > q.x) break;
                i = nextChar(r.text, i);
            }
            return r.start + bestI;
        }
    }
    if (first && q.x < first->box.x) return first->start;
    return last ? last->start + static_cast<int>(last->text.size()) : 0;
}

void richTextWord(const RichText& rt, int at, int& start, int& end) {
    const std::string& s = rt.plain;
    int n = static_cast<int>(s.size());
    at = std::clamp(at, 0, n);
    start = end = at;
    auto word = [&](int i) { return i >= 0 && i < n && isWordChar(static_cast<unsigned char>(s[i])); };
    if (!word(at) && word(at - 1)) --at;
    if (!word(at)) {
        end = std::min(n, at + 1);
        return;
    }
    start = end = at;
    while (word(start - 1)) --start;
    while (word(end)) ++end;
}

}  // namespace neo
