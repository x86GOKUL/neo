// BRUTE//LLM engine: runs llama.cpp's llama-server as a child process and
// talks to its OpenAI-compatible HTTP API. All network work happens on
// background threads; the UI polls state() / takeText() each frame.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace llm {

struct ServerConfig {
    std::wstring serverExe;  // path to llama-server.exe
    std::wstring model;      // path to a .gguf file
    std::wstring logFile;    // server output goes here
    int gpuLayers = 99;      // layers offloaded to the GPU (99 = all)
    int context = 4096;      // context length in tokens
    int port = 0;            // 0 = any free port (other apps don't need to find it)
    bool expertsOnCpu = false; // MoE models: expert weights stay in system RAM (--cpu-moe)
    bool safeVulkan = false;   // Vulkan builds: skip cooperative-matrix shaders, which crash some AMD/Intel drivers
};

enum class State { Stopped, Starting, Ready, Failed };

struct Message {
    std::string role;  // "system", "user" or "assistant"
    std::string content;
};

struct GenStats {
    int tokens = 0;              // streamed chunks so far (about one token each)
    double firstTokenMs = 0.0;   // time to first token (prompt processing)
    double tokensPerSec = 0.0;   // generation speed (server's figure when done)
    double promptPerSec = 0.0;   // prompt processing speed (when done)
    int promptTokens = 0;        // prompt tokens processed this time (the cached rest is not counted)
    int contextTokens = 0;       // context window filled after this reply: cached + prompt + reply (when done)
    bool done = false;
};

class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool start(const ServerConfig& cfg);  // launches the server; loading continues in the background
    void stop();                          // cancels generation and ends the server
    State state() const;
    std::string error() const;            // why it failed, when state() == Failed
    int port() const;                     // the server's port on 127.0.0.1 (0 if none)
    std::uint32_t pid() const;            // server process id (0 if none)
    double loadSeconds() const;           // how long loading took / has taken

    bool generate(const std::vector<Message>& history, float temperature = 0.7f, int maxTokens = -1);
    void cancel();
    bool busy() const;
    std::string takeText();               // text streamed since the last call
    GenStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_;
};

// Pure helpers (unit-tested).
std::string jsonEscape(const std::string& s);
std::string buildChatRequest(const std::vector<Message>& history, float temperature, int maxTokens);
// Reads the JSON string value of `key` (first match), decoding escapes to UTF-8.
bool jsonString(const std::string& json, const char* key, std::string& out);
bool jsonNumber(const std::string& json, const char* key, double& out);
// One server-sent-events line. Returns false if it carries nothing useful.
// Sets `content` to new text, `done` at the end, and `timings` to the JSON
// object text when the final chunk carries llama.cpp's timing figures.
bool parseSseLine(const std::string& line, std::string& content, bool& done, std::string& timings);
std::wstring quoteArg(const std::wstring& arg);  // for a Windows command line
std::string friendlyError(const std::string& logLine);  // server log line -> plain advice

}  // namespace llm
