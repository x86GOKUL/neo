#include "runtime.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include "engine.h"  // jsonString / jsonNumber
#include "hf.h"      // splitJsonArray

namespace rt {

const char* flavorName(Flavor f) {
    switch (f) {
    case Flavor::Cuda13: return "CUDA 13";
    case Flavor::Cuda12: return "CUDA 12";
    case Flavor::Vulkan: return "Vulkan";
    case Flavor::Cpu: break;
    }
    return "CPU";
}

Flavor detect(const std::vector<std::string>& gpuNames, int cuda) {
    bool nvidia = false, other = false;
    for (const std::string& n : gpuNames) {
        if (n.find("NVIDIA") != std::string::npos) nvidia = true;
        else if (n.find("Microsoft Basic") == std::string::npos) other = true;
    }
    if (nvidia && cuda >= 13000) return Flavor::Cuda13;
    if (nvidia && cuda >= 12040) return Flavor::Cuda12;
    return nvidia || other ? Flavor::Vulkan : Flavor::Cpu;
}

bool parseRelease(const std::string& json, std::string& tag, std::vector<Asset>& assets) {
    assets.clear();
    size_t at = json.find("\"assets\"");
    if (!llm::jsonString(json, "tag_name", tag) || at == std::string::npos) return false;
    for (const std::string& obj : hf::splitJsonArray(json.substr(at))) {
        Asset a;
        if (!llm::jsonString(obj, "browser_download_url", a.url) || !llm::jsonString(obj, "name", a.name)) continue;
        llm::jsonNumber(obj, "size", a.size);
        assets.push_back(std::move(a));
    }
    return !assets.empty();
}

namespace {

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
bool startsWith(const std::string& s, const char* head) { return s.rfind(head, 0) == 0; }
bool endsWith(const std::string& s, const char* tail) {
    size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

const Asset* find(const std::vector<Asset>& assets, const char* head, const char* part) {
    for (const Asset& a : assets)
        if (startsWith(a.name, head) && has(a.name, part) && endsWith(a.name, "-x64.zip")) return &a;
    return nullptr;
}

}  // namespace

std::vector<Asset> pick(const std::vector<Asset>& assets, Flavor& flavor) {
    if (flavor == Flavor::Cuda13 || flavor == Flavor::Cuda12) {
        const char* part = flavor == Flavor::Cuda13 ? "-bin-win-cuda-13" : "-bin-win-cuda-12";
        const char* rtPart = flavor == Flavor::Cuda13 ? "bin-win-cuda-13" : "bin-win-cuda-12";
        const Asset* build = find(assets, "llama-", part);
        const Asset* cudart = find(assets, "cudart-llama-", rtPart);
        if (build && cudart) return {*build, *cudart};
        flavor = Flavor::Vulkan;
    }
    if (flavor == Flavor::Vulkan) {
        if (const Asset* a = find(assets, "llama-", "-bin-win-vulkan")) return {*a};
        flavor = Flavor::Cpu;
    }
    if (const Asset* a = find(assets, "llama-", "-bin-win-cpu")) return {*a};
    return {};
}

bool pickRelease(const std::string& listJson, Flavor& flavor, std::string& tag, std::vector<Asset>& out) {
    out.clear();
    Flavor fallbackFlavor = flavor;
    std::string fallbackTag;
    std::vector<Asset> fallback;
    for (const std::string& rel : hf::splitJsonArray(listJson)) {
        std::string t;
        std::vector<Asset> assets;
        if (!parseRelease(rel, t, assets)) continue;
        Flavor f = flavor;
        std::vector<Asset> picked = pick(assets, f);
        if (picked.empty()) continue;
        if (f == flavor) {
            tag = t;
            out = std::move(picked);
            return true;
        }
        if (fallback.empty()) {
            fallback = std::move(picked);
            fallbackTag = t;
            fallbackFlavor = f;
        }
    }
    if (fallback.empty()) return false;
    flavor = fallbackFlavor;
    tag = fallbackTag;
    out = std::move(fallback);
    return true;
}

// ---------------------------------------------------------------------------

namespace {

std::wstring widen(const std::string& s) {
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// HTTPS GET of a full URL (redirects followed). `sink` gets the body in chunks
// and returns false to stop.
template <class Sink>
bool httpGet(const std::string& url, Sink&& sink, std::string& error) {
    std::wstring wurl = widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!::WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "Bad download address";
        return false;
    }
    HINTERNET session = ::WinHttpOpen(L"BRUTE-LLM/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!session) session = ::WinHttpOpen(L"BRUTE-LLM/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    HINTERNET conn = session ? ::WinHttpConnect(session, host, uc.nPort, 0) : nullptr;
    HINTERNET req = conn ? ::WinHttpOpenRequest(conn, L"GET", path, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if (session) ::WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
    if (req && ::WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
        ::WinHttpReceiveResponse(req, nullptr)) {
        DWORD code = 0, size = sizeof code;
        ::WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr);
        if (code == 403 || code == 429) error = "GitHub is limiting requests right now. Try again in a while.";
        else if (code >= 400) error = "The server answered " + std::to_string(code);
        else {
            ok = true;
            char buf[65536];
            for (;;) {
                DWORD got = 0;
                if (!::WinHttpReadData(req, buf, sizeof buf, &got)) {
                    error = "Connection lost";
                    ok = false;
                    break;
                }
                if (got == 0) break;
                if (!sink(buf, got)) {
                    ok = false;
                    break;
                }
            }
        }
    } else {
        error = "No connection (error " + std::to_string(::GetLastError()) + ")";
    }
    if (req) ::WinHttpCloseHandle(req);
    if (conn) ::WinHttpCloseHandle(conn);
    if (session) ::WinHttpCloseHandle(session);
    return ok;
}

// Unpacks a zip with the tar.exe that ships with Windows 10 and 11.
bool unzip(const std::wstring& zip, const std::wstring& dir, std::string& error) {
    wchar_t sys[MAX_PATH];
    ::GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + dir + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        error = "Could not run tar.exe to unpack the download";
        return false;
    }
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (code != 0) error = "Unpacking failed (tar exit code " + std::to_string(code) + ")";
    return code == 0;
}

}  // namespace

struct Installer::Impl {
    mutable std::mutex mutex;
    Status st;
    std::thread thread;
    std::atomic<bool> stop{false};

    void set(Stage s, const std::string& err = {}) {
        std::lock_guard<std::mutex> lock(mutex);
        st.stage = s;
        if (!err.empty()) st.error = err;
    }
    void join() {
        if (thread.joinable()) thread.join();
    }
};

Installer::Installer() : m_(std::make_unique<Impl>()) {}
Installer::~Installer() { cancel(); }

void Installer::check(Flavor wanted) {
    m_->join();
    {
        std::lock_guard<std::mutex> lock(m_->mutex);
        m_->st = Status{};
        m_->st.stage = Stage::Checking;
    }
    m_->stop = false;
    m_->thread = std::thread([this, wanted] {
        std::string body, error, tag;
        bool ok = httpGet("https://api.github.com/repos/ggml-org/llama.cpp/releases?per_page=10",
                          [&](const char* p, DWORD n) { body.append(p, n); return body.size() < (32u << 20); }, error);
        Flavor f = wanted;
        std::vector<Asset> picked;
        if (ok && !pickRelease(body, f, tag, picked)) {
            ok = false;
            error = "No Windows build in llama.cpp's recent releases";
        }
        std::lock_guard<std::mutex> lock(m_->mutex);
        m_->st.stage = ok ? Stage::Found : Stage::Failed;
        m_->st.error = error;
        m_->st.tag = tag;
        m_->st.flavor = f;
        m_->st.assets = picked;
        m_->st.total = 0;
        for (const Asset& a : picked) m_->st.total += a.size;
    });
}

void Installer::install(const std::wstring& dir) {
    m_->join();
    std::vector<Asset> assets;
    {
        std::lock_guard<std::mutex> lock(m_->mutex);
        if (m_->st.stage != Stage::Found && m_->st.stage != Stage::Failed) return;
        assets = m_->st.assets;
        m_->st.stage = Stage::Downloading;
        m_->st.error.clear();
        m_->st.done = 0;
    }
    m_->stop = false;
    m_->thread = std::thread([this, assets, dir] {
        using Clock = std::chrono::steady_clock;
        std::wstring dl = dir + L"\\_download";
        ::CreateDirectoryW(dir.c_str(), nullptr);
        ::CreateDirectoryW(dl.c_str(), nullptr);
        std::string error;
        double before = 0;
        Clock::time_point t0 = Clock::now();
        std::vector<std::wstring> zips;
        for (const Asset& a : assets) {
            std::wstring zip = dl + L"\\" + widen(a.name);
            {
                std::lock_guard<std::mutex> lock(m_->mutex);
                m_->st.current = a.name;
            }
            FILE* f = _wfopen(zip.c_str(), L"wb");
            if (!f) {
                error = "Could not write to the runtime folder";
                break;
            }
            double got = 0;
            bool ok = httpGet(a.url, [&](const char* p, DWORD n) {
                if (std::fwrite(p, 1, n, f) != n) {
                    error = "Disk full or not writable";
                    return false;
                }
                got += n;
                double secs = std::chrono::duration<double>(Clock::now() - t0).count();
                std::lock_guard<std::mutex> lock(m_->mutex);
                m_->st.done = before + got;
                if (secs > 0.5) m_->st.bytesPerSec = m_->st.done / secs;
                return !m_->stop.load();
            }, error);
            std::fclose(f);
            if (!ok || m_->stop) break;
            if (a.size > 0 && got != a.size) {
                error = "Download incomplete: " + a.name;
                break;
            }
            before += got;
            zips.push_back(zip);
        }
        bool ok = !m_->stop && error.empty() && zips.size() == assets.size();
        if (ok) {
            m_->set(Stage::Unpacking);
            for (const std::wstring& zip : zips)
                if (!unzip(zip, dir, error)) {
                    ok = false;
                    break;
                }
        }
        for (const std::wstring& zip : zips) ::DeleteFileW(zip.c_str());
        for (const Asset& a : assets) ::DeleteFileW((dl + L"\\" + widen(a.name)).c_str());  // partial ones too
        ::RemoveDirectoryW(dl.c_str());
        if (m_->stop) m_->set(Stage::Failed, "Cancelled");
        else if (ok && ::GetFileAttributesW((dir + L"\\llama-server.exe").c_str()) == INVALID_FILE_ATTRIBUTES)
            m_->set(Stage::Failed, "The download did not contain llama-server.exe");
        else {
            if (ok) {  // remember what's installed, for the update check
                std::string tag, flavor;
                {
                    std::lock_guard<std::mutex> lock(m_->mutex);
                    tag = m_->st.tag;
                    flavor = flavorName(m_->st.flavor);
                }
                if (FILE* v = _wfopen((dir + L"\\VERSION.txt").c_str(), L"wb")) {
                    std::fprintf(v, "%s %s\n", tag.c_str(), flavor.c_str());
                    std::fclose(v);
                }
            }
            m_->set(ok ? Stage::Done : Stage::Failed, error);
        }
    });
}

std::string installedTag(const std::wstring& dir) {
    char buf[128] = {};
    if (FILE* f = _wfopen((dir + L"\\VERSION.txt").c_str(), L"rb")) {
        buf[std::fread(buf, 1, sizeof buf - 1, f)] = 0;
        std::fclose(f);
    }
    std::string s = buf;
    size_t end = s.find_first_of(" \r\n");
    if (!s.empty()) return s.substr(0, end);
    // Not installed by us: ask llama-server ("version: ... (build 13171, ...)") and remember it.
    std::wstring cmd = L"\"" + dir + L"\\llama-server.exe\" --version";
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!::CreatePipe(&rd, &wr, &sa, 0)) return {};
    ::SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    bool started = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi);
    ::CloseHandle(wr);
    std::string out;
    if (started) {
        char chunk[512];
        DWORD n = 0;
        while (out.size() < 8192 && ::ReadFile(rd, chunk, sizeof chunk, &n, nullptr) && n > 0) out.append(chunk, n);
        if (::WaitForSingleObject(pi.hProcess, 5000) == WAIT_TIMEOUT) ::TerminateProcess(pi.hProcess, 1);
        ::CloseHandle(pi.hProcess);
        ::CloseHandle(pi.hThread);
    }
    ::CloseHandle(rd);
    size_t at = out.find("build ");
    if (at == std::string::npos) return {};
    int build = std::atoi(out.c_str() + at + 6);
    if (build <= 0) return {};
    std::string tag = "b" + std::to_string(build);
    if (FILE* v = _wfopen((dir + L"\\VERSION.txt").c_str(), L"wb")) {
        std::fprintf(v, "%s\n", tag.c_str());
        std::fclose(v);
    }
    return tag;
}

void Installer::cancel() {
    m_->stop = true;
    m_->join();
}

void Installer::reset() {
    cancel();
    std::lock_guard<std::mutex> lock(m_->mutex);
    m_->st = Status{};
}

Installer::Status Installer::status() const {
    std::lock_guard<std::mutex> lock(m_->mutex);
    return m_->st;
}

}  // namespace rt
