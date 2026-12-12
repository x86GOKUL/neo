// Minimal Windows audio output (waveOut): a thread keeps a few buffers queued
// and asks a callback to fill each one. Built into Windows, nothing to install.

#pragma once

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

class AudioOut {
public:
    // Fills `frames` interleaved stereo float samples in -1..1.
    using RenderFn = std::function<void(float* out, int frames)>;

    ~AudioOut() { stop(); }

    // Returns false if no audio device could be opened.
    bool start(int sampleRate, int framesPerBuffer, int bufferCount, RenderFn render);
    void stop();

    int latencyFrames() const { return framesPerBuffer_ * bufferCount_; }
    int sampleRate() const { return sampleRate_; }

private:
    void run();

    RenderFn render_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    void* device_ = nullptr;  // HWAVEOUT
    void* event_ = nullptr;   // HANDLE
    int sampleRate_ = 0, framesPerBuffer_ = 0, bufferCount_ = 0;
    std::vector<std::vector<short>> pcm_;
    std::vector<std::vector<char>> headers_;  // WAVEHDR storage
    std::vector<float> scratch_;
};
