// NVIDIA GPU readings through NVML (nvml.dll ships with the NVIDIA driver),
// loaded at runtime so the app still runs on machines without it. Reading
// NVML can wake a sleeping laptop GPU, so the app only polls while a model
// is loaded on it.
#pragma once

#include <cstdint>
#include <string>

namespace nvgpu {

struct Reading {
    bool ok = false;
    std::string name;
    float tempC = 0.0f;
    float powerW = 0.0f;
    float clockMhz = 0.0f;
    float load = 0.0f;  // percent
    std::uint64_t memUsed = 0, memTotal = 0;
};

bool available();  // NVML loaded and at least one NVIDIA GPU found
// CUDA version the NVIDIA driver supports, e.g. 13050 for 13.5 (0 if no NVIDIA driver).
int cudaDriverVersion();
Reading read(int index = 0);
void shutdown();

}  // namespace nvgpu
