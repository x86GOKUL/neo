// Tests for BRUTE//LLM's protocol helpers (no server or model needed).
#include <cmath>
#include <cstdio>
#include <string>

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "chats.h"
#include "engine.h"
#include "gguf.h"
#include "hf.h"
#include "runtime.h"

static int g_checks = 0, g_failed = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        ++g_checks;                                                    \
        if (!(cond)) {                                                 \
            ++g_failed;                                                \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                              \
    } while (0)

// A minimal GGUF header: magic, version, counts, then key/values.
struct GgufBuilder {
    std::vector<std::uint8_t> b;
    template <class T> void put(T v) { const auto* p = reinterpret_cast<const std::uint8_t*>(&v); b.insert(b.end(), p, p + sizeof v); }
    void str(const std::string& s) { put<std::uint64_t>(s.size()); b.insert(b.end(), s.begin(), s.end()); }
    void kvStr(const std::string& k, const std::string& v) { str(k); put<std::uint32_t>(8); str(v); }
    void kvU32(const std::string& k, std::uint32_t v) { str(k); put<std::uint32_t>(4); put(v); }
};

static void testGgufAndFit() {
    GgufBuilder g;
    g.b = {'G', 'G', 'U', 'F'};
    g.put<std::uint32_t>(3);
    g.put<std::uint64_t>(0);
    g.put<std::uint64_t>(7);
    g.kvStr("general.architecture", "llama");
    g.kvStr("general.name", "Test 8B");
    g.kvU32("llama.block_count", 32);
    g.kvU32("llama.context_length", 131072);
    g.kvU32("llama.embedding_length", 4096);
    g.kvU32("llama.attention.head_count", 32);
    g.kvU32("llama.attention.head_count_kv", 8);
    gguf::Info m;
    CHECK(gguf::parse(g.b.data(), g.b.size(), m) == gguf::Parse::Ok);
    CHECK(m.arch == "llama" && m.layers == 32 && m.headDimK == 128 && m.kvHeadsTotal == 256);
    CHECK(gguf::kvBytesPerToken(m) == 131072.0);  // 128 KB per token, as for Llama 3 8B
    CHECK(gguf::parse(g.b.data(), 40, m) == gguf::Parse::NeedMore);
    const char junk[] = "this is not a model file at all.....";
    CHECK(gguf::parse(reinterpret_cast<const std::uint8_t*>(junk), sizeof junk, m) == gguf::Parse::Invalid);

    // Fit: 4.9 GB 8B model on a GPU with 7.5 GB free and 12 GB of RAM.
    gguf::parse(g.b.data(), g.b.size(), m);
    const double GB = 1e9;
    gguf::Fit f4 = gguf::estimate(m, 4.9 * GB, 4096, 7.5 * GB, 12 * GB);
    CHECK(f4.verdict == gguf::Fit::Fits && f4.gpuLayers == 32);
    CHECK(f4.maxContext >= 8192 && f4.maxContext < 32768 && f4.maxContext % 1024 == 0);
    gguf::Fit f32 = gguf::estimate(m, 4.9 * GB, 32768, 7.5 * GB, 12 * GB);
    CHECK(f32.verdict == gguf::Fit::Partial && f32.gpuLayers > 0 && f32.gpuLayers < 32);
    CHECK(gguf::estimate(m, 4.9 * GB, 4096, 0.3 * GB, 12 * GB).verdict == gguf::Fit::CpuOnly);
    CHECK(gguf::estimate(m, 40 * GB, 4096, 7.5 * GB, 12 * GB).verdict == gguf::Fit::TooBig);

    // A MoE model too big for the GPU: experts go to system RAM, the rest fits.
    gguf::Info moe = m;
    moe.experts = 128;
    moe.tensors = true;
    moe.layerBytes = 16.5 * GB;
    moe.expertBytes = 15.5 * GB;
    moe.outputBytes = 0.3 * GB;
    moe.inputBytes = 0.3 * GB;
    gguf::Fit fm = gguf::estimate(moe, 17.3 * GB, 8192, 7.5 * GB, 24 * GB);
    CHECK(fm.verdict == gguf::Fit::Partial && fm.expertsOnCpu && fm.gpuBytes < 3 * GB);
    CHECK(!gguf::estimate(moe, 17.3 * GB, 8192, 7.5 * GB, 8 * GB).expertsOnCpu);  // not enough RAM for them

    // One header judges every file of a repo: the first part of a split model lists
    // half the layers, and other quantizations are bigger or smaller.
    gguf::Info half = moe;
    half.layers = 40;
    half.layersListed = 20;
    half.layerBytes = 8.25 * GB;
    half.expertBytes = 7.75 * GB;
    double whole = gguf::gpuBytesFor(moe, 17.3 * GB, 8192, 99, false);
    double fromHalf = gguf::gpuBytesFor(half, 17.3 * GB, 8192, 99, false);
    CHECK(std::fabs(fromHalf - whole) < 0.02 * whole);
    double bigger = gguf::gpuBytesFor(moe, 34.6 * GB, 8192, 99, false);  // a quant twice the size
    CHECK(bigger > 1.8 * whole);
    // A 35B MoE at 21 GB doesn't fit an 8 GB GPU whole.
    CHECK(gguf::estimate(half, 21 * GB, 8192, 7.5 * GB, 12 * GB).verdict != gguf::Fit::Fits);

    // Add-ons in a repo aren't models to run.
    CHECK(hf::isAddOn("MTP/dflash-Qwen4-35B-A3B-Q4_K_M.gguf") && hf::isAddOn("MTP/mtp-Qwen4-35B-A3B-BF16.gguf"));
    CHECK(hf::isAddOn("mmproj-F16.gguf") && hf::isAddOn("imatrix_unsloth.gguf") && hf::isAddOn("draft/model-Q8_0.gguf"));
    CHECK(!hf::isAddOn("UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00001-of-00002.gguf"));
    CHECK(!hf::isAddOn("Qwen3.6-35B-A3B-MTP-Q4_K_M.gguf"));  // a full model that carries MTP layers

    // The real downloaded test model, if present (calibration: 28 KB/token measured).
    gguf::Info q;
    if (gguf::readFile(L"D:\\Neo\\models\\qwen2.5-1.5b-instruct-q4_k_m.gguf", q)) {
        CHECK(q.arch == "qwen2" && q.layers == 28 && q.kvHeadsTotal == 56 && q.vocab > 100000);
        CHECK(gguf::kvBytesPerToken(q) == 28672.0);
        gguf::Fit fq = gguf::estimate(q, 1066.0 * 1024 * 1024, 4096, 7.8 * GB, 12 * GB);
        double mib = fq.gpuBytes / (1024.0 * 1024.0);
        std::printf("  qwen2.5 1.5B @4K: predicted %.0f MiB (measured 1221)\n", mib);
        std::printf("  tensors: layers %.1f MiB, output %.1f, input %.1f, tied %d\n", q.layerBytes / 1048576, q.outputBytes / 1048576,
                    q.inputBytes / 1048576, q.tiedOutput ? 1 : 0);
        CHECK(q.tensors && q.layerBytes > 0);
        double sum = q.layerBytes + q.outputBytes + q.inputBytes, file = 1066.0 * 1024 * 1024;
        CHECK(sum < file && sum > file * 0.9);  // the header and padding are the rest
    }
    gguf::Info q5;
    if (gguf::readFile(L"D:\\Neo\\models\\qwen2.5-0.5b-instruct-q4_k_m.gguf", q5)) {
        std::printf("  0.5B tensors: layers %.1f MiB, output %.1f, input %.1f, tied %d, vocab %llu, embd %d, kv %.0f B/tok\n", q5.layerBytes / 1048576, q5.outputBytes / 1048576,
                    q5.inputBytes / 1048576, q5.tiedOutput ? 1 : 0, static_cast<unsigned long long>(q5.vocab), q5.embd, gguf::kvBytesPerToken(q5));
        CHECK(q5.tensors && !q5.tiedOutput);
        // Measured with nvidia-smi (llama.cpp b13171): all on the GPU and partial offload.
        double f5 = 469.0 * 1048576, f15 = 1066.0 * 1048576;
        struct Point { const gguf::Info* m; double file; int ctx; double measured; };
        Point points[] = {{&q, f15, 4096, 1221}, {&q5, f5, 4096, 561}, {&q5, f5, 16384, 717}, {&q, f15, 16384, 1569}};
        for (const Point& p : points) {
            double mib = gguf::estimate(*p.m, p.file, p.ctx, 7.8 * GB, 12 * GB).gpuBytes / 1048576.0;
            std::printf("  predicted %.0f MiB, measured %.0f\n", mib, p.measured);
            CHECK(mib >= p.measured && mib < p.measured * 1.05);
        }
        // Just enough VRAM for 14 layers of the 1.5B (measured 759 MiB).
        gguf::Fit part = gguf::estimate(q, f15, 4096, (759 + 256 + 20) * 1048576.0, 12 * GB);
        std::printf("  partial: %d layers, predicted %.0f MiB (14 layers measured 759)\n", part.gpuLayers, part.gpuBytes / 1048576);
        CHECK(part.verdict == gguf::Fit::Partial && part.gpuLayers == 14);
        CHECK(part.gpuBytes / 1048576 >= 759 && part.gpuBytes / 1048576 < 759 * 1.05);
    }

    CHECK(gguf::quantOf("Llama-3.1-8B-Instruct-Q4_K_M.gguf") == "Q4_K_M");
    CHECK(gguf::quantOf("model-IQ3_XS.gguf") == "IQ3_XS");
    CHECK(gguf::quantOf("UD-Q2_K_XL/Qwen4-35B-A3B-UD-Q2_K_XL-00001-of-00002.gguf") == "Q2_K_XL");
    CHECK(gguf::quantOf("Qwen4-35B-A3B-UD-Q8_K_XL-00001-of-00002.gguf") == "Q8_K_XL");
    CHECK(gguf::quantOf("gemma-bf16.gguf") == "BF16");
    CHECK(gguf::quantOf("qwen2.5-1.5b-instruct-q8_0.gguf") == "Q8_0");
    int part = 0, count = 0;
    std::string base;
    CHECK(hf::splitPart("Q4_K_M/Big-Q4_K_M-00002-of-00003.gguf", part, count, base) && part == 2 && count == 3 &&
          base == "Q4_K_M/Big-Q4_K_M.gguf");
    CHECK(!hf::splitPart("best-of-breed.gguf", part, count, base));
    auto objs = hf::splitJsonArray("[{\"id\":\"a/b\",\"x\":{\"y\":1}},{\"id\":\"c/d \\\"}\"}]");
    CHECK(objs.size() == 2);
    CHECK(hf::urlEncode("qwen 2.5/x", true) == "qwen%202.5/x");
}

static void testTokenStore() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring file = std::wstring(tmp) + L"brute_llm_token_test.bin";
    const std::string fake = "hf_testOnlyNotARealToken123";
    CHECK(hf::saveToken(file, fake) && hf::loadToken(file) == fake);
    std::string raw;
    if (FILE* f = _wfopen(file.c_str(), L"rb")) {
        char buf[4096];
        raw.assign(buf, std::fread(buf, 1, sizeof buf, f));
        std::fclose(f);
    }
    CHECK(!raw.empty() && raw.find("hf_test") == std::string::npos);  // not stored in plain text
    CHECK(hf::saveToken(file, "") && hf::loadToken(file).empty());     // "" removes it
}

static void testRuntimePick() {
    const char* json = R"({"tag_name":"b9999","author":{"login":"x"},"assets":[
        {"name":"cudart-llama-bin-win-cuda-12.4-x64.zip","uploader":{"login":"a"},"size":373,"browser_download_url":"https://e/1"},
        {"name":"cudart-llama-bin-win-cuda-13.5-x64.zip","size":407,"browser_download_url":"https://e/2"},
        {"name":"llama-b9999-bin-win-cpu-x64.zip","size":20,"browser_download_url":"https://e/3"},
        {"name":"llama-b9999-bin-win-cuda-12.4-x64.zip","size":150,"browser_download_url":"https://e/4"},
        {"name":"llama-b9999-bin-win-cuda-13.5-x64.zip","size":225,"browser_download_url":"https://e/5"},
        {"name":"llama-b9999-bin-win-vulkan-x64.zip","size":30,"browser_download_url":"https://e/6"},
        {"name":"llama-b9999-bin-ubuntu-x64.tar.gz","size":10,"browser_download_url":"https://e/7"}],
        "reactions":{"total_count":3}})";
    std::string tag;
    std::vector<rt::Asset> assets;
    CHECK(rt::parseRelease(json, tag, assets) && tag == "b9999" && assets.size() == 7);
    rt::Flavor f = rt::Flavor::Cuda13;
    auto p = rt::pick(assets, f);
    CHECK(p.size() == 2 && p[0].name == "llama-b9999-bin-win-cuda-13.5-x64.zip" && p[1].size == 407);
    f = rt::Flavor::Cuda12;
    p = rt::pick(assets, f);
    CHECK(p.size() == 2 && p[1].name == "cudart-llama-bin-win-cuda-12.4-x64.zip");
    f = rt::Flavor::Vulkan;
    p = rt::pick(assets, f);
    CHECK(p.size() == 1 && p[0].url == "https://e/6");
    std::vector<rt::Asset> noCuda = {assets[2], assets[5]};
    f = rt::Flavor::Cuda13;
    p = rt::pick(noCuda, f);
    CHECK(f == rt::Flavor::Vulkan && p.size() == 1);  // falls back
    CHECK(rt::detect({"NVIDIA GeForce RTX 4060 Laptop GPU", "AMD Radeon 780M"}, 13050) == rt::Flavor::Cuda13);
    CHECK(rt::detect({"NVIDIA GeForce GTX 1060"}, 12020) == rt::Flavor::Vulkan);
    CHECK(rt::detect({"NVIDIA GeForce RTX 3060"}, 12080) == rt::Flavor::Cuda12);
    CHECK(rt::detect({"AMD Radeon RX 7800 XT"}, 0) == rt::Flavor::Vulkan);
    CHECK(rt::detect({"Microsoft Basic Render Driver"}, 0) == rt::Flavor::Cpu);
    // A release list whose newest entry has no builds (it happens).
    std::string list = std::string(R"([{"tag_name":"v1.1.1","assets":[{"name":"nightly-tag.txt","size":9,"browser_download_url":"https://e/n"}]},)") +
                       json + "]";
    f = rt::Flavor::Cuda13;
    std::vector<rt::Asset> out;
    CHECK(rt::pickRelease(list, f, tag, out) && tag == "b9999" && out.size() == 2 && f == rt::Flavor::Cuda13);
}

static void testNetwork() {  // only with BRUTE_LLM_NET=1
    {
        rt::Installer in;
        in.check(rt::Flavor::Cuda13);
        while (in.status().stage == rt::Installer::Stage::Checking) Sleep(100);
        rt::Installer::Status s = in.status();
        std::printf("  llama.cpp release %s, %s: ", s.tag.c_str(), rt::flavorName(s.flavor));
        for (const rt::Asset& a : s.assets) std::printf("%s (%.0f MB)  ", a.name.c_str(), a.size / 1e6);
        std::printf("%s\n", s.error.c_str());
        CHECK(s.stage == rt::Installer::Stage::Found && s.assets.size() == 2);
    }
    std::vector<hf::Repo> repos;
    std::string err;
    bool ok = hf::search("qwen2.5 1.5b instruct", repos, err);
    std::printf("  search: %s, %zu repos%s%s\n", ok ? "ok" : "FAILED", repos.size(), err.empty() ? "" : ", ", err.c_str());
    CHECK(ok && !repos.empty());
    std::vector<hf::ModelFile> files;
    ok = hf::listFiles("Qwen/Qwen2.5-1.5B-Instruct-GGUF", files, err);
    std::printf("  files: %zu%s%s\n", files.size(), err.empty() ? "" : ", ", err.c_str());
    CHECK(ok && !files.empty());
    std::vector<std::uint8_t> head;
    ok = hf::fetchHead("Qwen/Qwen2.5-1.5B-Instruct-GGUF", "qwen2.5-1.5b-instruct-q4_k_m.gguf", 4u << 20, head, err);
    gguf::Info m;
    gguf::Parse p = ok ? gguf::parse(head.data(), head.size(), m) : gguf::Parse::Invalid;
    std::printf("  header: %zu bytes, parse %d, layers %d%s%s\n", head.size(), static_cast<int>(p), m.layers,
                err.empty() ? "" : ", ", err.c_str());
    CHECK(p == gguf::Parse::Ok && m.layers == 28);
}

// Real download with a pause in the middle (BRUTE_LLM_DL=<folder>).
static void testDownload(const char* dir) {
    std::vector<hf::ModelFile> files;
    std::string err;
    const std::string repo = "Qwen/Qwen2.5-0.5B-Instruct-GGUF";
    CHECK(hf::listFiles(repo, files, err));
    const hf::ModelFile* file = nullptr;
    for (const hf::ModelFile& f : files)
        if (f.path == "qwen2.5-0.5b-instruct-q4_k_m.gguf") file = &f;
    CHECK(file != nullptr);
    if (!file) return;
    std::wstring wdir(dir, dir + std::strlen(dir));
    hf::Downloader dl;
    CHECK(dl.start(repo, *file, wdir));
    while (dl.active() && dl.progress().done < 120e6) Sleep(100);
    dl.pause();
    hf::Downloader::Progress p = dl.progress();
    std::printf("  paused at %.0f MB, %.1f MB/s (%s)\n", p.done / 1e6, p.bytesPerSec / 1e6, p.error.c_str());
    CHECK(p.error == "Paused" && p.done > 100e6);
    CHECK(dl.start(repo, *file, wdir));
    double resumedFrom = -1;
    while (dl.active()) {
        if (resumedFrom < 0 && dl.progress().done > 0) resumedFrom = dl.progress().done;
        Sleep(200);
    }
    p = dl.progress();
    std::printf("  resumed from %.0f MB, finished %d, %.0f / %.0f MB%s%s\n", resumedFrom / 1e6, p.finished, p.done / 1e6,
                p.total / 1e6, p.error.empty() ? "" : ", ", p.error.c_str());
    CHECK(p.finished && resumedFrom >= 100e6);
    gguf::Info m;
    CHECK(gguf::readFile(wdir + L"\\qwen2.5-0.5b-instruct-q4_k_m.gguf", m) && m.layers == 24);
}

static void testChats() {
    chats::Chat c;
    c.title = "Quotes \"and\" \\ slashes";
    c.model = "qwen2.5-1.5b-instruct-q4_k_m.gguf";
    c.created = 1781280000;
    c.turns.push_back({{"user", "Line one\nline two \"messages\": [ {} ] caf\xC3\xA9"}, {}});
    llm::GenStats st;
    st.tokens = 42;
    st.tokensPerSec = 101.5;
    st.firstTokenMs = 212;
    st.contextTokens = 1234;
    c.turns.push_back({{"assistant", "Reply with \t tab and {\"title\":\"fake\"}"}, st});
    chats::Chat r;
    CHECK(chats::parse(chats::serialize(c), r));
    CHECK(r.title == c.title && r.model == c.model && r.created == c.created && r.turns.size() == 2);
    CHECK(r.turns.size() == 2 && r.turns[0].msg.content == c.turns[0].msg.content &&
          r.turns[1].msg.content == c.turns[1].msg.content && r.turns[1].msg.role == "assistant");
    CHECK(r.turns.size() == 2 && r.turns[1].stats.tokens == 42 && r.turns[1].stats.tokensPerSec > 101.4 &&
          r.turns[1].stats.contextTokens == 1234);
    CHECK(!chats::parse("not json", r));
    CHECK(chats::makeTitle("  \nWhat is a GGUF file?\nmore") == "What is a GGUF file?");
    std::string longT = chats::makeTitle(std::string(60, 'x'));
    CHECK(longT.size() == 51 && longT.substr(48) == "...");
    CHECK(chats::makeTitle("   ") == "Untitled");

    // Files: save two, list newest first, reopen, overwrite in place.
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"brute_llm_chat_test";
    chats::Chat a = c, b = c;
    b.title = "Newer";
    b.created = c.created + 60;
    CHECK(chats::save(dir, a) && chats::save(dir, b) && a.file != b.file);
    std::vector<chats::Chat> all = chats::list(dir);
    CHECK(all.size() == 2 && all[0].title == "Newer" && all[0].turns.empty());
    a.turns.push_back({{"user", "again"}, {}});
    CHECK(chats::save(dir, a));
    chats::Chat back;
    CHECK(chats::load(a.file, back) && back.turns.size() == 3 && chats::list(dir).size() == 2);
    DeleteFileW(a.file.c_str());
    DeleteFileW(b.file.c_str());
    RemoveDirectoryW(dir.c_str());
}

int main() {
    testGgufAndFit();
    testChats();
    testRuntimePick();
    testTokenStore();
    if (const char* dl = std::getenv("BRUTE_LLM_DL"); dl && *dl) testDownload(dl);
    if (const char* net = std::getenv("BRUTE_LLM_NET"); net && std::strcmp(net, "1") == 0) testNetwork();
    using namespace llm;
    // Escaping round-trips through the parser.
    std::string tricky = "say \"hi\"\n\ttab \\ slash \x01";
    std::string json = "{\"content\":\"" + jsonEscape(tricky) + "\"}", out;
    CHECK(jsonString(json, "content", out) && out == tricky);
    CHECK(jsonString("{\"content\" : \"caf\\u00e9 \\ud83d\\ude00\"}", "content", out) && out == "caf\xC3\xA9 \xF0\x9F\x98\x80");
    CHECK(!jsonString("{\"content\":null}", "content", out));
    double v = 0;
    CHECK(jsonNumber("{\"a\":1,\"predicted_per_second\": 42.5}", "predicted_per_second", v) && v == 42.5);

    // Request body.
    std::string body = buildChatRequest({{"user", "hi \"there\""}}, 0.7f, 64);
    CHECK(body.find("\"stream\":true") != std::string::npos);
    CHECK(body.find("{\"role\":\"user\",\"content\":\"hi \\\"there\\\"\"}") != std::string::npos);
    CHECK(body.find("\"max_tokens\":64") != std::string::npos);

    // Server-sent events as llama-server streams them.
    std::string content, timings;
    bool done = false;
    CHECK(!parseSseLine("data: {\"choices\":[{\"finish_reason\":null,\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":null}}]}", content, done, timings));
    CHECK(parseSseLine("data: {\"choices\":[{\"finish_reason\":null,\"index\":0,\"delta\":{\"content\":\"Hel\"}}]}\r", content, done, timings) &&
          content == "Hel" && !done);
    CHECK(parseSseLine("data: {\"choices\":[{\"finish_reason\":\"stop\",\"index\":0,\"delta\":{}}],\"timings\":{\"prompt_n\":12,\"predicted_per_second\":88.1}}",
                       content, done, timings) && done && content.empty());
    CHECK(jsonNumber(timings, "prompt_n", v) && v == 12);
    done = false;
    CHECK(parseSseLine("data: [DONE]", content, done, timings) && done);
    CHECK(!parseSseLine(": keep-alive", content, done, timings));
    CHECK(!parseSseLine("", content, done, timings));

    // Command-line quoting.
    CHECK(quoteArg(L"plain") == L"plain");
    CHECK(quoteArg(L"C:\\My Models\\a.gguf") == L"\"C:\\My Models\\a.gguf\"");
    CHECK(quoteArg(L"C:\\dir with space\\") == L"\"C:\\dir with space\\\\\"");

    // Server errors become advice.
    CHECK(friendlyError("0.00.299.383 E srv  server_run_i: exiting due to model loading error").find("Could not load") == 0);
    CHECK(friendlyError("ggml_backend_cuda_buffer_type_alloc_buffer: allocating 9000 MiB on device 0: cudaMalloc failed: out of memory").find("Not enough VRAM") == 0);
    CHECK(friendlyError("1.23.000.001 W main: something odd") == "something odd");

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
