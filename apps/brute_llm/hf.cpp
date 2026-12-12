#include "hf.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

#include "engine.h"  // jsonString / jsonNumber
#include "gguf.h"

namespace hf {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

std::vector<std::string> splitJsonArray(const std::string& json) {
    std::vector<std::string> out;
    int depth = 0;
    bool inString = false, escape = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < json.size(); ++i) {
        char c = json[i];
        if (inString) {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == '{') {
            if (depth++ == 0) start = i;
        } else if (c == '}') {
            if (--depth == 0) out.push_back(json.substr(start, i - start + 1));
        }
    }
    return out;
}

std::string urlEncode(const std::string& s, bool keepSlash) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || (keepSlash && c == '/')) {
            out += static_cast<char>(c);
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

bool splitPart(const std::string& name, int& part, int& count, std::string& base) {
    // ...-00001-of-00003.gguf
    std::size_t of = name.rfind("-of-");
    if (of == std::string::npos || of < 6 || name.size() < of + 4 + 5 + 5) return false;
    std::size_t dash = name.rfind('-', of - 1);
    if (dash == std::string::npos) return false;
    part = std::atoi(name.c_str() + dash + 1);
    count = std::atoi(name.c_str() + of + 4);
    std::size_t ext = name.find('.', of);
    if (part <= 0 || count <= 1 || ext == std::string::npos) return false;
    base = name.substr(0, dash) + name.substr(ext);
    return true;
}

namespace {
std::mutex g_tokenMutex;
std::string g_token;
std::string token() {
    std::lock_guard<std::mutex> lock(g_tokenMutex);
    return g_token;
}
}  // namespace

void setToken(const std::string& t) {
    std::lock_guard<std::mutex> lock(g_tokenMutex);
    g_token = t;
}
bool hasToken() { return !token().empty(); }

// The token on disk is encrypted for this Windows user (DPAPI): other users and
// other PCs can't read the file.
bool saveToken(const std::wstring& file, const std::string& t) {
    if (t.empty()) return ::DeleteFileW(file.c_str()) || ::GetLastError() == ERROR_FILE_NOT_FOUND;
    DATA_BLOB in{static_cast<DWORD>(t.size()), reinterpret_cast<BYTE*>(const_cast<char*>(t.data()))}, out{};
    if (!::CryptProtectData(&in, L"BRUTE-LLM Hugging Face token", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return false;
    bool ok = false;
    if (FILE* f = _wfopen(file.c_str(), L"wb")) {
        ok = std::fwrite(out.pbData, 1, out.cbData, f) == out.cbData;
        ok = std::fclose(f) == 0 && ok;
    }
    ::LocalFree(out.pbData);
    return ok;
}

std::string loadToken(const std::wstring& file) {
    std::string blob;
    if (FILE* f = _wfopen(file.c_str(), L"rb")) {
        char buf[4096];
        blob.assign(buf, std::fread(buf, 1, sizeof buf, f));
        std::fclose(f);
    }
    if (blob.empty()) return {};
    DATA_BLOB in{static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE*>(blob.data())}, out{};
    if (!::CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string t(reinterpret_cast<char*>(out.pbData), out.cbData);
    ::SecureZeroMemory(out.pbData, out.cbData);
    ::LocalFree(out.pbData);
    return t;
}

namespace {

std::wstring widen(const std::string& s) {
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// One HTTPS GET to huggingface.co. Redirects (to its file CDN) are followed by
// hand, so the token goes to huggingface.co only, never to another host.
// `sink` receives the body in chunks and returns false to stop.
struct Get {
    HINTERNET session = nullptr, conn = nullptr, req = nullptr;
    int status = 0;
    double length = -1;  // Content-Length, or -1
    ~Get() { close(); }
    void close() {
        if (req) ::WinHttpCloseHandle(req);
        if (conn) ::WinHttpCloseHandle(conn);
        if (session) ::WinHttpCloseHandle(session);
        req = conn = session = nullptr;
    }
    bool open(const std::string& path, const std::string& range, std::string& error) {
        session = ::WinHttpOpen(L"BRUTE-LLM/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (!session) session = ::WinHttpOpen(L"BRUTE-LLM/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
        if (!session) {
            error = "Could not open a connection";
            return false;
        }
        ::WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
        std::wstring host = L"huggingface.co", target = widen(path);
        const std::string tok = token();
        for (int hop = 0;; ++hop) {
            if (req) ::WinHttpCloseHandle(req);
            if (conn) ::WinHttpCloseHandle(conn);
            req = nullptr;
            conn = ::WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
            req = conn ? ::WinHttpOpenRequest(conn, L"GET", target.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
            if (!req || hop > 6) {
                error = req ? "Too many redirects" : "Could not open a connection";
                return false;
            }
            DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            ::WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
            std::wstring headers = range.empty() ? L"" : L"Range: bytes=" + widen(range) + L"\r\n";
            if (!tok.empty() && host == L"huggingface.co") headers += L"Authorization: Bearer " + widen(tok) + L"\r\n";
            if (!::WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                      headers.empty() ? 0 : static_cast<DWORD>(-1L), nullptr, 0, 0, 0) ||
                !::WinHttpReceiveResponse(req, nullptr)) {
                error = "No connection to Hugging Face (error " + std::to_string(::GetLastError()) + ")";
                return false;
            }
            DWORD code = 0, size = sizeof code;
            ::WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr);
            status = static_cast<int>(code);
            if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) break;
            wchar_t loc[4096] = {};
            DWORD locSize = sizeof loc;
            if (!::WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, nullptr, loc, &locSize, nullptr)) {
                error = "Bad redirect from Hugging Face";
                return false;
            }
            std::wstring l = loc;
            if (l.rfind(L"https://", 0) == 0) {
                size_t slash = l.find(L'/', 8);
                host = l.substr(8, slash == std::wstring::npos ? std::wstring::npos : slash - 8);
                target = slash == std::wstring::npos ? L"/" : l.substr(slash);
            } else if (!l.empty() && l[0] == L'/') {
                target = l;
            } else {
                error = "Bad redirect from Hugging Face";
                return false;
            }
        }
        wchar_t len[32] = {};
        DWORD lenSize = sizeof len;
        if (::WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, len, &lenSize, nullptr)) length = _wtof(len);
        if (status == 401 || status == 403)
            error = tok.empty() ? "This model is gated: accept its terms on its huggingface.co page, then add your token with TOKEN"
                                : "No access: accept this model's terms on huggingface.co (or check your token)";
        else if (status == 404) error = "Not found on Hugging Face";
        else if (status >= 400) error = "Hugging Face answered " + std::to_string(status);
        return status < 400;
    }    template <class Sink>
    bool read(Sink&& sink, std::string& error) {
        char buf[65536];
        for (;;) {
            DWORD got = 0;
            if (!::WinHttpReadData(req, buf, sizeof buf, &got)) {
                error = "Connection lost";
                return false;
            }
            if (got == 0) return true;
            if (!sink(buf, got)) return false;
        }
    }
};

bool getText(const std::string& path, std::string& out, std::string& error) {
    Get g;
    out.clear();
    if (!g.open(path, "", error)) return false;
    return g.read([&](const char* p, DWORD n) { out.append(p, n); return out.size() < (64u << 20); }, error);
}

}  // namespace

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------

bool search(const std::string& query, std::vector<Repo>& out, std::string& error) {
    out.clear();
    std::string body;
    std::string path = "/api/models?filter=gguf&sort=downloads&direction=-1&limit=40";
    if (!query.empty()) path += "&search=" + urlEncode(query);
    if (!getText(path, body, error)) return false;
    for (const std::string& obj : splitJsonArray(body)) {
        Repo r;
        if (!llm::jsonString(obj, "id", r.id)) continue;
        llm::jsonNumber(obj, "downloads", r.downloads);
        llm::jsonNumber(obj, "likes", r.likes);
        out.push_back(std::move(r));
    }
    return true;
}

// GGUF files that go with a model but aren't one: vision projectors, speculative
// decoding drafts and MTP heads, importance matrices.
bool isAddOn(const std::string& path) {
    std::string lower = path;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string name = lower.substr(lower.find_last_of('/') + 1);
    std::string folder = lower.find('/') == std::string::npos ? "" : lower.substr(0, lower.find('/'));
    for (const char* word : {"mmproj", "imatrix", "draft", "eagle", "dflash"})
        if (name.find(word) != std::string::npos) return true;
    if (name.compare(0, 4, "mtp-") == 0 || name.compare(0, 4, "mtp_") == 0) return true;
    return folder == "mtp" || folder == "draft" || folder == "drafts";
}

bool listFiles(const std::string& repo, std::vector<ModelFile>& out, std::string& error) {
    out.clear();
    std::string body;
    if (!getText("/api/models/" + urlEncode(repo, true) + "/tree/main?recursive=true", body, error)) return false;
    std::map<std::string, ModelFile> split;  // base name -> parts
    for (const std::string& obj : splitJsonArray(body)) {
        std::string path, type;
        double size = 0;
        if (!llm::jsonString(obj, "path", path) || !llm::jsonNumber(obj, "size", size)) continue;
        if (llm::jsonString(obj, "type", type) && type != "file") continue;
        std::string name = path.substr(path.find_last_of('/') + 1);
        std::string lower = name;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower.size() < 5 || lower.compare(lower.size() - 5, 5, ".gguf") != 0) continue;
        if (isAddOn(path)) continue;
        int part = 0, count = 0;
        std::string base;
        if (splitPart(path, part, count, base)) {
            ModelFile& f = split[base];
            f.parts.resize(static_cast<std::size_t>(std::max<int>(count, static_cast<int>(f.parts.size()))));
            f.parts[static_cast<std::size_t>(part - 1)] = path;
            f.size += size;
            if (part == 1) f.path = path;
            f.quant = gguf::quantOf(name);
            continue;
        }
        ModelFile f;
        f.path = path;
        f.parts = {path};
        f.size = size;
        f.quant = gguf::quantOf(name);
        out.push_back(std::move(f));
    }
    for (auto& [base, f] : split) {
        bool complete = !f.path.empty() && std::none_of(f.parts.begin(), f.parts.end(), [](const std::string& p) { return p.empty(); });
        if (complete) out.push_back(std::move(f));
    }
    std::sort(out.begin(), out.end(), [](const ModelFile& a, const ModelFile& b) { return a.size < b.size; });
    return true;
}

bool fetchHead(const std::string& repo, const std::string& path, std::size_t bytes, std::vector<std::uint8_t>& out,
               std::string& error) {
    out.clear();
    Get g;
    if (!g.open("/" + urlEncode(repo, true) + "/resolve/main/" + urlEncode(path, true), "0-" + std::to_string(bytes - 1), error))
        return false;
    return g.read([&](const char* p, DWORD n) {
        out.insert(out.end(), p, p + n);
        return out.size() < bytes;  // stop even if the server ignored the range
    }, error) || out.size() >= bytes;
}

// ---------------------------------------------------------------------------
// Downloader
// ---------------------------------------------------------------------------

struct Downloader::Impl {
    mutable std::mutex mutex;
    Progress prog;
    std::thread thread;
    std::atomic<bool> stop{false}, running{false};

    void run(std::string repo, ModelFile file, std::wstring dir) {
        using Clock = std::chrono::steady_clock;
        double before = 0;  // bytes of earlier, finished parts
        std::string error;
        auto partSize = [](const std::wstring& p) {
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (!::GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return 0.0;
            return static_cast<double>((static_cast<unsigned long long>(a.nFileSizeHigh) << 32) | a.nFileSizeLow);
        };
        for (const std::string& path : file.parts) {
            std::wstring name = widen(path.substr(path.find_last_of('/') + 1));
            std::wstring dest = dir + L"\\" + name, temp = dest + L".part";
            if (::GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) {  // part already complete
                before += partSize(dest);
                continue;
            }
            double have = partSize(temp);
            Get g;
            if (!g.open("/" + urlEncode(repo, true) + "/resolve/main/" + urlEncode(path, true),
                        have > 0 ? std::to_string(static_cast<long long>(have)) + "-" : "", error))
                break;
            if (have > 0 && g.status != 206) have = 0;  // server restarted from zero
            FILE* f = _wfopen(temp.c_str(), have > 0 ? L"ab" : L"wb");
            if (!f) {
                error = "Could not write to the models folder";
                break;
            }
            Clock::time_point t0 = Clock::now();
            double startBytes = have;
            bool ok = g.read([&](const char* p, DWORD n) {
                if (std::fwrite(p, 1, n, f) != n) {
                    error = "Disk full or not writable";
                    return false;
                }
                have += n;
                double secs = std::chrono::duration<double>(Clock::now() - t0).count();
                std::lock_guard<std::mutex> lock(mutex);
                prog.done = before + have;
                if (secs > 0.5) prog.bytesPerSec = (have - startBytes) / secs;
                return !stop.load();
            }, error);
            std::fclose(f);
            if (stop) break;
            if (!ok) break;
            ::MoveFileExW(temp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING);
            before += have;
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (stop) prog.error = "Paused";
        else if (!error.empty()) prog.error = error;
        else {
            prog.finished = true;
            prog.done = prog.total;
        }
        running = false;
    }
};

Downloader::Downloader() : m_(std::make_unique<Impl>()) {}

Downloader::~Downloader() {
    pause();
}

bool Downloader::start(const std::string& repo, const ModelFile& file, const std::wstring& dir) {
    Impl& m = *m_;
    if (m.running) return false;
    if (m.thread.joinable()) m.thread.join();
    ULARGE_INTEGER freeBytes{};
    if (::GetDiskFreeSpaceExW(dir.c_str(), &freeBytes, nullptr, nullptr) &&
        static_cast<double>(freeBytes.QuadPart) < file.size + 512.0 * 1024 * 1024) {
        std::lock_guard<std::mutex> lock(m.mutex);
        m.prog = Progress{};
        m.prog.error = "Not enough disk space for this model";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        m.prog = Progress{};
        m.prog.repo = repo;
        m.prog.name = file.path.substr(file.path.find_last_of('/') + 1);
        m.prog.total = file.size;
    }
    m.stop = false;
    m.running = true;
    m.thread = std::thread([&m, repo, file, dir] { m.run(repo, file, dir); });
    return true;
}

void Downloader::pause() {
    m_->stop = true;
    if (m_->thread.joinable()) m_->thread.join();
}

bool Downloader::active() const { return m_->running; }

void Downloader::showPaused(const std::string& repo, const ModelFile& file, double done) {
    if (m_->running) return;
    std::lock_guard<std::mutex> lock(m_->mutex);
    m_->prog = Progress{};
    m_->prog.repo = repo;
    m_->prog.name = file.path.substr(file.path.find_last_of('/') + 1);
    m_->prog.total = file.size;
    m_->prog.done = done;
    m_->prog.error = "Paused";
}

Downloader::Progress Downloader::progress() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->prog;
}

}  // namespace hf
