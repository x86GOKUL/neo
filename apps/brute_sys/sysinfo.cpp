// BRUTE//SYS system sampler. Windows APIs used:
//   CPU      GetSystemTimes (total), NtQuerySystemInformation (per core)
//   memory   GlobalMemoryStatusEx, GetPerformanceInfo
//   GPU      PDH "GPU Engine" / "GPU Adapter Memory" counters, DXGI for the name
//   disk     PDH "PhysicalDisk(_Total)" counters, GetDiskFreeSpaceEx per drive
//   network  GetIfTable2 octet counters
//   process  Toolhelp snapshot + GetProcessTimes / GetProcessMemoryInfo
// PDH counters are added with PdhAddEnglishCounter so they work on any
// Windows display language.

#include "sysinfo.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <winioctl.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <cstdlib>
#include <setupapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace sys {

// ---------------------------------------------------------------------------
// History
// ---------------------------------------------------------------------------

void History::push(float x) {
    v[head] = x;
    head = (head + 1) % kHistory;
    count = std::min(count + 1, kHistory);
}

float History::at(int i) const { return v[(head - count + i + 2 * kHistory) % kHistory]; }

float History::last() const { return count ? v[(head - 1 + kHistory) % kHistory] : 0.0f; }

float History::max() const {
    float m = 0.0f;
    for (int i = 0; i < count; ++i) m = std::max(m, at(i));
    return m;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

std::string toUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.pop_back();  // terminating zero
    return s;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

std::uint64_t ft64(const FILETIME& f) {
    return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime;
}

double nowSeconds() {
    static const double freq = [] {
        LARGE_INTEGER f;
        ::QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER c;
    ::QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / freq;
}

float clampPct(double v) { return static_cast<float>(std::min(100.0, std::max(0.0, v))); }

// Layout of SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION (class 8).
struct ProcessorTimes {
    LARGE_INTEGER idle, kernel, user, dpc, interrupt;
    ULONG interruptCount;
};
using NtQuerySystemInformationFn = LONG(WINAPI*)(int, PVOID, ULONG, PULONG);
using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);

template <typename Fn>
Fn ntdllProc(const char* name) {
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return nullptr;
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(ntdll, name)));
}

std::string readCpuName() {
    wchar_t buf[256] = {};
    DWORD size = sizeof buf;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                       L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
        return "Unknown CPU";
    return trim(toUtf8(buf));
}

int countPhysicalCores() {
    DWORD len = 0;
    ::GetLogicalProcessorInformation(nullptr, &len);
    if (len == 0) return 0;
    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> v(len / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
    if (!::GetLogicalProcessorInformation(v.data(), &len)) return 0;
    int cores = 0;
    for (const auto& e : v)
        if (e.Relationship == RelationProcessorCore) ++cores;
    return cores;
}

std::string readOsName() {
    auto rtlGetVersion = ntdllProc<RtlGetVersionFn>("RtlGetVersion");
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (!rtlGetVersion || rtlGetVersion(&v) != 0) return "WINDOWS";
    char buf[64];
    std::snprintf(buf, sizeof buf, "WINDOWS %s  BUILD %lu",
                  v.dwMajorVersion >= 10 && v.dwBuildNumber >= 22000 ? "11" : (v.dwMajorVersion >= 10 ? "10" : ""),
                  static_cast<unsigned long>(v.dwBuildNumber));
    return buf;
}

// Hardware GPUs, most dedicated memory first. LUIDs are formatted like PDH
// instance names: "LUID_0X00000000_0X0000D1A5".
std::vector<GpuInfo> listGpus() {
    std::vector<GpuInfo> out;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return out;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(adapter->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            GpuInfo gpu;
            gpu.name = trim(toUtf8(d.Description));
            gpu.memTotal = d.DedicatedVideoMemory;
            char luid[64];
            std::snprintf(luid, sizeof luid, "LUID_0X%08lX_0X%08lX",
                          static_cast<unsigned long>(static_cast<DWORD>(d.AdapterLuid.HighPart)),
                          static_cast<unsigned long>(d.AdapterLuid.LowPart));
            // The same GPU can show up several times (per output or display
            // path) with different LUIDs: merge entries with the same name and memory.
            GpuInfo* same = nullptr;
            for (GpuInfo& o : out)
                if (o.name == gpu.name && o.memTotal == gpu.memTotal) same = &o;
            if (!same) {
                gpu.luids.push_back(luid);
                out.push_back(std::move(gpu));
            } else if (std::find(same->luids.begin(), same->luids.end(), luid) == same->luids.end()) {
                same->luids.push_back(luid);
            }
        }
        adapter->Release();
    }
    factory->Release();
    std::stable_sort(out.begin(), out.end(),
                     [](const GpuInfo& a, const GpuInfo& b) { return a.memTotal > b.memTotal; });
    return out;
}

// PDH -----------------------------------------------------------------------

struct Pdh {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER diskRead = nullptr, diskWrite = nullptr, diskIdle = nullptr;
    PDH_HCOUNTER gpuEngine = nullptr, gpuMemory = nullptr;
    PDH_HCOUNTER thermal = nullptr, cpuPerf = nullptr;

    bool open() {
        if (::PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
            query = nullptr;
            return false;
        }
        add(L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", diskRead);
        add(L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", diskWrite);
        add(L"\\PhysicalDisk(_Total)\\% Idle Time", diskIdle);
        add(L"\\GPU Engine(*)\\Utilization Percentage", gpuEngine);
        add(L"\\GPU Adapter Memory(*)\\Dedicated Usage", gpuMemory);
        add(L"\\Thermal Zone Information(*)\\Temperature", thermal);  // Kelvin
        add(L"\\Processor Information(_Total)\\% Processor Performance", cpuPerf);  // % of base clock
        ::PdhCollectQueryData(query);  // rate counters need a first reading
        return true;
    }
    void add(const wchar_t* path, PDH_HCOUNTER& c) {
        if (::PdhAddEnglishCounterW(query, path, 0, &c) != ERROR_SUCCESS) c = nullptr;
    }
    ~Pdh() {
        if (query) ::PdhCloseQuery(query);
    }
};

bool pdhValid(DWORD status) { return status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA; }

bool pdhValue(PDH_HCOUNTER c, double& out) {
    if (!c) return false;
    PDH_FMT_COUNTERVALUE v;
    if (::PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &v) != ERROR_SUCCESS)
        return false;
    if (!pdhValid(v.CStatus)) return false;
    out = v.doubleValue;
    return true;
}

// Values of a wildcard counter, with upper-cased instance names.
bool pdhArray(PDH_HCOUNTER c, std::vector<std::pair<std::string, double>>& out) {
    out.clear();
    if (!c) return false;
    DWORD size = 0, count = 0;
    PDH_STATUS s = ::PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr);
    if (s == ERROR_SUCCESS) return true;  // no instances
    if (s != static_cast<PDH_STATUS>(PDH_MORE_DATA)) return false;
    std::vector<BYTE> buf(size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    if (::PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items) != ERROR_SUCCESS)
        return false;
    for (DWORD i = 0; i < count; ++i)
        if (pdhValid(items[i].FmtValue.CStatus))
            out.emplace_back(upper(toUtf8(items[i].szName)), items[i].FmtValue.doubleValue);
    return true;
}

// Battery driver interface (poclass.h / batclass.h, which differ between
// compilers, so the few pieces needed are spelled out here).
const GUID kBatteryClass = {0x72631e54, 0x78A4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}};
constexpr DWORD kIoctlBatteryQueryTag = 0x294040;     // CTL_CODE(FILE_DEVICE_BATTERY, 0x10, ...)
constexpr DWORD kIoctlBatteryQueryStatus = 0x29404C;  // CTL_CODE(FILE_DEVICE_BATTERY, 0x13, ...)
constexpr LONG kBatteryUnknownRate = static_cast<LONG>(0x80000000);
struct BatteryWaitStatus {
    ULONG tag, timeout, powerState, lowCapacity, highCapacity;
};
struct BatteryStatus {
    ULONG powerState, capacity, voltage;
    LONG rate;  // mW: positive while charging, negative while discharging
};

std::vector<std::wstring> findBatteries() {
    std::vector<std::wstring> paths;
    HDEVINFO devs = ::SetupDiGetClassDevsW(&kBatteryClass, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) return paths;
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof iface;
    for (DWORD i = 0; i < 8 && ::SetupDiEnumDeviceInterfaces(devs, nullptr, &kBatteryClass, i, &iface); ++i) {
        DWORD need = 0;
        ::SetupDiGetDeviceInterfaceDetailW(devs, &iface, nullptr, 0, &need, nullptr);
        if (need == 0) continue;
        std::vector<BYTE> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (::SetupDiGetDeviceInterfaceDetailW(devs, &iface, detail, need, nullptr, nullptr))
            paths.emplace_back(detail->DevicePath);
    }
    ::SetupDiDestroyDeviceInfoList(devs);
    return paths;
}

// Total charge (+) or discharge (-) power of all batteries, in watts.
// Model name and temperature sensors of each physical drive. Opening a drive
// with no access rights is enough for these property queries.
std::vector<Snapshot::DriveTemp> readDriveTemps() {
    struct TempInfo {
        USHORT index;
        SHORT temperature, overThreshold, underThreshold;
        BOOLEAN overChangeable, underChangeable, eventGenerated, reserved0;
        ULONG reserved1;
    };
    struct TempDescriptor {
        ULONG version, size;
        SHORT critical, warning;
        USHORT count;
        UCHAR reserved0[2];
        ULONG reserved1[2];
        TempInfo info[8];
    };
    struct Query {
        ULONG property, type;
        UCHAR extra[1];
    };
    std::vector<Snapshot::DriveTemp> out;
    for (int i = 0; i < 16; ++i) {
        wchar_t path[32];
        std::swprintf(path, 32, L"\\\\.\\PhysicalDrive%d", i);
        HANDLE h = ::CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        Snapshot::DriveTemp d;
        Query q{0, 0, {0}};  // StorageDeviceProperty, standard query
        BYTE buf[1024] = {};
        DWORD got = 0;
        if (::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf - 1, &got, nullptr)) {
            auto* desc = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf);
            if (desc->ProductIdOffset && desc->ProductIdOffset < sizeof buf) d.model = reinterpret_cast<char*>(buf) + desc->ProductIdOffset;
            while (!d.model.empty() && d.model.back() == ' ') d.model.pop_back();
        }
        if (d.model.empty()) d.model = "Drive " + std::to_string(i);
        q.property = 52;  // StorageDeviceTemperatureProperty
        TempDescriptor t{};
        if (::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &t, sizeof t, &got, nullptr)) {
            for (USHORT k = 0; k < t.count && k < 8; ++k)
                if (t.info[k].temperature > 0 && t.info[k].temperature < 150) d.temps.push_back(t.info[k].temperature);
            d.warning = t.warning;
            d.critical = t.critical;
        }
        ::CloseHandle(h);
        if (!d.temps.empty()) out.push_back(std::move(d));
    }
    return out;
}

// Rate, charge, voltage and health of all batteries (summed).
bool readBattery(const std::vector<std::wstring>& paths, Snapshot& s) {
    constexpr DWORD kIoctlBatteryQueryInformation = 0x294044;
    struct InfoQuery {
        ULONG tag, level;
        LONG atRate;
    };
    struct BatteryInformation {
        ULONG capabilities;
        UCHAR technology, reserved[3], chemistry[4];
        ULONG designed, fullCharged, alert1, alert2, criticalBias, cycleCount;
    };
    bool any = false;
    double total = 0.0;
    for (const std::wstring& path : paths) {
        HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        ULONG wait = 0, tag = 0;
        DWORD got = 0;
        if (::DeviceIoControl(h, kIoctlBatteryQueryTag, &wait, sizeof wait, &tag, sizeof tag, &got, nullptr) && tag) {
            BatteryWaitStatus in{};
            in.tag = tag;
            BatteryStatus st{};
            if (::DeviceIoControl(h, kIoctlBatteryQueryStatus, &in, sizeof in, &st, sizeof st, &got, nullptr) &&
                st.rate != kBatteryUnknownRate) {
                total += st.rate / 1000.0;
                any = true;
            }
            if (st.capacity != 0xFFFFFFFF) s.batteryNowWh += st.capacity / 1000.0f;
            if (st.voltage != 0xFFFFFFFF && st.voltage > 0) s.batteryVolts = st.voltage / 1000.0f;
            InfoQuery iq{tag, 0, 0};  // BatteryInformation
            BatteryInformation bi{};
            if (::DeviceIoControl(h, kIoctlBatteryQueryInformation, &iq, sizeof iq, &bi, sizeof bi, &got, nullptr)) {
                s.batteryDesignWh += bi.designed / 1000.0f;
                s.batteryFullWh += bi.fullCharged / 1000.0f;
                s.batteryCycles = std::max(s.batteryCycles, static_cast<int>(bi.cycleCount));
            }
            iq.level = 4;  // BatteryDeviceName
            wchar_t name[64] = {};
            if (s.batteryName.empty() &&
                ::DeviceIoControl(h, kIoctlBatteryQueryInformation, &iq, sizeof iq, name, sizeof name - sizeof(wchar_t), &got, nullptr))
                s.batteryName = toUtf8(name);
        }
        ::CloseHandle(h);
    }
    s.batteryWatts = static_cast<float>(total);
    if (any && total < -0.5 && s.batteryNowWh > 0.0f) s.batteryMinutesLeft = static_cast<int>(s.batteryNowWh / -total * 60.0);
    return any;
}

struct CoreTimes {
    std::uint64_t idle = 0, total = 0;
};

struct ProcPrev {
    std::uint64_t created = 0, cpu = 0, io = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// Sampler
// ---------------------------------------------------------------------------

struct Sampler::Impl {
    StaticInfo info;
    int gpuShown = -1;  // GPU shown last time, kept unless another is clearly busier
    NtQuerySystemInformationFn ntQuerySystemInformation = nullptr;
    Pdh pdh;
    bool pdhOk = false;

    std::mutex sampleMutex;  // one sample() at a time; guards everything below up to `latest`
    bool havePrev = false;
    double prevTime = 0.0;
    std::uint64_t prevIdle = 0, prevKernel = 0, prevUser = 0;
    std::vector<CoreTimes> prevCores;
    std::unordered_map<std::uint32_t, ProcPrev> prevProc;
    std::unordered_map<std::uint32_t, float> procGpu;
    float cpuBaseMhz = 0.0f;
    double driveTempsTime = -100.0;
    std::vector<Snapshot::DriveTemp> driveTemps;  // from samplePdh, used by sampleProcesses
    std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> prevNet;
    double drivesTime = -100.0;
    std::vector<DriveInfo> drives;
    double batteriesTime = -100.0;
    std::vector<std::wstring> batteries;
    std::vector<History> gpuHists;
    History cpuHist, memHist, gpuHist, diskReadHist, diskWriteHist, netDownHist, netUpHist;
    std::uint64_t sequence = 0;

    mutable std::mutex latestMutex;
    Snapshot latest;

    std::thread worker;
    std::mutex wakeMutex;
    std::condition_variable wakeCv;
    bool quit = false, wake = false;
    std::atomic<int> intervalMs{1000};
    std::atomic<bool> paused{false};

    void sampleCpu(Snapshot& s);
    void sampleMemory(Snapshot& s);
    void samplePdh(Snapshot& s);
    void sampleNetwork(Snapshot& s, double dt);
    void sampleDrives(double now);
    void sampleProcesses(Snapshot& s, double dt);
};

Sampler::Sampler() : impl_(std::make_unique<Impl>()) {
    StaticInfo& in = impl_->info;
    DWORD mhz = 0, mhzSize = sizeof mhz;  // base clock, for the effective-clock reading
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", RRF_RT_REG_DWORD,
                       nullptr, &mhz, &mhzSize) == ERROR_SUCCESS)
        impl_->cpuBaseMhz = static_cast<float>(mhz);
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    in.logicalCpus = static_cast<int>(si.dwNumberOfProcessors);
    in.physicalCores = countPhysicalCores();
    in.cpuName = readCpuName();
    in.osName = readOsName();
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (::GlobalMemoryStatusEx(&ms)) in.memTotal = ms.ullTotalPhys;
    in.gpus = listGpus();
    impl_->ntQuerySystemInformation = ntdllProc<NtQuerySystemInformationFn>("NtQuerySystemInformation");
    impl_->pdhOk = impl_->pdh.open();
}

Sampler::~Sampler() { stop(); }

const StaticInfo& Sampler::info() const { return impl_->info; }

void Sampler::Impl::sampleCpu(Snapshot& s) {
    FILETIME fi, fk, fu;
    if (::GetSystemTimes(&fi, &fk, &fu)) {
        std::uint64_t idle = ft64(fi), kernel = ft64(fk), user = ft64(fu);  // kernel includes idle
        if (havePrev) {
            double total = static_cast<double>((kernel - prevKernel) + (user - prevUser));
            double idleD = static_cast<double>(idle - prevIdle);
            s.cpu = total > 0.0 ? clampPct(100.0 * (total - idleD) / total) : 0.0f;
        }
        prevIdle = idle;
        prevKernel = kernel;
        prevUser = user;
    }

    if (!ntQuerySystemInformation || info.logicalCpus <= 0) return;
    std::vector<ProcessorTimes> buf(static_cast<size_t>(info.logicalCpus));
    ULONG got = 0;
    if (ntQuerySystemInformation(8, buf.data(), static_cast<ULONG>(buf.size() * sizeof(ProcessorTimes)), &got) < 0)
        return;
    size_t n = got / sizeof(ProcessorTimes);
    std::vector<CoreTimes> cur(n);
    s.cores.assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        cur[i].idle = static_cast<std::uint64_t>(buf[i].idle.QuadPart);
        cur[i].total = static_cast<std::uint64_t>(buf[i].kernel.QuadPart + buf[i].user.QuadPart);
        if (havePrev && prevCores.size() == n) {
            double total = static_cast<double>(cur[i].total - prevCores[i].total);
            double idle = static_cast<double>(cur[i].idle - prevCores[i].idle);
            s.cores[i] = total > 0.0 ? clampPct(100.0 * (total - idle) / total) : 0.0f;
        }
    }
    prevCores = std::move(cur);
}

void Sampler::Impl::sampleMemory(Snapshot& s) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (::GlobalMemoryStatusEx(&ms)) {
        s.memTotal = ms.ullTotalPhys;
        s.memUsed = ms.ullTotalPhys - ms.ullAvailPhys;
    }
    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof pi;
    if (::GetPerformanceInfo(&pi, sizeof pi)) {
        s.commitUsed = static_cast<std::uint64_t>(pi.CommitTotal) * pi.PageSize;
        s.commitLimit = static_cast<std::uint64_t>(pi.CommitLimit) * pi.PageSize;
        s.cached = static_cast<std::uint64_t>(pi.SystemCache) * pi.PageSize;
        s.handleCount = pi.HandleCount;
        s.processCount = pi.ProcessCount;
        s.threadCount = pi.ThreadCount;
    }
}

void Sampler::Impl::samplePdh(Snapshot& s) {
    if (!pdhOk || ::PdhCollectQueryData(pdh.query) != ERROR_SUCCESS) return;

    double read = 0, write = 0, idle = 0;
    if (pdhValue(pdh.diskRead, read) && pdhValue(pdh.diskWrite, write)) {
        s.diskAvailable = true;
        s.diskRead = read;
        s.diskWrite = write;
        if (pdhValue(pdh.diskIdle, idle)) s.diskBusy = clampPct(100.0 - idle);
    }

    double perf = 0.0;
    if (cpuBaseMhz > 0.0f && pdhValue(pdh.cpuPerf, perf) && perf > 0.0) {
        s.cpuBaseMhz = cpuBaseMhz;
        s.cpuMhz = static_cast<float>(cpuBaseMhz * perf / 100.0);
    }
    // GPU usage per adapter: sum each engine type (3D, Copy, VideoDecode...)
    // over all processes; the busiest type is the adapter's usage, as in
    // Task Manager. Index gpus.size() collects instances matching no adapter.
    std::vector<std::pair<std::string, double>> engines, memory;
    // Thermal zones report Kelvin; unused zones read 0 K, so keep sane values only.
    if (pdhArray(pdh.thermal, engines)) {
        for (const auto& [name, kelvin] : engines) {
            double c = kelvin - 273.15;
            if (c > 1.0 && c < 125.0) s.thermalZones.push_back({name, static_cast<float>(c)});
            if (c > 1.0 && c < 125.0 && (!s.hasTemperature || c > s.temperatureC)) {
                s.hasTemperature = true;
                s.temperatureC = static_cast<float>(c);
            }
        }
    }
    bool haveEngines = pdhArray(pdh.gpuEngine, engines);
    bool haveMemory = pdhArray(pdh.gpuMemory, memory);
    if (!haveEngines) return;
    const std::vector<GpuInfo>& gpus = info.gpus;
    size_t n = gpus.size();
    auto adapterOf = [&](const std::string& instance) {
        for (size_t i = 0; i < n; ++i)
            for (const std::string& luid : gpus[i].luids)
                if (instance.find(luid) != std::string::npos) return i;
        return n;
    };
    std::vector<std::map<std::string, double>> perType(n + 1);
    std::unordered_map<std::uint32_t, std::map<std::string, double>> perPid;  // "PID_1234_..._ENGTYPE_3D"
    for (const auto& [name, value] : engines) {
        size_t p = name.find("ENGTYPE_");
        std::string type = p == std::string::npos ? "?" : name.substr(p + 8);
        perType[adapterOf(name)][type] += value;
        if (name.rfind("PID_", 0) == 0) perPid[static_cast<std::uint32_t>(std::strtoul(name.c_str() + 4, nullptr, 10))][type] += value;
    }
    procGpu.clear();
    for (const auto& [pid, types] : perPid) {
        double top = 0.0;
        for (const auto& [type, value] : types) top = std::max(top, value);
        if (top > 0.0) procGpu[pid] = clampPct(top);
    }
    std::vector<double> usage(n + 1, 0.0), memUsed(n + 1, 0.0);
    for (size_t i = 0; i <= n; ++i)
        for (const auto& [type, value] : perType[i]) usage[i] = std::max(usage[i], value);
    if (haveMemory)
        for (const auto& [name, value] : memory) memUsed[adapterOf(name)] += value;
    s.gpus.resize(n);
    for (size_t i = 0; i < n; ++i) {
        s.gpus[i].usage = clampPct(usage[i]);
        s.gpus[i].memUsed = static_cast<std::uint64_t>(memUsed[i]);
    }

    // Show the busiest adapter; stay on the current one unless another is
    // clearly busier, so the tile doesn't flicker between two idle GPUs.
    int best = gpuShown >= 0 && gpuShown < static_cast<int>(n) ? gpuShown : -1;
    for (size_t i = 0; i < n; ++i) {
        if (best < 0) { best = static_cast<int>(i); continue; }
        double margin = usage[static_cast<size_t>(best)] < 1.0 && usage[i] < 1.0 ? 0.0 : 5.0;
        bool busier = usage[i] > usage[static_cast<size_t>(best)] + margin;
        bool sameButMoreMemory = margin == 0.0 && memUsed[i] > memUsed[static_cast<size_t>(best)] * 1.5 + 64e6;
        if (busier || sameButMoreMemory) best = static_cast<int>(i);
    }
    s.gpuAvailable = true;
    if (best >= 0) {
        gpuShown = best;
        s.gpuIndex = best;
        s.gpu = clampPct(usage[static_cast<size_t>(best)]);
        s.gpuMemUsed = static_cast<std::uint64_t>(memUsed[static_cast<size_t>(best)]);
    } else {  // no DXGI adapters: report whatever PDH sees
        s.gpu = clampPct(usage[n]);
        s.gpuMemUsed = static_cast<std::uint64_t>(memUsed[n]);
    }
}

void Sampler::Impl::sampleNetwork(Snapshot& s, double dt) {
    MIB_IF_TABLE2* table = nullptr;
    if (::GetIfTable2(&table) != NO_ERROR) return;
    std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> cur;
    std::uint64_t busiest = 0;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& r = table->Table[i];
        // Real adapters only: skip loopback, virtual adapters and filter layers
        // (those would count the same traffic again).
        if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || !r.InterfaceAndOperStatusFlags.HardwareInterface ||
            r.InterfaceAndOperStatusFlags.FilterInterface || r.OperStatus != IfOperStatusUp)
            continue;
        std::uint64_t key = r.InterfaceLuid.Value;
        cur[key] = {r.InOctets, r.OutOctets};
        auto it = prevNet.find(key);
        if (havePrev && dt > 0.0 && it != prevNet.end()) {
            std::uint64_t in = r.InOctets >= it->second.first ? r.InOctets - it->second.first : 0;
            std::uint64_t out = r.OutOctets >= it->second.second ? r.OutOctets - it->second.second : 0;
            s.netDown += static_cast<double>(in) / dt;
            s.netUp += static_cast<double>(out) / dt;
            if (in + out >= busiest) {
                busiest = in + out;
                s.netAdapter = toUtf8(r.Alias);
            }
        } else if (s.netAdapter.empty()) {
            s.netAdapter = toUtf8(r.Alias);
        }
    }
    prevNet = std::move(cur);
    ::FreeMibTable(table);
}

void Sampler::Impl::sampleDrives(double now) {
    if (now - drivesTime < 5.0) return;  // sizes change slowly
    drivesTime = now;
    driveTemps = readDriveTemps();
    drives.clear();
    DWORD oldMode = 0;
    ::SetThreadErrorMode(SEM_FAILCRITICALERRORS, &oldMode);  // no "insert a disk" dialogs
    DWORD mask = ::GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        UINT type = ::GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        ULARGE_INTEGER freeToUser, total, totalFree;
        if (!::GetDiskFreeSpaceExW(root, &freeToUser, &total, &totalFree) || total.QuadPart == 0) continue;
        wchar_t label[MAX_PATH + 1] = {}, fs[MAX_PATH + 1] = {};
        ::GetVolumeInformationW(root, label, MAX_PATH + 1, nullptr, nullptr, nullptr, fs, MAX_PATH + 1);
        DriveInfo d;
        d.root = toUtf8(root);
        d.label = toUtf8(label);
        d.fs = toUtf8(fs);
        d.total = total.QuadPart;
        d.free = freeToUser.QuadPart;
        d.removable = type == DRIVE_REMOVABLE;
        drives.push_back(std::move(d));
    }
    ::SetThreadErrorMode(oldMode, nullptr);
}

void Sampler::Impl::sampleProcesses(Snapshot& s, double dt) {
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    double wall = dt * 1e7 * std::max(1, info.logicalCpus);  // 100 ns units across all CPUs
    std::unordered_map<std::uint32_t, ProcPrev> cur;
    cur.reserve(prevProc.size() + 16);
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    if (::Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0) continue;  // "System Idle Process" is not a process
            ProcessInfo p;
            p.pid = pe.th32ProcessID;
            p.parent = pe.th32ParentProcessID;
            p.threads = pe.cntThreads;
            p.name = toUtf8(pe.szExeFile);
            if (HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid)) {
                FILETIME created, exited, kernel, user;
                if (::GetProcessTimes(h, &created, &exited, &kernel, &user)) {
                    ProcPrev now{ft64(created), ft64(kernel) + ft64(user), 0};
                    IO_COUNTERS io{};
                    if (::GetProcessIoCounters(h, &io)) now.io = io.ReadTransferCount + io.WriteTransferCount;
                    auto it = prevProc.find(p.pid);
                    if (it != prevProc.end() && it->second.created == now.created && wall > 0.0 &&
                        now.cpu >= it->second.cpu)
                    {
                        p.cpu = clampPct(100.0 * static_cast<double>(now.cpu - it->second.cpu) / wall);
                        if (now.io >= it->second.io) p.io = static_cast<double>(now.io - it->second.io) / dt;
                    }
                    cur[p.pid] = now;
                    p.accessible = true;
                }
                PROCESS_MEMORY_COUNTERS pmc{};
                pmc.cb = sizeof pmc;
                if (::GetProcessMemoryInfo(h, &pmc, sizeof pmc)) {
                    p.memory = pmc.WorkingSetSize;
                    p.accessible = true;
                }
                ::CloseHandle(h);
            }
            if (auto gi = procGpu.find(p.pid); gi != procGpu.end()) p.gpu = gi->second;
            s.processes.push_back(std::move(p));
        } while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);
    prevProc = std::move(cur);
}

void Sampler::sample() {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lock(m.sampleMutex);
    Snapshot s;
    double now = nowSeconds();
    double dt = m.havePrev ? now - m.prevTime : 0.0;

    m.sampleCpu(s);
    m.sampleMemory(s);
    m.samplePdh(s);
    m.sampleNetwork(s, dt);
    m.sampleDrives(now);
    m.sampleProcesses(s, dt);

    s.uptimeMs = ::GetTickCount64();
    SYSTEM_POWER_STATUS ps;
    if (::GetSystemPowerStatus(&ps)) {
        s.hasBattery = ps.BatteryFlag != 128 && ps.BatteryFlag != 255 && ps.BatteryLifePercent != 255;
        s.batteryPercent = ps.BatteryLifePercent;
        s.charging = ps.ACLineStatus == 1;
    }
    if (s.hasBattery) {
        if (m.batteries.empty() && now - m.batteriesTime > 30.0) {  // look again now and then
            m.batteries = findBatteries();
            m.batteriesTime = now;
        }
        s.hasBatteryRate = readBattery(m.batteries, s);
    }

    if (m.havePrev) {  // CPU usage and rates need two samples
        m.cpuHist.push(s.cpu);
        m.memHist.push(s.memTotal ? 100.0f * static_cast<float>(s.memUsed) / static_cast<float>(s.memTotal) : 0.0f);
        m.gpuHist.push(s.gpu);
        m.diskReadHist.push(static_cast<float>(s.diskRead));
        m.diskWriteHist.push(static_cast<float>(s.diskWrite));
        m.netDownHist.push(static_cast<float>(s.netDown));
        m.netUpHist.push(static_cast<float>(s.netUp));
        if (!s.gpus.empty()) {
            m.gpuHists.resize(s.gpus.size());
            for (size_t i = 0; i < s.gpus.size(); ++i) m.gpuHists[i].push(s.gpus[i].usage);
        }
    }
    for (size_t i = 0; i < s.gpus.size() && i < m.gpuHists.size(); ++i) s.gpus[i].hist = m.gpuHists[i];
    s.cpuHist = m.cpuHist;
    s.memHist = m.memHist;
    s.gpuHist = m.gpuHist;
    s.diskReadHist = m.diskReadHist;
    s.diskWriteHist = m.diskWriteHist;
    s.netDownHist = m.netDownHist;
    s.netUpHist = m.netUpHist;
    s.drives = m.drives;
    s.driveTemps = m.driveTemps;
    s.intervalMs = m.intervalMs;
    s.sequence = ++m.sequence;

    m.prevTime = now;
    m.havePrev = true;
    std::lock_guard<std::mutex> latestLock(m.latestMutex);
    m.latest = std::move(s);
}

bool Sampler::latest(Snapshot& out) const {
    std::lock_guard<std::mutex> lock(impl_->latestMutex);
    if (impl_->latest.sequence <= out.sequence) return false;
    out = impl_->latest;
    return true;
}

void Sampler::start(int intervalMs) {
    stop();
    Impl& m = *impl_;
    m.intervalMs = intervalMs;
    m.quit = false;
    m.worker = std::thread([&m, this] {
        for (;;) {
            if (!m.paused) sample();
            std::unique_lock<std::mutex> lock(m.wakeMutex);
            m.wakeCv.wait_for(lock, std::chrono::milliseconds(m.intervalMs.load()), [&] { return m.quit || m.wake; });
            m.wake = false;
            if (m.quit) break;
        }
    });
}

void Sampler::stop() {
    Impl& m = *impl_;
    if (!m.worker.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(m.wakeMutex);
        m.quit = true;
    }
    m.wakeCv.notify_all();
    m.worker.join();
}

void Sampler::setInterval(int intervalMs) {
    impl_->intervalMs = intervalMs;
    {
        std::lock_guard<std::mutex> lock(impl_->wakeMutex);
        impl_->wake = true;  // sample right away at the new pace
    }
    impl_->wakeCv.notify_all();
}

int Sampler::interval() const { return impl_->intervalMs; }
void Sampler::setPaused(bool paused) { impl_->paused = paused; }
bool Sampler::paused() const { return impl_->paused; }

// ---------------------------------------------------------------------------
// Ending processes
// ---------------------------------------------------------------------------

bool isCriticalProcess(std::uint32_t pid, const std::string& name) {
    if (pid == 0 || pid == 4) return true;
    static const char* const kCritical[] = {
        "system",       "system idle process", "registry",   "memory compression", "secure system",
        "smss.exe",     "csrss.exe",           "wininit.exe", "winlogon.exe",      "services.exe",
        "lsass.exe",    "lsaiso.exe",          "dwm.exe"};
    std::string n = lower(name);
    for (const char* c : kCritical)
        if (n == c) return true;
    return false;
}

EndResult endProcess(std::uint32_t pid) {
    if (pid == 0 || pid == 4 || pid == ::GetCurrentProcessId()) return EndResult::Refused;
    HANDLE h = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        DWORD e = ::GetLastError();
        if (e == ERROR_ACCESS_DENIED) return EndResult::AccessDenied;
        if (e == ERROR_INVALID_PARAMETER) return EndResult::NotFound;
        return EndResult::Failed;
    }
    std::string name;
    wchar_t path[MAX_PATH * 2];
    DWORD len = MAX_PATH * 2;
    if (::QueryFullProcessImageNameW(h, 0, path, &len)) {
        name = toUtf8(path);
        size_t slash = name.find_last_of("\\/");
        if (slash != std::string::npos) name = name.substr(slash + 1);
    }
    if (isCriticalProcess(pid, name)) {
        ::CloseHandle(h);
        return EndResult::Refused;
    }
    BOOL ok = ::TerminateProcess(h, 1);
    DWORD e = ::GetLastError();
    ::CloseHandle(h);
    if (ok) return EndResult::Ok;
    return e == ERROR_ACCESS_DENIED ? EndResult::AccessDenied : EndResult::Failed;
}

const char* endResultText(EndResult r) {
    switch (r) {
    case EndResult::Ok: return "Done";
    case EndResult::Refused: return "Windows needs this process, so it was left alone";
    case EndResult::AccessDenied: return "Access denied: run as administrator for this process";
    case EndResult::NotFound: return "It had already exited";
    case EndResult::Failed: break;
    }
    return "Windows refused";
}

// ---------------------------------------------------------------------------
// Process tools
// ---------------------------------------------------------------------------

std::string processPath(std::uint32_t pid) {
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t path[MAX_PATH * 2];
    DWORD len = MAX_PATH * 2;
    std::string out;
    if (::QueryFullProcessImageNameW(h, 0, path, &len)) out = toUtf8(path);
    ::CloseHandle(h);
    return out;
}

const char* priorityName(Priority p) {
    switch (p) {
    case Priority::Idle: return "Low";
    case Priority::BelowNormal: return "Below normal";
    case Priority::Normal: return "Normal";
    case Priority::AboveNormal: return "Above normal";
    case Priority::High: return "High";
    case Priority::Realtime: return "Realtime";
    case Priority::Unknown: break;
    }
    return "Unknown";
}

Priority getPriority(std::uint32_t pid) {
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return Priority::Unknown;
    DWORD c = ::GetPriorityClass(h);
    ::CloseHandle(h);
    switch (c) {
    case IDLE_PRIORITY_CLASS: return Priority::Idle;
    case BELOW_NORMAL_PRIORITY_CLASS: return Priority::BelowNormal;
    case NORMAL_PRIORITY_CLASS: return Priority::Normal;
    case ABOVE_NORMAL_PRIORITY_CLASS: return Priority::AboveNormal;
    case HIGH_PRIORITY_CLASS: return Priority::High;
    case REALTIME_PRIORITY_CLASS: return Priority::Realtime;
    default: return Priority::Unknown;
    }
}

EndResult setPriority(std::uint32_t pid, Priority p) {
    static const DWORD kClass[] = {IDLE_PRIORITY_CLASS, BELOW_NORMAL_PRIORITY_CLASS, NORMAL_PRIORITY_CLASS,
                                   ABOVE_NORMAL_PRIORITY_CLASS, HIGH_PRIORITY_CLASS};
    if (p == Priority::Realtime || p == Priority::Unknown || pid == 0 || pid == 4) return EndResult::Refused;
    std::string path = processPath(pid);
    std::string name = path.substr(path.find_last_of("\\/") == std::string::npos ? 0 : path.find_last_of("\\/") + 1);
    if (isCriticalProcess(pid, name)) return EndResult::Refused;
    HANDLE h = ::OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        DWORD e = ::GetLastError();
        if (e == ERROR_ACCESS_DENIED) return EndResult::AccessDenied;
        if (e == ERROR_INVALID_PARAMETER) return EndResult::NotFound;
        return EndResult::Failed;
    }
    BOOL ok = ::SetPriorityClass(h, kClass[static_cast<int>(p)]);
    DWORD e = ::GetLastError();
    ::CloseHandle(h);
    if (ok) return EndResult::Ok;
    return e == ERROR_ACCESS_DENIED ? EndResult::AccessDenied : EndResult::Failed;
}

bool openFileLocation(const std::string& path) {
    if (path.empty()) return false;
    int n = ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
    std::wstring args = L"/select,\"" + w + L"\"";
    return reinterpret_cast<INT_PTR>(::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr,
                                                     SW_SHOWNORMAL)) > 32;
}

// ---------------------------------------------------------------------------
// Grouping and formatting
// ---------------------------------------------------------------------------

std::vector<ProcessInfo> groupByName(const std::vector<ProcessInfo>& list) {
    std::vector<ProcessInfo> out;
    std::unordered_map<std::string, size_t> index;
    for (const ProcessInfo& p : list) {
        std::string key = lower(p.name);
        auto it = index.find(key);
        if (it == index.end()) {
            index.emplace(key, out.size());
            out.push_back(p);
            out.back().instances = 1;
            continue;
        }
        ProcessInfo& g = out[it->second];
        g.cpu = std::min(100.0f, g.cpu + p.cpu);
        g.memory += p.memory;
        g.io += p.io;
        g.gpu = std::min(100.0f, g.gpu + p.gpu);
        g.threads += p.threads;
        g.pid = std::min(g.pid, p.pid);
        g.accessible = g.accessible || p.accessible;
        g.instances += 1;
    }
    return out;
}

std::string formatBytes(double bytes) {
    static const char* const kUnits[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double v = std::max(0.0, bytes);
    int u = 0;
    while (v >= 1024.0 && u < 5) {
        v /= 1024.0;
        ++u;
    }
    char buf[32];
    if (u == 0)
        std::snprintf(buf, sizeof buf, "%.0f B", v);
    else
        std::snprintf(buf, sizeof buf, v < 100.0 ? "%.1f %s" : "%.0f %s", v, kUnits[u]);
    return buf;
}

std::string formatRate(double bytesPerSecond) { return formatBytes(bytesPerSecond) + "/s"; }

std::string formatUptime(std::uint64_t ms) {
    std::uint64_t s = ms / 1000;
    unsigned d = static_cast<unsigned>(s / 86400);
    unsigned h = static_cast<unsigned>(s % 86400 / 3600);
    unsigned m = static_cast<unsigned>(s % 3600 / 60);
    unsigned sec = static_cast<unsigned>(s % 60);
    char buf[32];
    if (d > 0)
        std::snprintf(buf, sizeof buf, "%ud %02u:%02u:%02u", d, h, m, sec);
    else
        std::snprintf(buf, sizeof buf, "%02u:%02u:%02u", h, m, sec);
    return buf;
}

}  // namespace sys
