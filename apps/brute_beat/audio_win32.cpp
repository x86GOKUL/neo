#include "audio_win32.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>

bool AudioOut::start(int sampleRate, int framesPerBuffer, int bufferCount, RenderFn render) {
    stop();
    sampleRate_ = sampleRate;
    framesPerBuffer_ = framesPerBuffer;
    bufferCount_ = bufferCount;
    render_ = std::move(render);

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = static_cast<DWORD>(sampleRate);
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

    HANDLE ev = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT dev = nullptr;
    if (::waveOutOpen(&dev, WAVE_MAPPER, &fmt, reinterpret_cast<DWORD_PTR>(ev), 0, CALLBACK_EVENT) !=
        MMSYSERR_NOERROR) {
        ::CloseHandle(ev);
        return false;
    }
    device_ = dev;
    event_ = ev;

    pcm_.assign(bufferCount, std::vector<short>(static_cast<size_t>(framesPerBuffer) * 2, 0));
    headers_.assign(bufferCount, std::vector<char>(sizeof(WAVEHDR), 0));
    scratch_.assign(static_cast<size_t>(framesPerBuffer) * 2, 0.0f);
    for (int i = 0; i < bufferCount; ++i) {
        auto* h = reinterpret_cast<WAVEHDR*>(headers_[i].data());
        h->lpData = reinterpret_cast<LPSTR>(pcm_[i].data());
        h->dwBufferLength = static_cast<DWORD>(framesPerBuffer * 4);
        ::waveOutPrepareHeader(dev, h, sizeof(WAVEHDR));
    }

    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void AudioOut::run() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    auto dev = static_cast<HWAVEOUT>(device_);
    while (running_) {
        for (size_t i = 0; i < headers_.size(); ++i) {
            auto* h = reinterpret_cast<WAVEHDR*>(headers_[i].data());
            if (h->dwFlags & WHDR_INQUEUE) continue;  // still playing
            render_(scratch_.data(), framesPerBuffer_);
            short* dst = pcm_[i].data();
            for (size_t s = 0; s < scratch_.size(); ++s) {
                float v = std::max(-1.0f, std::min(1.0f, scratch_[s]));
                dst[s] = static_cast<short>(std::lround(v * 32767.0f));
            }
            ::waveOutWrite(dev, h, sizeof(WAVEHDR));
        }
        ::WaitForSingleObject(static_cast<HANDLE>(event_), 20);
    }
}

void AudioOut::stop() {
    if (!device_) return;
    running_ = false;
    if (thread_.joinable()) thread_.join();
    auto dev = static_cast<HWAVEOUT>(device_);
    ::waveOutReset(dev);
    for (auto& storage : headers_)
        ::waveOutUnprepareHeader(dev, reinterpret_cast<WAVEHDR*>(storage.data()), sizeof(WAVEHDR));
    ::waveOutClose(dev);
    ::CloseHandle(static_cast<HANDLE>(event_));
    device_ = nullptr;
    event_ = nullptr;
}
