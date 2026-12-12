// BRUTE//SYS sampler tests: reads the real machine, so checks are about
// sanity (ranges, our own process present) rather than exact values.
// The end-process test only ends a child copy of this test program.

#include "sysinfo.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

static int g_failed = 0, g_passed = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (cond) {                                                      \
            ++g_passed;                                                  \
        } else {                                                         \
            ++g_failed;                                                  \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                                \
    } while (0)

static void testFormatting() {
    CHECK(sys::formatBytes(512) == "512 B");
    CHECK(sys::formatBytes(1536) == "1.5 KB");
    CHECK(sys::formatBytes(15.25 * 1024 * 1024 * 1024) == "15.2 GB" ||
          sys::formatBytes(15.25 * 1024 * 1024 * 1024) == "15.3 GB");
    CHECK(sys::formatBytes(476.0 * 1024 * 1024 * 1024) == "476 GB");
    CHECK(sys::formatRate(2048) == "2.0 KB/s");
    CHECK(sys::formatUptime(3723000) == "01:02:03");
    CHECK(sys::formatUptime(90061000) == "1d 01:01:01");

    sys::History h;
    CHECK(h.count == 0 && h.last() == 0.0f);
    for (int i = 1; i <= sys::kHistory + 5; ++i) h.push(static_cast<float>(i));
    CHECK(h.count == sys::kHistory);
    CHECK(h.at(0) == 6.0f);  // the 5 oldest were overwritten
    CHECK(h.last() == static_cast<float>(sys::kHistory + 5));
    CHECK(h.max() == static_cast<float>(sys::kHistory + 5));
}

static void testGrouping() {
    std::vector<sys::ProcessInfo> list(3);
    list[0].pid = 30; list[0].name = "Chrome.exe"; list[0].cpu = 5; list[0].memory = 100; list[0].threads = 4;
    list[1].pid = 10; list[1].name = "chrome.exe"; list[1].cpu = 7; list[1].memory = 50;  list[1].threads = 6;
    list[2].pid = 20; list[2].name = "code.exe";   list[2].cpu = 1; list[2].memory = 10;  list[2].threads = 2;
    auto g = sys::groupByName(list);
    CHECK(g.size() == 2);
    CHECK(g[0].instances == 2 && g[0].pid == 10 && g[0].memory == 150 && g[0].threads == 10);
    CHECK(g[0].cpu == 12.0f);
    CHECK(g[1].instances == 1 && g[1].name == "code.exe");
}

static void testSampler() {
    sys::Sampler s;
    const sys::StaticInfo& in = s.info();
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    CHECK(in.logicalCpus == static_cast<int>(si.dwNumberOfProcessors));
    CHECK(in.physicalCores >= 1 && in.physicalCores <= in.logicalCpus);
    CHECK(!in.cpuName.empty());
    CHECK(in.memTotal > 0);
    std::printf("  CPU  %s (%d cores, %d threads)\n", in.cpuName.c_str(), in.physicalCores, in.logicalCpus);
    for (const sys::GpuInfo& gpu : in.gpus) {
        CHECK(!gpu.name.empty() && !gpu.luids.empty() && gpu.luids[0].rfind("LUID_0X", 0) == 0);
        for (const sys::GpuInfo& other : in.gpus)  // duplicates were merged
            if (&other != &gpu) CHECK(!(other.name == gpu.name && other.memTotal == gpu.memTotal));
        std::printf("  GPU  %s (%s)\n", gpu.name.c_str(), sys::formatBytes(static_cast<double>(gpu.memTotal)).c_str());
    }
    std::printf("  OS   %s\n", in.osName.c_str());

    s.sample();
    // Burn some CPU so the second sample has something to measure.
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    volatile double x = 0;
    while (std::chrono::steady_clock::now() < until) x = x + 1.0;
    s.sample();

    sys::Snapshot snap;
    CHECK(s.latest(snap));
    CHECK(snap.sequence == 2);
    CHECK(!s.latest(snap));  // nothing newer
    CHECK(snap.cpu >= 0.0f && snap.cpu <= 100.0f);
    CHECK(static_cast<int>(snap.cores.size()) == in.logicalCpus);
    float busiestCore = 0.0f;
    for (float c : snap.cores) {
        CHECK(c >= 0.0f && c <= 100.0f);
        busiestCore = std::max(busiestCore, c);
    }
    CHECK(busiestCore > 20.0f);  // we just kept one core busy for 0.4 s
    CHECK(snap.memTotal == in.memTotal && snap.memUsed > 0 && snap.memUsed < snap.memTotal);
    CHECK(snap.commitLimit >= snap.commitUsed && snap.commitUsed > 0);
    CHECK(snap.processCount > 10 && snap.threadCount > snap.processCount && snap.handleCount > 0);
    CHECK(snap.netDown >= 0.0 && snap.netUp >= 0.0);
    CHECK(snap.cpuHist.count == 1 && snap.memHist.count == 1);
    CHECK(snap.uptimeMs > 0);
    if (snap.hasTemperature) {
        CHECK(snap.temperatureC > 1.0f && snap.temperatureC < 125.0f);
        std::printf("  thermal zone: %.1f C\n", snap.temperatureC);
    }
    for (const auto& z : snap.thermalZones) CHECK(z.value > 1.0f && z.value < 125.0f);
    for (const auto& d : snap.driveTemps) {
        CHECK(!d.temps.empty() && d.temps[0] > 0.0f && d.temps[0] < 150.0f);
        std::printf("  drive %s: %.0f C\n", d.model.c_str(), d.temps[0]);
    }
    if (snap.cpuMhz > 0.0f) std::printf("  cpu clock %.0f MHz (base %.0f)\n", snap.cpuMhz, snap.cpuBaseMhz);
    if (snap.batteryFullWh > 0.0f) {
        CHECK(snap.batteryDesignWh > 0.0f && snap.batteryNowWh <= snap.batteryFullWh * 1.05f);
        std::printf("  battery %s: %.1f / %.1f Wh (design %.1f), %.2f V\n", snap.batteryName.c_str(), snap.batteryNowWh,
                    snap.batteryFullWh, snap.batteryDesignWh, snap.batteryVolts);
    }
    if (snap.hasBatteryRate) {
        CHECK(std::fabs(snap.batteryWatts) < 500.0f);
        std::printf("  battery: %+.1f W\n", snap.batteryWatts);
    }
    if (snap.gpuAvailable) {
        CHECK(snap.gpus.size() == in.gpus.size());
        for (const auto& gs : snap.gpus) CHECK(gs.usage >= 0.0f && gs.usage <= 100.0f && gs.hist.count == 1);
        CHECK(snap.gpu >= 0.0f && snap.gpu <= 100.0f);
        CHECK(snap.gpuIndex < static_cast<int>(in.gpus.size()));
        if (snap.gpuIndex >= 0)
            std::printf("  busiest GPU: %s, %.0f%%, %s used\n", in.gpus[static_cast<size_t>(snap.gpuIndex)].name.c_str(),
                        snap.gpu, sys::formatBytes(static_cast<double>(snap.gpuMemUsed)).c_str());
    }

    bool foundC = false;
    for (const auto& d : snap.drives)
        if (d.root == "C:\\") foundC = d.total > d.free && d.total > 0;
    CHECK(foundC);

    const sys::ProcessInfo* self = nullptr;
    for (const auto& p : snap.processes)
        if (p.pid == ::GetCurrentProcessId()) self = &p;
    CHECK(self != nullptr);
    if (self) {
        CHECK(self->name == "brute_sys_tests.exe");
        CHECK(self->accessible && self->memory > 0 && self->threads >= 1);
        CHECK(self->cpu > 1.0f);  // the busy loop above
    }
    std::printf("  now  CPU %.0f%%  RAM %s / %s  GPU %s  disk %s  net %s down  %zu processes  %zu drives\n",
                snap.cpu, sys::formatBytes(static_cast<double>(snap.memUsed)).c_str(),
                sys::formatBytes(static_cast<double>(snap.memTotal)).c_str(),
                snap.gpuAvailable ? (std::to_string(static_cast<int>(snap.gpu)) + "%").c_str() : "n/a",
                snap.diskAvailable ? sys::formatRate(snap.diskRead + snap.diskWrite).c_str() : "n/a",
                sys::formatRate(snap.netDown).c_str(), snap.processes.size(), snap.drives.size());

    // Background thread.
    s.start(100);
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    CHECK(s.latest(snap) && snap.sequence >= 4);
    s.setPaused(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    s.latest(snap);
    std::uint64_t seq = snap.sequence;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!s.latest(snap) && snap.sequence == seq);  // paused: no new samples
    s.stop();
}

static void testEndProcess() {
    CHECK(sys::endProcess(::GetCurrentProcessId()) == sys::EndResult::Refused);
    CHECK(sys::endProcess(4) == sys::EndResult::Refused);
    CHECK(sys::endProcess(0) == sys::EndResult::Refused);
    CHECK(sys::isCriticalProcess(1234, "CSRSS.EXE"));
    CHECK(sys::isCriticalProcess(1234, "winlogon.exe"));
    CHECK(!sys::isCriticalProcess(1234, "notepad.exe"));

    // Start a sleeping copy of this program, then end it.
    wchar_t exe[MAX_PATH];
    ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --child-sleep";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    bool started = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                    nullptr, &si, &pi);
    CHECK(started);
    if (!started) return;
    CHECK(::WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT);  // still running

    // Process tools, on the child only.
    std::string path = sys::processPath(pi.dwProcessId);
    CHECK(path.size() > 20 && path.substr(path.size() - 19) == "brute_sys_tests.exe");
    CHECK(sys::getPriority(pi.dwProcessId) == sys::Priority::Normal);
    CHECK(sys::setPriority(pi.dwProcessId, sys::Priority::BelowNormal) == sys::EndResult::Ok);
    CHECK(sys::getPriority(pi.dwProcessId) == sys::Priority::BelowNormal);
    CHECK(sys::setPriority(pi.dwProcessId, sys::Priority::Realtime) == sys::EndResult::Refused);
    CHECK(sys::getPriority(pi.dwProcessId) == sys::Priority::BelowNormal);
    CHECK(sys::setPriority(4, sys::Priority::Idle) == sys::EndResult::Refused);
    CHECK(std::string(sys::priorityName(sys::Priority::AboveNormal)) == "Above normal");

    CHECK(sys::endProcess(pi.dwProcessId) == sys::EndResult::Ok);
    CHECK(::WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0);
    DWORD code = 0;
    ::GetExitCodeProcess(pi.hProcess, &code);
    CHECK(code == 1);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--child-sleep") == 0) {
        ::Sleep(30000);
        return 0;
    }
    testFormatting();
    testGrouping();
    testSampler();
    testEndProcess();
    std::printf("%d checks, %d failed\n", g_passed + g_failed, g_failed);
    return g_failed ? 1 : 0;
}
