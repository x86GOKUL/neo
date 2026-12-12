// BRUTE//SYS system sampler: CPU, GPU, memory, disk, network and processes,
// read from Windows APIs on a background thread. No UI code in here.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sys {

constexpr int kHistory = 120;  // samples kept for the history charts

// Ring buffer of the last kHistory values.
struct History {
    float v[kHistory] = {};
    int head = 0;   // next write position
    int count = 0;  // valid values (up to kHistory)
    void push(float x);
    float at(int i) const;  // 0 = oldest valid value
    float last() const;
    float max() const;
};

struct ProcessInfo {
    std::uint32_t pid = 0;
    std::uint32_t parent = 0;
    std::string name;
    float cpu = 0.0f;           // percent of the whole machine (0..100)
    std::uint64_t memory = 0;   // working set, bytes
    std::uint32_t threads = 0;
    double io = 0.0;            // file + device I/O (disk, network, pipes), bytes/s
    float gpu = 0.0f;           // percent, busiest GPU engine type it uses
    bool accessible = false;    // false if Windows refused to let us read cpu/memory
    int instances = 1;          // > 1 after groupByName()
};

struct DriveInfo {
    std::string root;   // "C:\"
    std::string label;  // volume label, may be empty
    std::string fs;     // "NTFS"
    std::uint64_t total = 0;
    std::uint64_t free = 0;
    bool removable = false;
};

struct GpuInfo {
    std::string name;
    // As in PDH instance names, upper-case. The same GPU can appear under
    // several LUIDs (one per display path), so this is a list.
    std::vector<std::string> luids;
    std::uint64_t memTotal = 0; // dedicated video memory
};

// Things that don't change while the program runs.
struct StaticInfo {
    std::string cpuName;
    std::string osName;
    int logicalCpus = 0;
    int physicalCores = 0;
    std::uint64_t memTotal = 0;
    std::vector<GpuInfo> gpus;  // hardware adapters, most dedicated memory first
};

struct GpuSample {
    float usage = 0.0f;  // percent, busiest engine type
    std::uint64_t memUsed = 0;
    History hist;        // usage history
};

struct Snapshot {
    std::uint64_t sequence = 0;  // increases with every sample
    int intervalMs = 1000;

    float cpu = 0.0f;  // percent
    std::vector<float> cores;

    std::uint64_t memTotal = 0, memUsed = 0;
    std::uint64_t commitUsed = 0, commitLimit = 0, cached = 0;

    // The busiest GPU (laptops often have an idle discrete GPU and a busy
    // integrated one). Usage = busiest engine type, like Task Manager.
    bool gpuAvailable = false;
    int gpuIndex = -1;  // into StaticInfo::gpus, -1 = unknown
    float gpu = 0.0f;   // percent
    std::uint64_t gpuMemUsed = 0;
    std::vector<GpuSample> gpus;  // every GPU, same order as StaticInfo::gpus

    bool diskAvailable = false;
    double diskRead = 0.0, diskWrite = 0.0;  // bytes per second, all physical disks
    float diskBusy = 0.0f;                   // percent of time the disks were busy

    double netDown = 0.0, netUp = 0.0;  // bytes per second, all hardware adapters
    std::string netAdapter;             // the busiest adapter's name

    std::vector<DriveInfo> drives;
    std::vector<ProcessInfo> processes;
    std::uint32_t processCount = 0, threadCount = 0, handleCount = 0;
    std::uint64_t uptimeMs = 0;

    bool hasBattery = false;
    int batteryPercent = -1;
    bool charging = false;          // plugged in
    bool hasBatteryRate = false;
    float batteryWatts = 0.0f;      // > 0 charging, < 0 discharging

    // Hottest ACPI thermal zone. Windows gives no CPU die temperature without
    // a kernel driver, so this is the motherboard's own sensor reading.
    bool hasTemperature = false;
    float temperatureC = 0.0f;

    // Everything else the SENSORS panel shows (no admin rights needed).
    struct Reading {
        std::string name;
        float value = 0.0f;
    };
    std::vector<Reading> thermalZones;  // every valid ACPI thermal zone, Celsius
    struct DriveTemp {
        std::string model;
        std::vector<float> temps;  // Celsius; first is the drive's main (composite) sensor
        float warning = 0.0f, critical = 0.0f;
    };
    std::vector<DriveTemp> driveTemps;  // SSDs/disks that report a temperature
    float cpuMhz = 0.0f;                // effective clock right now (0 = unknown)
    float cpuBaseMhz = 0.0f;
    std::string batteryName;
    float batteryDesignWh = 0.0f, batteryFullWh = 0.0f, batteryNowWh = 0.0f, batteryVolts = 0.0f;
    int batteryCycles = 0;          // 0 = not reported
    int batteryMinutesLeft = -1;    // on battery, at the current drain; -1 = unknown

    History cpuHist, memHist, gpuHist, diskReadHist, diskWriteHist, netDownHist, netUpHist;
};

class Sampler {
public:
    Sampler();
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    const StaticInfo& info() const;

    // Takes one sample now (blocking). Rates and CPU usage need two samples.
    void sample();

    // Copies the latest snapshot into `out` if it is newer than out.sequence.
    bool latest(Snapshot& out) const;

    // Background sampling.
    void start(int intervalMs);
    void stop();
    void setInterval(int intervalMs);
    int interval() const;
    void setPaused(bool paused);
    bool paused() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class EndResult { Ok, Refused, AccessDenied, NotFound, Failed };

// Ends a process. Refuses this process, the System process and processes
// Windows needs to keep running (ending those would crash or log out).
EndResult endProcess(std::uint32_t pid);
bool isCriticalProcess(std::uint32_t pid, const std::string& name);
const char* endResultText(EndResult r);  // for any EndResult-returning action

// Process tools for the right-click menu.
std::string processPath(std::uint32_t pid);  // full .exe path, "" if Windows won't say

enum class Priority { Idle, BelowNormal, Normal, AboveNormal, High, Realtime, Unknown };
const char* priorityName(Priority p);
Priority getPriority(std::uint32_t pid);
// Refuses Realtime (it can starve the whole system) and critical processes.
EndResult setPriority(std::uint32_t pid, Priority p);

// Opens Explorer with the file selected.
bool openFileLocation(const std::string& path);

// Merges processes with the same name (case-insensitive): cpu, memory and
// threads are summed, pid is the lowest one, instances counts them.
std::vector<ProcessInfo> groupByName(const std::vector<ProcessInfo>& list);

std::string formatBytes(double bytes);         // "512 B", "1.5 KB", "15.2 GB", "476 GB"
std::string formatRate(double bytesPerSecond); // formatBytes + "/s"
std::string formatUptime(std::uint64_t ms);    // "04:05:06" or "3d 04:05:06"

}  // namespace sys
