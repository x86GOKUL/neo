// BRUTE//BEAT sound engine: drum synthesis, bass synth, effects and the
// step sequencer. Plain C++17, no dependencies, no platform code.
//
// Thread model: the app keeps one Song and one Engine behind a mutex. The
// audio thread calls Engine::render() and the UI edits the Song, each while
// holding that mutex.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace beat {

constexpr int kSteps = 16;
constexpr int kDrums = 6;
constexpr int kTracks = kDrums + 1;  // drums + bass, for meters and flashes
constexpr int kBassTrack = kDrums;
constexpr int kPatterns = 4;
constexpr int kBassRows = 12;
constexpr int kScopeSize = 2048;
constexpr int kScales = 5;
constexpr int kPresets = 4;

enum Drum { Kick, Snare, Clap, ClosedHat, OpenHat, Tom };

extern const char* const kDrumNames[kDrums];
extern const char* const kScaleNames[kScales];
extern const char* const kNoteNames[12];
extern const char* const kPresetNames[kPresets];
extern const char* const kDelayNames[4];

// One bar of music. Drum steps: 0 = off, 1 = on, 2 = accent.
// Bass steps: -1 = rest, otherwise a row of the piano roll (0 = lowest).
struct Pattern {
    std::array<std::array<std::uint8_t, kSteps>, kDrums> drums{};
    std::array<std::int8_t, kSteps> bass{};
    Pattern() { bass.fill(-1); }
    bool empty() const;
};

struct TrackParams {
    float volume = 0.8f;  // 0..1
    float tune = 0.0f;    // semitones, -12..12
    float decay = 0.5f;   // 0..1
    bool mute = false;
    bool solo = false;
};

struct BassParams {
    float cutoff = 0.32f;     // 0..1
    float resonance = 0.55f;  // 0..1
    float envAmount = 0.6f;   // 0..1
    float decay = 0.35f;      // 0..1
    float glide = 0.12f;      // 0..1
    float volume = 0.75f;     // 0..1
    int root = 9;             // 0 = C ... 11 = B
    int scale = 0;            // index into kScaleNames
    int octave = 0;           // -1..1
    bool mute = false;
    bool solo = false;
};

struct FxParams {
    float delayMix = 0.2f;       // 0..1
    float delayFeedback = 0.45f; // 0..0.9
    int delayDivision = 2;       // index into kDelayNames
    float drive = 0.15f;         // 0..1
    float master = 0.8f;         // 0..1
};

struct Song {
    std::array<Pattern, kPatterns> patterns;
    int current = 0;   // pattern being played / edited
    int queued = -1;   // pattern to switch to at the next bar, or -1
    float bpm = 122.0f;
    float swing = 0.1f;  // 0..0.5
    std::array<TrackParams, kDrums> tracks;
    BassParams bass;
    FxParams fx;
    bool playing = false;
};

// Music helpers --------------------------------------------------------------

int bassRowToMidi(const BassParams& b, int row);
std::string midiName(int midi);  // e.g. "A2"
Song defaultSong();
Pattern presetPattern(int index);
Pattern generatePattern(std::uint32_t seed);        // a brand-new groove
void mutatePattern(Pattern& p, std::uint32_t seed);  // a few small changes

// Engine ---------------------------------------------------------------------

class Engine {
public:
    explicit Engine(float sampleRate = 44100.0f);

    // Renders `frames` interleaved stereo samples into `out` and advances the
    // sequencer while song.playing. May switch song.current at a bar line.
    void render(Song& song, float* out, int frames);

    // Live playing (pads, keyboard). Takes effect at the next rendered sample.
    void triggerDrum(int drum, float velocity, const Song& song);
    void playBassNote(int row, const Song& song);

    // Resets the playhead so the next start begins at step 0.
    void resetTransport();

    // --- State for the UI ---------------------------------------------------
    // Rendering runs ahead of what the speakers play by the output latency;
    // these take the sample time the listener is hearing now.
    void setOutputLatency(int samples) { latency_ = samples; }
    std::uint64_t hearingNow() const;
    int stepAt(std::uint64_t sampleTime) const;           // -1 if stopped
    float secondsSinceTrigger(int track, std::uint64_t sampleTime) const;
    float level(int track) const { return levels_[track]; }
    float masterLevel() const { return masterLevel_; }
    void copyScope(float* dst, int count) const;  // oldest first, mono
    float sampleRate() const { return sr_; }
    int stepsPlayed() const { return stepsPlayed_; }
    std::uint64_t samplesRendered() const { return now_; }

private:
    struct Svf {
        float ic1 = 0, ic2 = 0, a1 = 0, a2 = 0, a3 = 0, k = 1;
        float lp = 0, bp = 0, hp = 0;
        void set(float cutoff, float q, float sampleRate);
        void process(float x);
    };
    struct DrumVoice {
        bool active = false;
        float t = 0, velocity = 1, phase = 0;
        float sq[6] = {};
        float choke = 1.0f;
        bool choking = false;
        Svf f1, f2;
    };
    struct BassVoice {
        bool active = false, gate = false;
        float freq = 110, target = 110, phase = 0, sub = 0;
        float t = 0, amp = 0, gateLeft = 0, velocity = 1;
        int coefCounter = 0;
        Svf filter;
    };

    float drumSample(int d, DrumVoice& v, const TrackParams& p);
    float bassSample(const BassParams& b);
    void startDrum(int d, float velocity, const Song& song);
    void startBass(int midi, float velocity, float gateSamples);
    void advanceStep(Song& song);
    float stepSamples(const Song& song) const;
    void noteTrigger(int track);

    float sr_;
    std::uint32_t rng_ = 0x9E3779B9u;
    float noise();

    std::array<DrumVoice, kDrums> drums_;
    BassVoice bass_;

    // Sequencer
    int step_ = -1;
    double toNextStep_ = 0;
    int stepsPlayed_ = 0;
    std::uint64_t now_ = 0;
    int latency_ = 0;
    struct StepMark { std::uint64_t time; int step; };
    std::array<StepMark, 64> stepHistory_{};
    int stepHistoryPos_ = 0;
    bool wasPlaying_ = false;
    std::array<std::array<std::uint64_t, 4>, kTracks> triggers_{};
    std::array<int, kTracks> triggerPos_{};

    // Effects
    std::vector<float> delayL_, delayR_;
    int delayPos_ = 0;
    float delayLpL_ = 0, delayLpR_ = 0;

    // Meters and scope
    std::array<float, kTracks> levels_{};
    float masterLevel_ = 0;
    std::array<float, kScopeSize> scope_{};
    int scopePos_ = 0;
};

// Renders `bars` bars of the current pattern (plus a short tail) and writes a
// 16-bit stereo WAV file. Returns false if the file could not be written.
bool exportWav(const Song& song, const std::string& path, int bars, float sampleRate = 44100.0f);

}  // namespace beat
