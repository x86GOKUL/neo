// GGUF header reading and the "will it fit?" estimate. Only the metadata at
// the start of a model file is needed, so a remote file's first few MB (one
// HTTP range request) is enough to judge it before downloading.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gguf {

struct Info {
    std::string arch, name;
    int layers = 0;
    int trainedContext = 0;
    int embd = 0, heads = 0;
    double kvHeadsTotal = 0;  // KV heads summed over all layers (per-layer arrays allowed)
    int headDimK = 0, headDimV = 0;
    int experts = 0;
    std::uint64_t vocab = 0;
    // From the tensor table (when the header was read that far): exact sizes.
    bool tensors = false;
    double layerBytes = 0;    // all repeating layers ("blk.N."), summed
    double expertBytes = 0;   // of which MoE expert weights ("_exps")
    double outputBytes = 0;   // output head + final norm (on the GPU with all layers)
    double inputBytes = 0;    // token embedding: llama.cpp keeps it in system RAM
    bool tiedOutput = false;  // no separate output head: the embedding is copied to the GPU
    int layersListed = 0;     // layers with tensors in this file (fewer than layers in a split model's part)
    bool ok = false;
};

enum class Parse { Ok, NeedMore, Invalid };
// Parses as much of the header as `size` bytes allow. NeedMore: give it more bytes.
// Ok once the model's shape is known; `tensors` is set if the tensor table fitted too.
Parse parse(const std::uint8_t* data, std::size_t size, Info& out);
bool readFile(const std::wstring& path, Info& out);  // reads only the header part

// KV cache bytes per token of context (f16 cache).
double kvBytesPerToken(const Info& m);

struct Fit {
    enum Verdict { Fits, Tight, Partial, CpuOnly, TooBig } verdict = TooBig;  // Partial: see gpuLayers / expertsOnCpu
    double gpuBytes = 0;     // VRAM needed at the chosen settings
    double kvBytes = 0;      // of which KV cache (on the GPU)
    double overheadBytes = 0; // of which working buffers and runtime
    int gpuLayers = 0;       // layers that fit on the GPU at this context (== layers when it all fits)
    bool expertsOnCpu = false; // MoE: experts in system RAM, the rest on the GPU (--cpu-moe)
    int maxContext = 0;      // longest context that fits fully on the GPU (0 = none)
};
// weightBytes: total model file size; freeVram/freeRam: what's available now.
Fit estimate(const Info& m, double weightBytes, int context, double freeVram, double freeRam);
// VRAM at given settings (gpuLayers >= layers: all on the GPU).
double gpuBytesFor(const Info& m, double weightBytes, int context, int gpuLayers, bool expertsOnCpu);
const char* verdictText(Fit::Verdict v);

// "Q4_K_M", "IQ3_XS", "BF16"... from a file name, or "" if none recognised.
std::string quantOf(const std::string& fileName);

}  // namespace gguf
