// BRUTE//BEAT sound engine implementation.

#include "synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace beat {

const char* const kDrumNames[kDrums] = {"KICK", "SNARE", "CLAP", "HAT", "OPEN HAT", "TOM"};
const char* const kScaleNames[kScales] = {"Minor Pent.", "Minor", "Dorian", "Major", "Phrygian"};
const char* const kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
const char* const kPresetNames[kPresets] = {"HOUSE", "BREAKS", "TECHNO", "HALFTIME"};
const char* const kDelayNames[4] = {"1/16", "1/8", "3/16", "1/4"};

namespace {

constexpr float kTwoPi = 6.28318530718f;

struct ScaleDef {
    int count;
    int steps[7];
};
constexpr ScaleDef kScaleDefs[kScales] = {
    {5, {0, 3, 5, 7, 10}},           // minor pentatonic
    {7, {0, 2, 3, 5, 7, 8, 10}},     // natural minor
    {7, {0, 2, 3, 5, 7, 9, 10}},     // dorian
    {7, {0, 2, 4, 5, 7, 9, 11}},     // major
    {7, {0, 1, 3, 5, 7, 8, 10}},     // phrygian
};

// Mix gain and stereo position of each drum.
constexpr float kDrumGain[kDrums] = {0.95f, 0.55f, 0.5f, 0.32f, 0.3f, 0.55f};
constexpr float kDrumPan[kDrums] = {0.0f, 0.0f, 0.08f, 0.28f, -0.22f, -0.3f};
constexpr float kHatFreqs[6] = {205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f};

struct Rng {
    std::uint32_t s;
    explicit Rng(std::uint32_t seed) : s(seed ? seed : 1u) {}
    std::uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    float unit() { return static_cast<float>(next() >> 8) / 16777216.0f; }  // 0..1
    bool chance(float p) { return unit() < p; }
    int range(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<std::uint32_t>(hi - lo + 1)); }
};

// PolyBLEP: removes most aliasing from the saw wave's jump.
float polyBlep(float t, float dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

void setRow(Pattern& p, int drum, const char* s) {
    for (int i = 0; i < kSteps && s[i]; ++i)
        p.drums[drum][i] = s[i] == 'X' ? 2 : (s[i] == 'x' ? 1 : 0);
}

void setBass(Pattern& p, const char* s) {
    for (int i = 0; i < kSteps && s[i]; ++i) {
        char c = s[i];
        if (c >= '0' && c <= '9') p.bass[i] = static_cast<std::int8_t>(c - '0');
        else if (c >= 'a' && c <= 'b') p.bass[i] = static_cast<std::int8_t>(10 + c - 'a');
        else p.bass[i] = -1;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Music helpers
// ---------------------------------------------------------------------------

bool Pattern::empty() const {
    for (const auto& row : drums)
        for (auto v : row)
            if (v) return false;
    for (auto b : bass)
        if (b >= 0) return false;
    return true;
}

int bassRowToMidi(const BassParams& b, int row) {
    const ScaleDef& sc = kScaleDefs[std::min(std::max(b.scale, 0), kScales - 1)];
    int base = 36 + b.root + 12 * b.octave;  // C2 + root
    return base + 12 * (row / sc.count) + sc.steps[row % sc.count];
}

std::string midiName(int midi) {
    return std::string(kNoteNames[((midi % 12) + 12) % 12]) + std::to_string(midi / 12 - 1);
}

Pattern presetPattern(int index) {
    Pattern p;
    switch (index) {
    case 0:  // HOUSE
        setRow(p, Kick,      "X...X...X...X...");
        setRow(p, Clap,      "....x.......x...");
        setRow(p, ClosedHat, "x.x.x.x.x.x.x.xx");
        setRow(p, OpenHat,   "..x...x...x...x.");
        setRow(p, Tom,       "...............x");
        setBass(p,           "..0...0..5..3.2.");
        break;
    case 1:  // BREAKS
        setRow(p, Kick,      "X.....x...X..x..");
        setRow(p, Snare,     "....X..x.x..X..x");
        setRow(p, ClosedHat, "x.x.x.x.x.x.x.x.");
        setRow(p, OpenHat,   "..............x.");
        setBass(p,           "0.....0...3..2..");
        break;
    case 2:  // TECHNO
        setRow(p, Kick,      "X...X...X...X...");
        setRow(p, Clap,      "....x.......x...");
        setRow(p, ClosedHat, "xxXxxxXxxxXxxxXx");
        setRow(p, Tom,       "...x......x.....");
        setBass(p,           "0.00.0.00.0.00.5");
        break;
    default:  // HALFTIME
        setRow(p, Kick,      "X......x..X.....");
        setRow(p, Snare,     "........X.......");
        setRow(p, Clap,      "........x.......");
        setRow(p, ClosedHat, "x.x.x.x.x.xxx.x.");
        setRow(p, OpenHat,   "......x.........");
        setRow(p, Tom,       ".............xxx");
        setBass(p,           "0......0..3.....");
        break;
    }
    return p;
}

Song defaultSong() {
    Song s;
    for (int i = 0; i < kPatterns; ++i) s.patterns[i] = presetPattern(i);
    s.tracks[ClosedHat].volume = 0.65f;
    s.tracks[OpenHat].decay = 0.35f;
    s.tracks[Tom].tune = -2.0f;
    return s;
}

Pattern generatePattern(std::uint32_t seed) {
    Rng r(seed);
    Pattern p;
    auto put = [&](int d, int i, float prob, float accentProb) {
        if (r.chance(prob)) p.drums[d][i] = r.chance(accentProb) ? 2 : 1;
    };
    bool clapLead = r.chance(0.5f);
    float hatDensity = 0.35f + r.unit() * 0.6f;
    for (int i = 0; i < kSteps; ++i) {
        bool beat = i % 4 == 0, eighth = i % 2 == 0;
        put(Kick, i, i == 0 ? 1.0f : beat ? 0.65f : eighth ? 0.18f : 0.1f, beat ? 0.8f : 0.2f);
        bool back = i == 4 || i == 12;
        put(clapLead ? Clap : Snare, i, back ? 0.92f : 0.05f, back ? 0.7f : 0.0f);
        put(clapLead ? Snare : Clap, i, back ? 0.2f : (i % 2 ? 0.08f : 0.04f), 0.0f);
        put(ClosedHat, i, eighth ? 0.85f : hatDensity, i % 4 == 2 ? 0.7f : 0.15f);
        put(OpenHat, i, i % 4 == 2 ? 0.25f : 0.03f, 0.3f);
        put(Tom, i, i >= 13 ? 0.3f : 0.06f, 0.3f);
        if (p.drums[OpenHat][i]) p.drums[ClosedHat][i] = 0;
    }
    // Bass: a random walk that keeps coming home to the root.
    int row = 0;
    float density = 0.35f + r.unit() * 0.4f;
    for (int i = 0; i < kSteps; ++i) {
        if (i == 0 ? r.chance(0.8f) : r.chance(density)) {
            if (r.chance(0.35f)) row = 0;
            else row = std::min(std::max(row + r.range(-2, 2), 0), 7);
            p.bass[i] = static_cast<std::int8_t>(row);
        }
    }
    return p;
}

void mutatePattern(Pattern& p, std::uint32_t seed) {
    Rng r(seed);
    int flips = r.range(4, 7);
    for (int n = 0; n < flips; ++n) {
        int d = r.range(1, kDrums - 1);  // keep the kick foundation stable...
        if (r.chance(0.2f)) d = Kick;    // ...mostly
        int i = r.range(0, kSteps - 1);
        if (d == Kick && i == 0) continue;
        std::uint8_t& v = p.drums[d][i];
        v = v ? 0 : (r.chance(0.3f) ? 2 : 1);
    }
    for (int n = r.range(1, 2); n > 0; --n) {
        int i = r.range(0, kSteps - 1);
        p.bass[i] = r.chance(0.3f) ? -1 : static_cast<std::int8_t>(r.range(0, 7));
    }
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------

void Engine::Svf::set(float cutoff, float q, float sampleRate) {
    float g = std::tan(3.14159265f * std::min(cutoff, sampleRate * 0.45f) / sampleRate);
    k = 1.0f / q;
    a1 = 1.0f / (1.0f + g * (g + k));
    a2 = g * a1;
    a3 = g * a2;
}

void Engine::Svf::process(float x) {
    float v3 = x - ic2;
    float v1 = a1 * ic1 + a2 * v3;
    float v2 = ic2 + a2 * ic1 + a3 * v3;
    ic1 = 2.0f * v1 - ic1;
    ic2 = 2.0f * v2 - ic2;
    lp = v2;
    bp = v1;
    hp = x - k * v1 - v2;
}

Engine::Engine(float sampleRate) : sr_(sampleRate) {
    delayL_.assign(static_cast<size_t>(sampleRate * 2.5f), 0.0f);
    delayR_.assign(delayL_.size(), 0.0f);
}

float Engine::noise() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return static_cast<float>(rng_ >> 8) / 8388608.0f - 1.0f;
}

void Engine::noteTrigger(int track) {
    triggers_[track][triggerPos_[track]++ & 3] = now_ + 1;  // +1 so 0 means "never"
}

void Engine::startDrum(int d, float velocity, const Song& song) {
    DrumVoice& v = drums_[d];
    float tm = std::exp2(song.tracks[d].tune / 12.0f);
    v.active = true;
    v.t = 0.0f;
    v.velocity = velocity;
    v.phase = 0.0f;
    v.choke = 1.0f;
    v.choking = false;
    v.f1 = Svf{};
    v.f2 = Svf{};
    switch (d) {
    case Snare: v.f1.set(1500.0f * tm, 0.7f, sr_); break;
    case Clap: v.f1.set(1150.0f * tm, 1.4f, sr_); break;
    case ClosedHat:
    case OpenHat:
        v.f1.set(9500.0f * tm, 1.1f, sr_);
        v.f2.set(6800.0f * tm, 0.7f, sr_);
        break;
    default: break;
    }
    if (d == ClosedHat) drums_[OpenHat].choking = true;  // closed hat cuts the open one
    noteTrigger(d);
}

void Engine::startBass(int midi, float velocity, float gateSamples) {
    BassVoice& v = bass_;
    v.target = 440.0f * std::exp2((midi - 69) / 12.0f);
    bool slide = v.active && v.gate;  // legato: glide and keep the envelope going
    if (!slide) {
        v.freq = v.target;
        v.t = 0.0f;
        v.coefCounter = 0;
    }
    v.active = true;
    v.gate = true;
    v.gateLeft = gateSamples;
    v.velocity = velocity;
}

void Engine::triggerDrum(int drum, float velocity, const Song& song) {
    startDrum(drum, velocity, song);
}

void Engine::playBassNote(int row, const Song& song) {
    bass_.gate = false;  // live notes always retrigger
    startBass(bassRowToMidi(song.bass, row), 1.0f, sr_ * 0.22f);
    noteTrigger(kBassTrack);
}

void Engine::resetTransport() {
    step_ = -1;
    toNextStep_ = 0.0;
}

float Engine::stepSamples(const Song& song) const {
    return sr_ * 60.0f / std::max(20.0f, song.bpm) / 4.0f;
}

float Engine::drumSample(int d, DrumVoice& v, const TrackParams& p) {
    const float dt = 1.0f / sr_;
    const float t = v.t;
    const float tm = std::exp2(p.tune / 12.0f);
    float out = 0.0f;
    float env = 0.0f;

    switch (d) {
    case Kick: {
        float fEnd = 46.0f * tm, fStart = 260.0f * tm;
        float f = fEnd + (fStart - fEnd) * std::exp(-t * 38.0f);
        v.phase += f * dt;
        v.phase -= std::floor(v.phase);
        env = std::exp(-t / (0.12f + p.decay * 0.9f));
        float click = t < 0.004f ? noise() * (1.0f - t / 0.004f) * 0.35f : 0.0f;
        out = std::tanh((std::sin(kTwoPi * v.phase) * env * 1.15f + click) * 1.4f);
        break;
    }
    case Snare: {
        float f = 190.0f * tm * (1.0f + 0.5f * std::exp(-t * 60.0f));
        v.phase += f * dt;
        v.phase -= std::floor(v.phase);
        float tone = std::sin(kTwoPi * v.phase) * std::exp(-t / 0.07f);
        v.f1.process(noise());
        env = std::exp(-t / (0.06f + p.decay * 0.3f));
        out = tone * 0.55f + v.f1.hp * 0.8f * env;
        env = std::max(env, std::exp(-t / 0.07f));
        break;
    }
    case Clap: {
        v.f1.process(noise());
        float e = 0.0f;
        for (int k = 0; k < 3; ++k) {
            float tb = t - k * 0.011f;
            if (tb >= 0.0f && tb < 0.011f) e = std::max(e, std::exp(-tb / 0.0035f));
        }
        float tt = t - 0.022f;
        if (tt >= 0.0f) e = std::max(e, std::exp(-tt / (0.08f + p.decay * 0.35f)) * 0.85f);
        env = t < 0.03f ? 1.0f : e;
        out = v.f1.bp * e * 2.4f;
        break;
    }
    case ClosedHat:
    case OpenHat: {
        float metal = 0.0f;
        for (int i = 0; i < 6; ++i) {
            v.sq[i] += kHatFreqs[i] * tm * dt;
            v.sq[i] -= std::floor(v.sq[i]);
            metal += v.sq[i] < 0.5f ? 1.0f : -1.0f;
        }
        v.f1.process(metal / 6.0f + noise() * 0.45f);
        v.f2.process(v.f1.bp);
        float decay = d == ClosedHat ? 0.022f + p.decay * 0.08f : 0.12f + p.decay * 0.6f;
        env = std::exp(-t / decay);
        out = v.f2.hp * env * 2.2f;
        break;
    }
    case Tom: {
        float f = 95.0f * tm * (1.0f + 0.9f * std::exp(-t * 16.0f));
        v.phase += f * dt;
        v.phase -= std::floor(v.phase);
        env = std::exp(-t / (0.12f + p.decay * 0.5f));
        float click = t < 0.005f ? noise() * (1.0f - t / 0.005f) * 0.25f : 0.0f;
        out = std::sin(kTwoPi * v.phase) * env + click;
        break;
    }
    default: break;
    }

    if (v.choking) {
        v.choke *= std::exp(-dt / 0.008f);
        out *= v.choke;
        env *= v.choke;
    }
    v.t += dt;
    if (t > 0.03f && env < 0.0003f) v.active = false;
    return out * v.velocity;
}

float Engine::bassSample(const BassParams& b) {
    BassVoice& v = bass_;
    if (!v.active) return 0.0f;
    const float dt = 1.0f / sr_;

    float tau = 0.004f + b.glide * 0.25f;
    v.freq += (v.target - v.freq) * (1.0f - std::exp(-dt / tau));
    float inc = v.freq / sr_;
    v.phase += inc;
    if (v.phase >= 1.0f) v.phase -= 1.0f;
    float saw = 2.0f * v.phase - 1.0f - polyBlep(v.phase, inc);
    v.sub += inc * 0.5f;
    if (v.sub >= 1.0f) v.sub -= 1.0f;
    float sub = v.sub < 0.5f ? 1.0f : -1.0f;
    float osc = saw * 0.75f + sub * 0.32f;

    if (v.coefCounter-- <= 0) {
        float fenv = std::exp(-v.t / (0.03f + b.decay * 0.45f));
        float cutoff = 40.0f * std::exp2(b.cutoff * 8.0f + b.envAmount * fenv * 4.5f * v.velocity);
        v.filter.set(std::min(std::max(cutoff, 30.0f), sr_ * 0.42f), 0.65f + b.resonance * 9.0f, sr_);
        v.coefCounter = 16;
    }
    v.filter.process(osc);

    if (v.gate) {
        float attack = std::min(1.0f, v.t / 0.003f);
        v.amp = attack * (0.3f + 0.7f * std::exp(-v.t / (0.08f + b.decay * 0.9f)));
        v.gateLeft -= 1.0f;
        if (v.gateLeft <= 0.0f) v.gate = false;
    } else {
        v.amp *= std::exp(-dt / 0.025f);
        if (v.amp < 0.0001f) v.active = false;
    }
    v.t += dt;
    return std::tanh(v.filter.lp * 1.5f) * v.amp * v.velocity;
}

void Engine::advanceStep(Song& song) {
    step_ = (step_ + 1) % kSteps;
    if (step_ == 0 && song.queued >= 0) {
        song.current = song.queued;
        song.queued = -1;
    }
    stepHistory_[stepHistoryPos_++ & 63] = {now_ + 1, step_};
    ++stepsPlayed_;

    bool anySolo = song.bass.solo;
    for (const auto& tr : song.tracks) anySolo = anySolo || tr.solo;

    const Pattern& p = song.patterns[song.current];
    for (int d = 0; d < kDrums; ++d) {
        const TrackParams& tr = song.tracks[d];
        if (!p.drums[d][step_] || tr.mute || (anySolo && !tr.solo)) continue;
        startDrum(d, p.drums[d][step_] == 2 ? 1.0f : 0.68f, song);
    }

    float sps = stepSamples(song);
    int row = p.bass[step_];
    bool bassOn = !song.bass.mute && (!anySolo || song.bass.solo);
    if (row >= 0 && bassOn) {
        int prev = p.bass[(step_ + kSteps - 1) % kSteps];
        if (prev < 0) bass_.gate = false;  // only consecutive notes slide
        startBass(bassRowToMidi(song.bass, row), 1.0f, sps * 0.8f);
        noteTrigger(kBassTrack);
    }

    float swing = std::min(std::max(song.swing, 0.0f), 0.5f);
    toNextStep_ += sps * (step_ % 2 == 0 ? 1.0f + swing : 1.0f - swing);
}

void Engine::render(Song& song, float* out, int frames) {
    if (song.playing && !wasPlaying_) resetTransport();
    if (!song.playing && wasPlaying_) bass_.gate = false;
    wasPlaying_ = song.playing;

    bool anySolo = song.bass.solo;
    for (const auto& tr : song.tracks) anySolo = anySolo || tr.solo;
    float gains[kDrums];
    for (int d = 0; d < kDrums; ++d) {
        const TrackParams& tr = song.tracks[d];
        bool audible = !tr.mute && (!anySolo || tr.solo);
        gains[d] = audible ? kDrumGain[d] * tr.volume * tr.volume : 0.0f;
    }
    bool bassAudible = !song.bass.mute && (!anySolo || song.bass.solo);
    float bassGain = bassAudible ? 0.55f * song.bass.volume * song.bass.volume : 0.0f;

    const float meterDecay = std::exp(-1.0f / (sr_ * 0.12f));
    const int delaySteps[4] = {1, 2, 3, 4};
    const int dsize = static_cast<int>(delayL_.size());
    const int dlen = std::min(dsize - 1, std::max(1, static_cast<int>(
        stepSamples(song) * delaySteps[std::min(std::max(song.fx.delayDivision, 0), 3)])));
    const float fb = std::min(song.fx.delayFeedback, 0.9f);
    const float mix = song.fx.delayMix;
    const float drive = 1.0f + song.fx.drive * 6.0f;
    const float driveComp = 1.0f / (1.0f + song.fx.drive * 1.8f);

    for (int i = 0; i < frames; ++i) {
        if (song.playing) {
            while (toNextStep_ <= 0.0) advanceStep(song);
            toNextStep_ -= 1.0;
        }

        float L = 0.0f, R = 0.0f, send = 0.0f;
        for (int d = 0; d < kDrums; ++d) {
            DrumVoice& v = drums_[d];
            float s = 0.0f;
            if (v.active) s = drumSample(d, v, song.tracks[d]) * gains[d];
            levels_[d] = std::max(levels_[d] * meterDecay, std::fabs(s));
            float pan = kDrumPan[d];
            L += s * std::min(1.0f, 1.0f - pan);
            R += s * std::min(1.0f, 1.0f + pan);
            if (d != Kick) send += s;
        }
        float b = bassSample(song.bass) * bassGain;
        levels_[kBassTrack] = std::max(levels_[kBassTrack] * meterDecay, std::fabs(b));
        L += b;
        R += b;
        send += b * 0.5f;

        // Ping-pong delay with a darkening filter in the feedback path.
        int rp = delayPos_ - dlen;
        if (rp < 0) rp += dsize;
        float dl = delayL_[rp], dr = delayR_[rp];
        delayLpL_ += (send + dr * fb - delayLpL_) * 0.45f;
        delayLpR_ += (dl * fb - delayLpR_) * 0.45f;
        delayL_[delayPos_] = delayLpL_;
        delayR_[delayPos_] = delayLpR_;
        if (++delayPos_ >= dsize) delayPos_ = 0;
        L += dl * mix * 1.2f;
        R += dr * mix * 1.2f;

        // Drive, master volume, and a soft limiter.
        L = std::tanh(std::tanh(L * drive) * driveComp * song.fx.master * 1.2f);
        R = std::tanh(std::tanh(R * drive) * driveComp * song.fx.master * 1.2f);

        out[2 * i] = L;
        out[2 * i + 1] = R;
        masterLevel_ = std::max(masterLevel_ * meterDecay, std::max(std::fabs(L), std::fabs(R)));
        scope_[scopePos_] = (L + R) * 0.5f;
        if (++scopePos_ >= kScopeSize) scopePos_ = 0;
        ++now_;
    }
}

std::uint64_t Engine::hearingNow() const {
    return now_ > static_cast<std::uint64_t>(latency_) ? now_ - latency_ : 0;
}

int Engine::stepAt(std::uint64_t sampleTime) const {
    if (!wasPlaying_) return -1;
    std::uint64_t best = 0;
    int step = -1;
    for (const StepMark& m : stepHistory_) {
        if (m.time != 0 && m.time - 1 <= sampleTime && m.time >= best) {
            best = m.time;
            step = m.step;
        }
    }
    return step;
}

float Engine::secondsSinceTrigger(int track, std::uint64_t sampleTime) const {
    std::uint64_t best = 0;
    for (std::uint64_t t : triggers_[track])
        if (t != 0 && t - 1 <= sampleTime && t > best) best = t;
    if (best == 0) return 1e9f;
    return static_cast<float>(sampleTime - (best - 1)) / sr_;
}

void Engine::copyScope(float* dst, int count) const {
    count = std::min(count, kScopeSize);
    int start = scopePos_ - count;
    if (start < 0) start += kScopeSize;
    for (int i = 0; i < count; ++i) dst[i] = scope_[(start + i) % kScopeSize];
}

// ---------------------------------------------------------------------------
// WAV export
// ---------------------------------------------------------------------------

static void put32(std::FILE* f, std::uint32_t v) {
    unsigned char b[4] = {static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8),
                          static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 24)};
    std::fwrite(b, 1, 4, f);
}

static void put16(std::FILE* f, std::uint16_t v) {
    unsigned char b[2] = {static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8)};
    std::fwrite(b, 1, 2, f);
}

bool exportWav(const Song& song, const std::string& path, int bars, float sampleRate) {
    Song s = song;
    s.playing = true;
    s.queued = -1;
    Engine e(sampleRate);

    // Swing shifts steps but every pair of steps still lasts two steps, so a
    // bar is exactly 16 steps long.
    const std::uint64_t musicFrames =
        static_cast<std::uint64_t>(sampleRate * 60.0 / s.bpm / 4.0 * kSteps * bars);
    const std::uint64_t tailFrames = static_cast<std::uint64_t>(sampleRate * 2.0f);
    std::vector<std::int16_t> pcm;
    pcm.reserve(static_cast<size_t>((musicFrames + tailFrames) * 2));

    float block[2 * 256];
    for (std::uint64_t done = 0; done < musicFrames + tailFrames;) {
        if (done >= musicFrames) s.playing = false;
        int n = static_cast<int>(std::min<std::uint64_t>(256, (done < musicFrames ? musicFrames : musicFrames + tailFrames) - done));
        e.render(s, block, n);
        for (int i = 0; i < n * 2; ++i)
            pcm.push_back(static_cast<std::int16_t>(std::lround(std::max(-1.0f, std::min(1.0f, block[i])) * 32767.0f)));
        done += static_cast<std::uint64_t>(n);
    }

    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(pcm.size() * 2);
    std::fwrite("RIFF", 1, 4, f);
    put32(f, 36 + dataBytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, 1);  // PCM
    put16(f, 2);  // stereo
    put32(f, static_cast<std::uint32_t>(sampleRate));
    put32(f, static_cast<std::uint32_t>(sampleRate) * 4);
    put16(f, 4);
    put16(f, 16);
    std::fwrite("data", 1, 4, f);
    put32(f, dataBytes);
    for (std::int16_t v : pcm) put16(f, static_cast<std::uint16_t>(v));
    bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

}  // namespace beat
