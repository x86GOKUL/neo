#include "gguf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gguf {
namespace {

enum Type { U8, I8, U16, I16, U32, I32, F32, Bool, Str, Arr, U64, I64, F64 };

std::size_t scalarSize(std::uint32_t t) {
    switch (t) {
    case U8: case I8: case Bool: return 1;
    case U16: case I16: return 2;
    case U32: case I32: case F32: return 4;
    case U64: case I64: case F64: return 8;
    default: return 0;
    }
}

struct Reader {
    const std::uint8_t* p;
    std::size_t size, pos = 0;
    bool short_ = false;  // ran out of bytes
    bool need(std::size_t n) {
        if (pos + n > size) short_ = true;
        return !short_;
    }
    template <class T>
    T get() {
        T v{};
        if (need(sizeof v)) std::memcpy(&v, p + pos, sizeof v);
        pos += sizeof v;
        return v;
    }
    std::string str() {
        std::uint64_t n = get<std::uint64_t>();
        if (short_ || n > (1u << 24) || !need(static_cast<std::size_t>(n))) return {};
        std::string s(reinterpret_cast<const char*>(p + pos), static_cast<std::size_t>(n));
        pos += static_cast<std::size_t>(n);
        return s;
    }
    double number(std::uint32_t t) {
        switch (t) {
        case U8: return get<std::uint8_t>();
        case I8: return get<std::int8_t>();
        case U16: return get<std::uint16_t>();
        case I16: return get<std::int16_t>();
        case U32: return get<std::uint32_t>();
        case I32: return get<std::int32_t>();
        case F32: return get<float>();
        case Bool: return get<std::uint8_t>();
        case U64: return static_cast<double>(get<std::uint64_t>());
        case I64: return static_cast<double>(get<std::int64_t>());
        case F64: return get<double>();
        default: return 0;
        }
    }
    void skip(std::uint32_t t) {
        if (t == Str) {
            str();
        } else if (t == Arr) {
            std::uint32_t et = get<std::uint32_t>();
            std::uint64_t n = get<std::uint64_t>();
            if (std::size_t es = scalarSize(et)) {
                pos += static_cast<std::size_t>(n) * es;
                if (pos > size) short_ = true;
            } else {
                for (std::uint64_t i = 0; i < n && !short_; ++i) skip(et);
            }
        } else {
            pos += scalarSize(t);
            if (pos > size) short_ = true;
        }
    }
};

// Bytes for n elements of a ggml tensor type, or -1 if the type is unknown.
double tensorBytes(std::uint32_t type, double n) {
    struct B { int block, bytes; };
    static const B kTypes[] = {
        {1, 4}, {1, 2}, {32, 18}, {32, 20}, {0, 0}, {0, 0}, {32, 22}, {32, 24}, {32, 34}, {32, 36},  // 0-9
        {256, 84}, {256, 110}, {256, 144}, {256, 176}, {256, 210}, {256, 292},                         // 10-15 K-quants
        {256, 66}, {256, 74}, {256, 98}, {256, 50}, {32, 18}, {256, 110}, {256, 82}, {256, 136},       // 16-23 IQ
        {1, 1}, {1, 2}, {1, 4}, {1, 8}, {1, 8}, {256, 56}, {1, 2},                                     // 24-30
        {0, 0}, {0, 0}, {0, 0}, {256, 54}, {256, 66}, {0, 0}, {0, 0}, {0, 0}, {32, 17}};               // 31-39
    if (type >= sizeof kTypes / sizeof kTypes[0] || kTypes[type].block == 0) return -1;
    return n / kTypes[type].block * kTypes[type].bytes;
}

bool endsWith(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

}  // namespace

Parse parse(const std::uint8_t* data, std::size_t size, Info& out) {
    out = Info{};
    Reader r{data, size};
    if (size < 24) return Parse::NeedMore;
    if (std::memcmp(data, "GGUF", 4) != 0) return Parse::Invalid;
    r.pos = 4;
    std::uint32_t version = r.get<std::uint32_t>();
    if (version < 2 || version > 3) return Parse::Invalid;
    std::uint64_t tensorCount = r.get<std::uint64_t>();
    std::uint64_t kvCount = r.get<std::uint64_t>();
    int kvHeadsScalar = -1;
    auto haveCore = [&] { return !out.arch.empty() && out.layers > 0 && out.embd > 0 && out.heads > 0; };
    for (std::uint64_t i = 0; i < kvCount; ++i) {
        std::string key = r.str();
        std::uint32_t t = r.get<std::uint32_t>();
        if (r.short_) break;
        // Keys of interest end with these names after "<arch>."
        bool archKey = !out.arch.empty() && key.compare(0, out.arch.size() + 1, out.arch + ".") == 0;
        if (key == "general.architecture" && t == Str) {
            out.arch = r.str();
        } else if (key == "general.name" && t == Str) {
            out.name = r.str();
        } else if (archKey && t != Arr && t != Str) {
            double v = r.number(t);
            if (endsWith(key, ".block_count")) out.layers = static_cast<int>(v);
            else if (endsWith(key, ".context_length")) out.trainedContext = static_cast<int>(v);
            else if (endsWith(key, ".embedding_length")) out.embd = static_cast<int>(v);
            else if (endsWith(key, ".attention.head_count")) out.heads = static_cast<int>(v);
            else if (endsWith(key, ".attention.head_count_kv")) kvHeadsScalar = static_cast<int>(v);
            else if (endsWith(key, ".attention.key_length")) out.headDimK = static_cast<int>(v);
            else if (endsWith(key, ".attention.value_length")) out.headDimV = static_cast<int>(v);
            else if (endsWith(key, ".expert_count")) out.experts = static_cast<int>(v);
        } else if (archKey && t == Arr && endsWith(key, ".attention.head_count_kv")) {
            std::uint32_t et = r.get<std::uint32_t>();
            std::uint64_t n = r.get<std::uint64_t>();
            double sum = 0;
            for (std::uint64_t k = 0; k < n && !r.short_; ++k) sum += r.number(et);
            out.kvHeadsTotal = sum;
            kvHeadsScalar = -2;  // per-layer values given
        } else if (key == "tokenizer.ggml.tokens" && t == Arr) {
            r.get<std::uint32_t>();
            out.vocab = r.get<std::uint64_t>();
            r.pos -= 12;
            r.skip(t);
        } else {
            r.skip(t);
        }
        if (r.short_) break;
    }
    if (!haveCore()) return r.short_ ? Parse::NeedMore : Parse::Invalid;
    // The tensor table: name, dims, type, offset for each tensor.
    if (!r.short_) {
        bool known = true, hasOutput = false;
        double layers = 0, experts = 0, output = 0, input = 0;
        std::vector<bool> seen;  // which blk.N appear
        for (std::uint64_t i = 0; i < tensorCount && !r.short_; ++i) {
            std::string name = r.str();
            std::uint32_t dims = r.get<std::uint32_t>();
            double n = 1;
            for (std::uint32_t d = 0; d < dims && d < 8; ++d) n *= static_cast<double>(r.get<std::uint64_t>());
            std::uint32_t type = r.get<std::uint32_t>();
            r.get<std::uint64_t>();  // offset
            if (r.short_ || dims > 8) break;
            double bytes = tensorBytes(type, n);
            if (bytes < 0) known = false;
            if (name.compare(0, 4, "blk.") == 0) {
                layers += bytes;
                long idx = std::strtol(name.c_str() + 4, nullptr, 10);
                if (idx >= 0 && idx < 4096) {
                    if (seen.size() <= static_cast<size_t>(idx)) seen.resize(static_cast<size_t>(idx) + 1);
                    seen[static_cast<size_t>(idx)] = true;
                }
                if (name.find("_exps") != std::string::npos) experts += bytes;
            } else if (name.compare(0, 6, "output") == 0) {
                output += bytes;
                hasOutput = hasOutput || name == "output.weight";
            } else if (name.compare(0, 9, "token_emb") == 0) {
                input += bytes;
            } else {
                output += bytes;  // other small tensors (norms, rope factors) sit with the output
            }
        }
        if (!r.short_ && known && layers > 0) {
            out.tensors = true;
            out.layerBytes = layers;
            out.expertBytes = experts;
            out.outputBytes = output;
            out.inputBytes = input;
            out.tiedOutput = !hasOutput;
            out.layersListed = static_cast<int>(std::count(seen.begin(), seen.end(), true));
        }
    }
    if (kvHeadsScalar >= 0) out.kvHeadsTotal = static_cast<double>(kvHeadsScalar) * out.layers;
    else if (kvHeadsScalar == -1) out.kvHeadsTotal = static_cast<double>(out.heads) * out.layers;  // no GQA
    if (out.headDimK <= 0) out.headDimK = out.embd / out.heads;
    if (out.headDimV <= 0) out.headDimV = out.headDimK;
    out.ok = true;
    return Parse::Ok;
}

bool readFile(const std::wstring& path, Info& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::vector<std::uint8_t> buf;
    Parse res = Parse::NeedMore;
    for (std::size_t want = 1u << 20; want <= (64u << 20) && res == Parse::NeedMore; want *= 4) {
        std::size_t have = buf.size();
        buf.resize(want);
        std::size_t got = std::fread(buf.data() + have, 1, want - have, f);
        buf.resize(have + got);
        res = parse(buf.data(), buf.size(), out);
        if (res == Parse::Ok && !out.tensors) res = Parse::NeedMore;  // read on, for the tensor table
        if (got < want - have) break;  // end of file
    }
    std::fclose(f);
    return out.ok;
}

double kvBytesPerToken(const Info& m) {
    return m.kvHeadsTotal * (m.headDimK + m.headDimV) * 2.0;  // f16 keys + values
}

namespace {
// Where the bytes of a model go, at one context length.
struct Parts {
    double layers = 0, output = 0, input = 0, experts = 0;  // weights
    double kv = 0, ovFixed = 0, ovFull = 0, ovPart = 0;
};
Parts partsOf(const Info& m, double weightBytes, int context) {
    const double MiB = 1024.0 * 1024.0;
    Parts p;
    // Weights: exact from the tensor table; without it, assume all of the file goes to the GPU.
    p.layers = weightBytes;
    if (m.tensors) {
        // The table may describe another file than the one judged: the first part of
        // a split model (only some layers listed), or another quantization of the
        // same model (one header judges a whole repo). Fill in the missing layers
        // from the average, then scale everything to this file's size.
        double fill = m.layersListed > 0 && m.layersListed < m.layers ? static_cast<double>(m.layers) / m.layersListed : 1.0;
        double layers = m.layerBytes * fill, experts = m.expertBytes * fill;
        double onDisk = layers + m.outputBytes + m.inputBytes;
        double r = weightBytes > 0 && onDisk > 0 ? weightBytes / onDisk : 1.0;
        if (std::fabs(r - 1.0) < 0.03) r = 1.0;  // this very file: metadata makes up the rest
        p.layers = layers * r;
        p.experts = experts * r;
        p.output = (m.outputBytes + (m.tiedOutput ? m.inputBytes : 0)) * r;  // tied: the embedding is copied up
        p.input = m.inputBytes * r;                                        // stays in system RAM
    }
    // Runtime and working buffers, measured with llama.cpp b13171 (CUDA, RTX 4060):
    // all on the GPU, about 90 MiB + 56 KiB per embedding dim + 1 KiB per context token.
    // With the output head left in system RAM (partial offload) the compute
    // buffer grows by about 100 MiB + 36 KiB per dim. Within 1% on Qwen2.5 0.5B/1.5B.
    p.kv = kvBytesPerToken(m) * context;
    p.ovFixed = 90 * MiB + m.embd * 57344.0;
    p.ovFull = p.ovFixed + context * 1024.0;
    p.ovPart = p.ovFull + 101 * MiB + m.embd * 36864.0;
    return p;
}
}  // namespace

double gpuBytesFor(const Info& m, double weightBytes, int context, int gpuLayers, bool expertsOnCpu) {
    if (!m.ok || m.layers <= 0) return 0;
    Parts p = partsOf(m, weightBytes, context);
    if (gpuLayers >= m.layers) {
        if (expertsOnCpu && p.experts > 0) return p.layers - p.experts + p.output + p.kv + p.ovPart;
        return p.layers + p.output + p.kv + p.ovFull;
    }
    return gpuLayers * (p.layers + p.kv) / m.layers + p.ovPart;
}

Fit estimate(const Info& m, double weightBytes, int context, double freeVram, double freeRam) {
    Fit f;
    if (!m.ok || m.layers <= 0) return f;
    const double safety = 256 * 1024.0 * 1024.0;  // keep some VRAM for the desktop and other apps
    Parts p = partsOf(m, weightBytes, context);
    double kvTok = kvBytesPerToken(m);
    f.kvBytes = p.kv;
    f.overheadBytes = p.ovFull;
    f.gpuBytes = gpuBytesFor(m, weightBytes, context, m.layers, false);
    double perLayer = (p.layers + p.kv) / m.layers;
    f.maxContext = kvTok > 0 ? static_cast<int>(std::max(0.0, (freeVram - safety - p.ovFixed - p.layers - p.output) / (kvTok + 1024.0))) : 0;
    if (m.trainedContext > 0) f.maxContext = std::min(f.maxContext, m.trainedContext);
    f.maxContext = f.maxContext / 1024 * 1024;
    f.gpuLayers = m.layers;
    if (f.gpuBytes + safety <= freeVram) {
        f.verdict = Fit::Fits;
        return f;
    }
    if (f.gpuBytes <= freeVram) {
        f.verdict = Fit::Tight;
        return f;
    }
    // MoE: experts in system RAM and everything else on the GPU. Usually much
    // faster than splitting whole layers, since only a few experts run per token.
    if (p.experts > 0) {
        double gpu = gpuBytesFor(m, weightBytes, context, m.layers, true);
        if (gpu + safety <= freeVram && p.experts + p.input + safety <= freeRam) {
            f.verdict = Fit::Partial;
            f.expertsOnCpu = true;
            f.gpuBytes = gpu;
            f.overheadBytes = p.ovPart;
            return f;
        }
    }
    f.gpuLayers = perLayer > 0 ? std::clamp(static_cast<int>((freeVram - safety - p.ovPart) / perLayer), 0, m.layers - 1) : 0;
    double cpuPart = p.input + p.output + (m.layers - f.gpuLayers) * perLayer;  // what stays in system RAM
    if (cpuPart + safety > freeRam) f.verdict = Fit::TooBig;
    else f.verdict = f.gpuLayers > 0 ? Fit::Partial : Fit::CpuOnly;
    f.gpuBytes = gpuBytesFor(m, weightBytes, context, f.gpuLayers, false);
    f.overheadBytes = p.ovPart;
    return f;
}
const char* verdictText(Fit::Verdict v) {
    switch (v) {
    case Fit::Fits: return "FITS";
    case Fit::Tight: return "TIGHT";
    case Fit::Partial: return "PARTIAL";
    case Fit::CpuOnly: return "CPU ONLY";
    case Fit::TooBig: break;
    }
    return "TOO BIG";
}

std::string quantOf(const std::string& fileName) {
    static const char* const kQuants[] = {
        "IQ2_XXS", "IQ3_XXS", "Q2_K_XL", "Q3_K_XL", "Q4_K_XL", "Q5_K_XL", "Q6_K_XL", "Q8_K_XL", "IQ1_S", "IQ1_M", "IQ2_XS", "IQ2_S", "IQ2_M", "IQ3_XS",
        "IQ3_S", "IQ3_M", "IQ4_XS", "IQ4_NL", "Q2_K_L", "Q3_K_L", "Q3_K_M", "Q3_K_S", "Q4_K_L", "Q4_K_M",
        "Q4_K_S", "Q5_K_L", "Q5_K_M", "Q5_K_S", "Q6_K_L", "MXFP4", "Q2_K", "Q6_K", "Q4_0", "Q4_1", "Q5_0",
        "Q5_1", "Q8_0", "BF16", "F16", "F32"};
    std::string up = fileName;
    for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const char* q : kQuants) {
        size_t at = up.find(q);
        // Must not be the middle of a longer token (e.g. "F16" inside "BF16").
        while (at != std::string::npos) {
            bool leftOk = at == 0 || !std::isalnum(static_cast<unsigned char>(up[at - 1]));
            size_t end = at + std::strlen(q);
            bool rightOk = end >= up.size() || !std::isalnum(static_cast<unsigned char>(up[end])) || up[end] == '_';
            if (leftOk && rightOk && (end >= up.size() || up[end] != '_')) return q;
            at = up.find(q, at + 1);
        }
    }
    return {};
}

}  // namespace gguf
