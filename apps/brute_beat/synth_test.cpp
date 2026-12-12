// Tests for the BRUTE//BEAT engine. No audio device needed.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

#include "synth.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(c)) {                                                                      \
            ++g_fail;                                                                    \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                   \
        }                                                                                \
    } while (0)

using namespace beat;

constexpr float kSr = 44100.0f;

static double stepLen(float bpm) { return kSr * 60.0 / bpm / 4.0; }

// Renders `frames` frames; returns peak and whether any sample was bad.
struct Stats { float peak = 0; bool bad = false; double sumSq = 0; };
static Stats run(Engine& e, Song& s, long frames) {
    Stats st;
    std::vector<float> buf(512 * 2);
    while (frames > 0) {
        int n = static_cast<int>(std::min<long>(512, frames));
        e.render(s, buf.data(), n);
        for (int i = 0; i < n * 2; ++i) {
            float v = buf[i];
            if (!std::isfinite(v)) st.bad = true;
            st.peak = std::max(st.peak, std::fabs(v));
            st.sumSq += v * v;
        }
        frames -= n;
    }
    return st;
}

int main() {
    {  // Sound comes out, stays finite and within -1..1.
        Song s = defaultSong();
        s.playing = true;
        Engine e(kSr);
        Stats st = run(e, s, static_cast<long>(kSr * 4));
        CHECK(!st.bad);
        CHECK(st.peak > 0.2f);
        CHECK(st.peak <= 1.0f);
    }
    {  // Sample-accurate timing: exactly 16 steps per bar, with or without swing.
        for (float swing : {0.0f, 0.3f}) {
            Song s = defaultSong();
            s.bpm = 120.0f;
            s.swing = swing;
            s.playing = true;
            Engine e(kSr);
            long bar = static_cast<long>(std::ceil(stepLen(120.0f) * kSteps));
            run(e, s, bar - 1);
            CHECK(e.stepsPlayed() == 16);
            run(e, s, 2);
            CHECK(e.stepsPlayed() == 17);
        }
    }
    {  // Swing delays the off-beat step.
        auto stepAfter = [](float swing) {
            Song s = defaultSong();
            s.bpm = 120.0f;
            s.swing = swing;
            s.playing = true;
            Engine e(kSr);
            long t = static_cast<long>(stepLen(120.0f) * 1.1);
            run(e, s, t);
            return e.stepAt(e.samplesRendered() - 1);
        };
        CHECK(stepAfter(0.0f) == 1);
        CHECK(stepAfter(0.25f) == 0);
    }
    {  // Muting everything gives silence.
        Song s = defaultSong();
        s.playing = true;
        for (auto& t : s.tracks) t.mute = true;
        s.bass.mute = true;
        Engine e(kSr);
        Stats st = run(e, s, static_cast<long>(kSr * 2));
        CHECK(st.peak < 1e-4f);
    }
    {  // Solo: only the soloed track makes sound.
        Song s = defaultSong();
        s.playing = true;
        s.tracks[Kick].solo = true;
        Engine e(kSr);
        float others = 0.0f, kick = 0.0f;
        std::vector<float> buf(2 * 256);
        for (int i = 0; i < 400; ++i) {
            e.render(s, buf.data(), 256);
            kick = std::max(kick, e.level(Kick));
            for (int d = 1; d < kTracks; ++d) others = std::max(others, e.level(d));
        }
        CHECK(kick > 0.1f);
        CHECK(others == 0.0f);
    }
    {  // A queued pattern starts exactly at the next bar line.
        Song s = defaultSong();
        s.bpm = 120.0f;
        s.playing = true;
        Engine e(kSr);
        run(e, s, 1000);
        s.queued = 2;
        long bar = static_cast<long>(std::ceil(stepLen(120.0f) * kSteps));
        run(e, s, bar - 1000 - 10);
        CHECK(s.current == 0);
        run(e, s, 20);
        CHECK(s.current == 2);
        CHECK(s.queued == -1);
    }
    {  // Music helpers.
        BassParams b;  // A minor pentatonic
        CHECK(bassRowToMidi(b, 0) == 45);
        CHECK(bassRowToMidi(b, 5) == 57);
        CHECK(midiName(45) == "A2");
        Pattern p1 = generatePattern(1234), p2 = generatePattern(1234);
        CHECK(p1.drums == p2.drums && p1.bass == p2.bass);
        CHECK(p1.drums[Kick][0] != 0);
        CHECK(!presetPattern(0).empty());
        CHECK(Pattern().empty());
    }
    {  // WAV export writes the expected number of frames.
        Song s = defaultSong();
        s.bpm = 120.0f;
        auto path = std::filesystem::temp_directory_path() / "brute_beat_test.wav";
        CHECK(exportWav(s, path.string(), 2));
        long frames = static_cast<long>(stepLen(120.0f) * kSteps * 2) + static_cast<long>(kSr * 2);
        CHECK(std::filesystem::file_size(path) == static_cast<std::uintmax_t>(44 + frames * 4));
        std::filesystem::remove(path);
    }
    {  // Performance: how much faster than real time the engine renders.
        Song s = defaultSong();
        s.playing = true;
        s.fx.delayMix = 0.5f;
        Engine e(kSr);
        auto t0 = std::chrono::steady_clock::now();
        run(e, s, static_cast<long>(kSr * 20));
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("  20 s of audio rendered in %.3f s (%.0fx real time)\n", secs, 20.0 / secs);
        CHECK(secs < 4.0);
    }

    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
