#include "nvgpu.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nvgpu {
namespace {

// The few NVML types and entry points used (from nvml.h).
using Device = void*;
struct Utilization { unsigned gpu, memory; };
struct Memory { unsigned long long total, free, used; };
using InitFn = int (*)();
using HandleFn = int (*)(unsigned, Device*);
using NameFn = int (*)(Device, char*, unsigned);
using TempFn = int (*)(Device, int, unsigned*);
using UIntFn = int (*)(Device, unsigned*);
using UtilFn = int (*)(Device, Utilization*);
using MemFn = int (*)(Device, Memory*);
using ClockFn = int (*)(Device, int, unsigned*);

struct Nvml {
    HMODULE dll = nullptr;
    bool tried = false, ready = false;
    InitFn shutdown = nullptr;
    HandleFn handle = nullptr;
    NameFn name = nullptr;
    TempFn temp = nullptr;
    UIntFn power = nullptr;
    UtilFn util = nullptr;
    MemFn mem = nullptr;
    ClockFn clock = nullptr;
} g;

template <class F>
F sym(const char* name) {
    return reinterpret_cast<F>(reinterpret_cast<void*>(::GetProcAddress(g.dll, name)));
}

bool load() {
    if (g.tried) return g.ready;
    g.tried = true;
    g.dll = ::LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!g.dll) g.dll = ::LoadLibraryW(L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
    if (!g.dll) return false;
    auto init = sym<InitFn>("nvmlInit_v2");
    g.shutdown = sym<InitFn>("nvmlShutdown");
    g.handle = sym<HandleFn>("nvmlDeviceGetHandleByIndex_v2");
    g.name = sym<NameFn>("nvmlDeviceGetName");
    g.temp = sym<TempFn>("nvmlDeviceGetTemperature");
    g.power = sym<UIntFn>("nvmlDeviceGetPowerUsage");
    g.util = sym<UtilFn>("nvmlDeviceGetUtilizationRates");
    g.mem = sym<MemFn>("nvmlDeviceGetMemoryInfo");
    g.clock = sym<ClockFn>("nvmlDeviceGetClockInfo");
    g.ready = init && g.handle && init() == 0;
    return g.ready;
}

}  // namespace

bool available() {
    Device d = nullptr;
    return load() && g.handle(0, &d) == 0;
}

int cudaDriverVersion() {
    using CudaFn = int (*)(int*);
    int v = 0;
    auto fn = load() ? sym<CudaFn>("nvmlSystemGetCudaDriverVersion") : nullptr;
    return fn && fn(&v) == 0 ? v : 0;
}

Reading read(int index) {
    Reading r;
    Device d = nullptr;
    if (!load() || g.handle(static_cast<unsigned>(index), &d) != 0) return r;
    r.ok = true;
    char name[96] = {};
    if (g.name && g.name(d, name, sizeof name) == 0) r.name = name;
    unsigned v = 0;
    if (g.temp && g.temp(d, 0 /* NVML_TEMPERATURE_GPU */, &v) == 0) r.tempC = static_cast<float>(v);
    if (g.power && g.power(d, &v) == 0) r.powerW = v / 1000.0f;
    if (g.clock && g.clock(d, 0 /* NVML_CLOCK_GRAPHICS */, &v) == 0) r.clockMhz = static_cast<float>(v);
    Utilization u{};
    if (g.util && g.util(d, &u) == 0) r.load = static_cast<float>(u.gpu);
    Memory m{};
    if (g.mem && g.mem(d, &m) == 0) {
        r.memUsed = m.used;
        r.memTotal = m.total;
    }
    return r;
}

void shutdown() {
    if (g.ready && g.shutdown) g.shutdown();
    if (g.dll) ::FreeLibrary(g.dll);
    g = Nvml{};
}

}  // namespace nvgpu
