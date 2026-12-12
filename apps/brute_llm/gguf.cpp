#include "gguf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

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
    r.get<std::uint64_t>();  // tensor count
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
            if (haveCore()) break;  // the rest is tokenizer data we don't need
            r.pos -= 12;
            r.skip(t);
        } else {
            r.skip(t);
        }
        if (r.short_) break;
    }
    if (!haveCore()) return r.short_ ? Parse::NeedMore : Parse::Invalid;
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
        if (got < want - have) break;  // end of file
    }
    std::fclose(f);
    return res == Parse::Ok;
}

double kvBytesPerToken(const Info& m) {
    return m.kvHeadsTotal * (m.headDimK + m.headDimV) * 2.0;  // f16 keys + values
}

Fit estimate(const Info& m, double weightBytes, int context, double freeVram, double freeRam) {
    Fit f;
    if (!m.ok || m.layers <= 0) return f;
    const double MiB = 1024.0 * 1024.0;
    double kvTok = kvBytesPerToken(m);
    // Working buffers and runtime: a fixed part plus a part that grows with the
    // model's width and vocabulary. Calibrated to stay a little above measured use.
    double overhead = 150 * MiB + static_cast<double>(m.vocab) * 512.0 + m.embd * 2048.0;
    f.overheadBytes = overhead;
    double safety = 256 * MiB;  // keep some VRAM for the desktop and other apps
    f.kvBytes = kvTok * context;
    f.gpuBytes = weightBytes + f.kvBytes + overhead;
    double room = freeVram - overhead;
    double perLayer = (weightBytes + f.kvBytes) / m.layers;
    f.maxContext = kvTok > 0 ? static_cast<int>(std::max(0.0, (freeVram - safety - overhead - weightBytes) / kvTok)) : 0;
    if (m.trainedContext > 0) f.maxContext = std::min(f.maxContext, m.trainedContext);
    f.maxContext = f.maxContext / 1024 * 1024;
    if (f.gpuBytes + safety <= freeVram) {
        f.verdict = Fit::Fits;
        f.gpuLayers = m.layers;
    } else if (f.gpuBytes <= freeVram) {
        f.verdict = Fit::Tight;
        f.gpuLayers = m.layers;
    } else {
        f.gpuLayers = perLayer > 0 ? std::clamp(static_cast<int>((room - safety) / perLayer), 0, m.layers - 1) : 0;
        double cpuPart = (weightBytes + f.kvBytes) - f.gpuLayers * perLayer;  // what stays in system RAM
        if (cpuPart + safety > freeRam) f.verdict = Fit::TooBig;
        else if (f.gpuLayers > 0) f.verdict = Fit::Partial;
        else f.verdict = weightBytes + f.kvBytes + safety <= freeRam ? Fit::CpuOnly : Fit::TooBig;
        f.gpuBytes = f.gpuLayers * perLayer + overhead;
    }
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
        "IQ2_XXS", "IQ3_XXS", "Q3_K_XL", "Q4_K_XL", "IQ1_S", "IQ1_M", "IQ2_XS", "IQ2_S", "IQ2_M", "IQ3_XS",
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
