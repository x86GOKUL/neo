#include "chats.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "hf.h"  // splitJsonArray

namespace chats {

std::string serialize(const Chat& c) {
    // Header fields first, so parse() can read them without looking at messages.
    std::string s = "{\"title\":\"" + llm::jsonEscape(c.title) + "\",\"model\":\"" + llm::jsonEscape(c.model) +
                    "\",\"created\":" + std::to_string(c.created) + ",\n\"messages\":[\n";
    for (size_t i = 0; i < c.turns.size(); ++i) {
        const Turn& t = c.turns[i];
        char nums[160] = "";
        if (t.msg.role == "assistant" && t.stats.tokens > 0)
            std::snprintf(nums, sizeof nums, ",\"tokens\":%d,\"tps\":%.2f,\"ttft\":%.1f,\"context\":%d", t.stats.tokens,
                          t.stats.tokensPerSec, t.stats.firstTokenMs, t.stats.contextTokens);
        s += "{\"role\":\"" + llm::jsonEscape(t.msg.role) + "\",\"content\":\"" + llm::jsonEscape(t.msg.content) + "\"" +
             nums + "}" + (i + 1 < c.turns.size() ? ",\n" : "\n");
    }
    return s + "]}\n";
}

bool parse(const std::string& json, Chat& out) {
    out = Chat{};
    size_t m = json.find("\"messages\"");
    if (m == std::string::npos) return false;
    std::string head = json.substr(0, m);
    double created = 0;
    if (!llm::jsonString(head, "title", out.title)) return false;
    llm::jsonString(head, "model", out.model);
    llm::jsonNumber(head, "created", created);
    out.created = static_cast<long long>(created);
    for (const std::string& obj : hf::splitJsonArray(json.substr(m))) {
        Turn t;
        if (!llm::jsonString(obj, "role", t.msg.role) || !llm::jsonString(obj, "content", t.msg.content)) continue;
        double v = 0;
        if (llm::jsonNumber(obj, "tokens", v)) t.stats.tokens = static_cast<int>(v);
        if (llm::jsonNumber(obj, "tps", v)) t.stats.tokensPerSec = v;
        if (llm::jsonNumber(obj, "ttft", v)) t.stats.firstTokenMs = v;
        if (llm::jsonNumber(obj, "context", v)) t.stats.contextTokens = static_cast<int>(v);
        t.stats.done = true;
        out.turns.push_back(std::move(t));
    }
    return true;
}

std::string makeTitle(const std::string& first) {
    size_t start = first.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "Untitled";
    std::string line = first.substr(start, first.find_first_of("\r\n", start) - start);
    const size_t kMax = 48;
    if (line.size() > kMax) {
        size_t cut = kMax;
        while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) --cut;  // keep UTF-8 whole
        line = line.substr(0, cut) + "...";
    }
    return line;
}

namespace {

bool readAll(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

}  // namespace

bool save(const std::wstring& dir, Chat& c) {
    ::CreateDirectoryW(dir.c_str(), nullptr);
    if (c.created == 0) c.created = static_cast<long long>(std::time(nullptr));
    if (c.file.empty()) {
        for (int n = 0; n < 100 && c.file.empty(); ++n) {  // unique name, even for chats made in the same second
            std::wstring name = dir + L"\\chat_" + std::to_wstring(c.created) + (n ? L"_" + std::to_wstring(n) : L"") + L".json";
            if (::GetFileAttributesW(name.c_str()) == INVALID_FILE_ATTRIBUTES) c.file = name;
        }
    }
    // Write a temp file and swap it in, so a crash never leaves half a chat.
    std::wstring temp = c.file + L".tmp";
    FILE* f = _wfopen(temp.c_str(), L"wb");
    if (!f) return false;
    std::string s = serialize(c);
    bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = std::fclose(f) == 0 && ok;
    return ok && ::MoveFileExW(temp.c_str(), c.file.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool load(const std::wstring& file, Chat& out) {
    std::string s;
    if (!readAll(file, s) || !parse(s, out)) return false;
    out.file = file;
    return true;
}

std::vector<Chat> list(const std::wstring& dir) {
    std::vector<Chat> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW((dir + L"\\chat_*.json").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        Chat c;
        if (load(dir + L"\\" + fd.cFileName, c)) {
            c.turns.clear();
            out.push_back(std::move(c));
        }
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    std::sort(out.begin(), out.end(), [](const Chat& a, const Chat& b) { return a.created > b.created; });
    return out;
}

}  // namespace chats
