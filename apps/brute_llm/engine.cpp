#include "engine.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace llm {

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

std::string buildChatRequest(const std::vector<Message>& history, float temperature, int maxTokens) {
    std::string body = "{\"stream\":true,\"messages\":[";
    for (size_t i = 0; i < history.size(); ++i) {
        if (i) body += ',';
        body += "{\"role\":\"" + jsonEscape(history[i].role) + "\",\"content\":\"" + jsonEscape(history[i].content) + "\"}";
    }
    char tail[96];
    std::snprintf(tail, sizeof tail, "],\"temperature\":%.2f", temperature);
    body += tail;
    if (maxTokens > 0) body += ",\"max_tokens\":" + std::to_string(maxTokens);
    body += '}';
    return body;
}

static void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Position just after `"key":` (and spaces), or npos.
static size_t valueAt(const std::string& json, const char* key) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = 0;
    while ((p = json.find(pat, p)) != std::string::npos) {
        size_t q = p + pat.size();
        while (q < json.size() && (json[q] == ' ' || json[q] == '\t')) ++q;
        if (q < json.size() && json[q] == ':') {
            ++q;
            while (q < json.size() && (json[q] == ' ' || json[q] == '\t')) ++q;
            return q;
        }
        p = q;
    }
    return std::string::npos;
}

bool jsonString(const std::string& json, const char* key, std::string& out) {
    size_t p = valueAt(json, key);
    if (p == std::string::npos || p >= json.size() || json[p] != '"') return false;  // missing or null
    out.clear();
    auto hex4 = [&](size_t at, unsigned& v) {
        if (at + 4 > json.size()) return false;
        v = 0;
        for (size_t k = at; k < at + 4; ++k) {
            char c = json[k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    };
    for (size_t i = p + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '"') return true;
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= json.size()) return false;
        switch (json[i]) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
            unsigned cp = 0;
            if (!hex4(i + 1, cp)) return false;
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < json.size() && json[i + 1] == '\\' && json[i + 2] == 'u') {
                unsigned lo = 0;
                if (hex4(i + 3, lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                }
            }
            appendUtf8(out, cp);
            break;
        }
        default: out += json[i];  // \" \\ \/
        }
    }
    return false;  // unterminated
}

bool jsonNumber(const std::string& json, const char* key, double& out) {
    size_t p = valueAt(json, key);
    if (p == std::string::npos) return false;
    char* end = nullptr;
    out = std::strtod(json.c_str() + p, &end);
    return end != json.c_str() + p;
}

bool parseSseLine(const std::string& rawLine, std::string& content, bool& done, std::string& timings) {
    content.clear();
    timings.clear();
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.rfind("data:", 0) != 0) return false;
    size_t s = 5;
    while (s < line.size() && line[s] == ' ') ++s;
    std::string data = line.substr(s);
    if (data == "[DONE]") {
        done = true;
        return true;
    }
    bool any = false;
    size_t delta = data.find("\"delta\"");
    if (delta != std::string::npos && jsonString(data.substr(delta), "content", content)) any = !content.empty();
    size_t fr = valueAt(data, "finish_reason");
    if (fr != std::string::npos && data.compare(fr, 4, "null") != 0) {
        done = true;
        any = true;
    }
    size_t t = data.find("\"timings\"");
    if (t != std::string::npos) {
        size_t open = data.find('{', t);
        size_t close = open == std::string::npos ? open : data.find('}', open);
        if (close != std::string::npos) {
            timings = data.substr(open, close - open + 1);
            any = true;
        }
    }
    return any;
}

std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------

namespace {

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

int freePort() {
    WSADATA wsa;
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 8089;
    int port = 8089;
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        int len = sizeof a;
        if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 &&
            ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
            port = ::ntohs(a.sin_port);
        ::closesocket(s);
    }
    ::WSACleanup();
    return port;
}

}  // namespace

// Turns a llama.cpp log line into something a person can act on.
std::string friendlyError(const std::string& logLine) {
    std::string s = logLine;
    auto has = [&](const char* w) { return s.find(w) != std::string::npos; };
    if (has("out of memory") || has("failed to allocate") || has("cudaMalloc"))
        return "Not enough VRAM for this model and context. Lower GPU LAYERS or the context length.";
    if (has("model loading error") || has("failed to load model") || has("invalid magic") || has("gguf_init"))
        return "Could not load this model file. It may be incomplete, corrupt, or not a GGUF model.";
    if (has("couldn't bind") || has("address already in use")) return "The server's port was busy. Try LOAD MODEL again.";
    // Strip llama.cpp's "0.00.299.383 E srv  module: " prefix.
    size_t i = 0;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
    while (i < s.size() && s[i] == ' ') ++i;
    if (i + 1 < s.size() && std::isupper(static_cast<unsigned char>(s[i])) && s[i + 1] == ' ') i += 2;
    s = s.substr(i);
    size_t colon = s.find(": ");
    if (colon != std::string::npos && colon < 40) s = s.substr(colon + 2);
    return s;
}

namespace {

// Last lines of the server log that look like errors, for the UI.
std::string logTail(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return {};
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    long from = size > 16384 ? size - 16384 : 0;
    std::fseek(f, from, SEEK_SET);
    std::string text(static_cast<size_t>(size - from), '\0');
    size_t got = std::fread(text.data(), 1, text.size(), f);
    std::fclose(f);
    text.resize(got);
    std::string best, last;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) {
            last = line;
            if (line.find("error") != std::string::npos || line.find("failed") != std::string::npos ||
                line.find("out of memory") != std::string::npos)
                best = line;
        }
        start = end + 1;
    }
    return friendlyError(best.empty() ? last : best);
}

}  // namespace

struct Engine::Impl {
    mutable std::mutex mutex;
    State state = State::Stopped;
    std::string error;
    ServerConfig cfg;
    int port = 0;
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    DWORD pid = 0;
    Clock::time_point loadStart;
    double loadSeconds = 0.0;
    std::thread loader;
    std::atomic<bool> stopping{false};

    std::thread worker;
    std::atomic<bool> generating{false};
    std::atomic<bool> cancelled{false};
    HINTERNET request = nullptr;  // guarded by mutex; closing it aborts a read
    std::string pending;
    GenStats stats;

    // GET path; returns HTTP status (0 on connection failure).
    int httpGet(const wchar_t* path) {
        int status = 0;
        HINTERNET session = ::WinHttpOpen(L"BRUTE-LLM", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        if (!session) return 0;
        ::WinHttpSetTimeouts(session, 1000, 1000, 1000, 2000);
        if (HINTERNET conn = ::WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0)) {
            if (HINTERNET req = ::WinHttpOpenRequest(conn, L"GET", path, nullptr, nullptr, nullptr, 0)) {
                if (::WinHttpSendRequest(req, nullptr, 0, nullptr, 0, 0, 0) && ::WinHttpReceiveResponse(req, nullptr)) {
                    DWORD code = 0, size = sizeof code;
                    ::WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code,
                                          &size, nullptr);
                    status = static_cast<int>(code);
                }
                ::WinHttpCloseHandle(req);
            }
            ::WinHttpCloseHandle(conn);
        }
        ::WinHttpCloseHandle(session);
        return status;
    }

    void fail(const std::string& why) {
        std::lock_guard<std::mutex> lock(mutex);
        state = State::Failed;
        error = why;
    }

    void waitForReady() {
        while (!stopping) {
            DWORD code = 0;
            if (::GetExitCodeProcess(process, &code) && code != STILL_ACTIVE) {
                std::string tail = logTail(cfg.logFile);
                fail("The server stopped (exit code " + std::to_string(code) + ")" + (tail.empty() ? "" : ": " + tail));
                return;
            }
            int status = httpGet(L"/health");
            if (status == 200) {
                std::lock_guard<std::mutex> lock(mutex);
                state = State::Ready;
                loadSeconds = secondsSince(loadStart);
                return;
            }
            if (secondsSince(loadStart) > 300.0) {
                fail("The model took over 5 minutes to load");
                return;
            }
            ::Sleep(250);
        }
    }

    void killServer() {
        if (process) {
            ::TerminateProcess(process, 0);
            ::WaitForSingleObject(process, 5000);
            ::CloseHandle(process);
            process = nullptr;
        }
        if (job) {
            ::CloseHandle(job);
            job = nullptr;
        }
        pid = 0;
    }

    void runGeneration(std::string body) {
        Clock::time_point t0 = Clock::now();
        std::string err;
        HINTERNET session = ::WinHttpOpen(L"BRUTE-LLM", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        HINTERNET conn = session ? ::WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0) : nullptr;
        HINTERNET req = conn ? ::WinHttpOpenRequest(conn, L"POST", L"/v1/chat/completions", nullptr, nullptr, nullptr, 0) : nullptr;
        if (session) ::WinHttpSetTimeouts(session, 5000, 5000, 30000, 600000);  // prompts can take a while
        {
            std::lock_guard<std::mutex> lock(mutex);
            request = req;
        }
        const wchar_t* headers = L"Content-Type: application/json\r\n";
        bool ok = req && !cancelled &&
                  ::WinHttpSendRequest(req, headers, static_cast<DWORD>(-1L), body.data(), static_cast<DWORD>(body.size()),
                                       static_cast<DWORD>(body.size()), 0) &&
                  ::WinHttpReceiveResponse(req, nullptr);
        DWORD code = 0, size = sizeof code;
        if (ok) ::WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr);
        if (!ok && !cancelled) err = "Could not reach the server";
        std::string buffer, errorBody;
        bool done = false;
        while (ok && !done && !cancelled) {
            char chunk[4096];
            DWORD got = 0;
            if (!::WinHttpReadData(req, chunk, sizeof chunk, &got) || got == 0) break;
            buffer.append(chunk, got);
            if (code != 200) {
                errorBody += std::string(chunk, got);
                continue;
            }
            size_t nl;
            while ((nl = buffer.find('\n')) != std::string::npos) {
                std::string line = buffer.substr(0, nl);
                buffer.erase(0, nl + 1);
                std::string content, timings;
                if (!parseSseLine(line, content, done, timings)) continue;
                std::lock_guard<std::mutex> lock(mutex);
                if (!content.empty()) {
                    if (stats.tokens == 0) stats.firstTokenMs = secondsSince(t0) * 1000.0;
                    ++stats.tokens;
                    pending += content;
                    double genTime = secondsSince(t0) - stats.firstTokenMs / 1000.0;
                    if (stats.tokens > 1 && genTime > 0.0) stats.tokensPerSec = (stats.tokens - 1) / genTime;
                }
                if (!timings.empty()) {
                    double v = 0.0;
                    if (jsonNumber(timings, "predicted_per_second", v) && v > 0.0) stats.tokensPerSec = v;
                    if (jsonNumber(timings, "prompt_per_second", v) && v > 0.0) stats.promptPerSec = v;
                    if (jsonNumber(timings, "prompt_n", v)) stats.promptTokens = static_cast<int>(v);
                    double cached = 0.0, predicted = 0.0;
                    jsonNumber(timings, "cache_n", cached);
                    if (!jsonNumber(timings, "predicted_n", predicted)) predicted = stats.tokens;
                    stats.contextTokens = static_cast<int>(cached + predicted) + stats.promptTokens;
                }
            }
        }
        if (ok && code != 200 && !cancelled) {
            std::string msg;
            err = "Server error " + std::to_string(code) + (jsonString(errorBody, "message", msg) ? ": " + msg : "");
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (request) ::WinHttpCloseHandle(request);
            request = nullptr;
            stats.done = true;
            if (!err.empty()) pending += "\n[" + err + "]";
        }
        if (conn) ::WinHttpCloseHandle(conn);
        if (session) ::WinHttpCloseHandle(session);
        generating = false;
    }
};

Engine::Engine() : m_(std::make_unique<Impl>()) {}

Engine::~Engine() { stop(); }

bool Engine::start(const ServerConfig& cfg) {
    stop();
    Impl& m = *m_;
    m.cfg = cfg;
    m.port = cfg.port > 0 ? cfg.port : freePort();
    m.stopping = false;
    m.error.clear();

    std::wstring cmd = quoteArg(cfg.serverExe) + L" -m " + quoteArg(cfg.model) + L" -ngl " + std::to_wstring(cfg.gpuLayers) +
                       L" -c " + std::to_wstring(cfg.context) + L" --host 127.0.0.1 --port " + std::to_wstring(m.port) +
                       (cfg.expertsOnCpu ? L" --cpu-moe" : L"");
    // The server inherits this process's environment (CUDA builds ignore these).
    for (const wchar_t* var : {L"GGML_VK_DISABLE_COOPMAT", L"GGML_VK_DISABLE_COOPMAT2"})
        ::SetEnvironmentVariableW(var, cfg.safeVulkan ? L"1" : nullptr);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE log = ::CreateFileW(cfg.logFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring dir = cfg.serverExe.substr(0, cfg.serverExe.find_last_of(L"\\/"));
    std::vector<wchar_t> line(cmd.begin(), cmd.end());
    line.push_back(0);
    BOOL ok = ::CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                               nullptr, dir.c_str(), &si, &pi);
    if (log != INVALID_HANDLE_VALUE) ::CloseHandle(log);
    if (!ok) {
        m.fail("Could not start llama-server.exe (error " + std::to_string(::GetLastError()) + ")");
        return false;
    }
    // A job that kills the server if this app exits or crashes.
    m.job = ::CreateJobObjectW(nullptr, nullptr);
    if (m.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(m.job, JobObjectExtendedLimitInformation, &li, sizeof li);
        ::AssignProcessToJobObject(m.job, pi.hProcess);
    }
    ::ResumeThread(pi.hThread);
    ::CloseHandle(pi.hThread);
    m.process = pi.hProcess;
    m.pid = pi.dwProcessId;
    m.loadStart = Clock::now();
    m.loadSeconds = 0.0;
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        m.state = State::Starting;
    }
    m.loader = std::thread([&m] { m.waitForReady(); });
    return true;
}

void Engine::stop() {
    Impl& m = *m_;
    cancel();
    if (m.worker.joinable()) m.worker.join();
    m.stopping = true;
    if (m.loader.joinable()) m.loader.join();
    m.killServer();
    std::lock_guard<std::mutex> lock(m.mutex);
    if (m.state != State::Failed) m.state = State::Stopped;
}

State Engine::state() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->state;
}

std::string Engine::error() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->error;
}

std::uint32_t Engine::pid() const { return m_->pid; }
int Engine::port() const { return m_->pid ? m_->port : 0; }

double Engine::loadSeconds() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->state == State::Starting ? secondsSince(m_->loadStart) : m_->loadSeconds;
}

bool Engine::generate(const std::vector<Message>& history, float temperature, int maxTokens) {
    Impl& m = *m_;
    if (state() != State::Ready || m.generating) return false;
    if (m.worker.joinable()) m.worker.join();
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        m.stats = GenStats{};
        m.pending.clear();
    }
    m.cancelled = false;
    m.generating = true;
    m.worker = std::thread([&m, body = buildChatRequest(history, temperature, maxTokens)] { m.runGeneration(body); });
    return true;
}

void Engine::cancel() {
    Impl& m = *m_;
    m.cancelled = true;
    std::lock_guard<std::mutex> lock(m.mutex);
    if (m.request) {
        ::WinHttpCloseHandle(m.request);  // makes a blocked read return
        m.request = nullptr;
    }
}

bool Engine::busy() const { return m_->generating; }

std::string Engine::takeText() {
    std::lock_guard<std::mutex> lock(m_->mutex);
    std::string out;
    out.swap(m_->pending);
    return out;
}

GenStats Engine::stats() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->stats;
}

}  // namespace llm
