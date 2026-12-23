#pragma once
#include "ControlROM.hpp"
#include <algorithm>
#include <cmath>

namespace x68sc {
// Field layouts: https://github.com/skjelten/emusc/wiki/SC%E2%80%9055-Control-ROM
// https://github.com/skjelten/emusc/wiki/SC%E2%80%9055-CPU-ROM
using Parameters = std::array<uint8_t, 92>;
constexpr float sampleRate = 64000;
constexpr unsigned tickFrames = 512; // 125 Hz
constexpr float pi = 3.14159265f;

inline float limit(float x, float low, float high) {
    return std::max(low, std::min(high, x));
}

// The conversion tables are the same in every known CPU ROM, but the firmware
// around them moves them. Offsets are relative to SC-55 v1.21.
struct CPULayout {
    unsigned shift;     // Subtracted from the v1.21 address of the main block.
    unsigned keyFollow; // Lies outside that block.

    static const CPULayout *find(const uint8_t *rom, size_t size) {
        static constexpr CPULayout known[] = {
            {0, 0x14c6},     // SC-55 v1.21
            {0x1e, 0x14e8},  // SC-155
            {0x28c, 0x1310}, // SC-55mkII
        };
        if (!rom || size != 0x8000) return nullptr;
        for (const auto &layout : known) {
            // A half sine from 0 to 0 and unity tracking at its center entry.
            const auto sine = rom + 0x7412 - layout.shift;
            bool match = sine[0] <= 8 && sine[64] >= 100 && sine[128] <= 8 &&
                         rom[layout.keyFollow + 20] == 0x7f && rom[layout.keyFollow + 21] == 0xff;
            for (unsigned i = 0; match && i < 64; ++i)
                match = sine[i] <= sine[i+1] && sine[128-i] <= sine[127-i];
            if (match) return &layout;
        }
        return nullptr;
    }
};

struct ModTables {
    std::array<uint16_t, 128> rate{}, duration{}, pitch{}, filter{};
    std::array<uint8_t, 129> sine{};
    std::array<uint16_t, 128> times{}, depth{}, portamento{}, pitchDepth{};
    std::array<float, 129> cutoff{};
    std::array<uint8_t, 128> resonance{}, attenuation{};
    std::array<uint16_t, 21> keyFollow{};
    bool valid = false;

    void load(const uint8_t *rom, size_t size) {
        valid = false;
        // Guard against an unknown MCU revision. Never execute ROM code.
        const auto layout = CPULayout::find(rom, size);
        if (!layout) return;
        const auto block = rom - layout->shift;
        std::copy_n(block + 0x7412, sine.size(), sine.begin());
        auto read = [](const uint8_t *p) { return 256 * p[0] + p[1]; };
        for (unsigned i = 0; i < keyFollow.size(); ++i)
            keyFollow[i] = read(rom + layout->keyFollow + 2*i);
        for (unsigned i = 0; i < 128; ++i) {
            pitchDepth[i] = read(block + 0x78f2 + 2*i);
            portamento[i] = read(block + 0x7a32 + 2*i);
            times[i] = read(block + 0x6f12 + 2*i);
            depth[i] = read(block + 0x7512 + 2*i);
            resonance[i] = block[0x7816+i];
            attenuation[i] = block[0x6b0f+i];
            rate[i] = read(block + 0x7012 + 2*i);
            duration[i] = read(block + 0x7112 + 2*i);
            filter[i] = read(block + 0x7212 + 2*i);
            pitch[i] = read(block + 0x7312 + 2*i);
        }
        for (unsigned i = 0; i <= 128; ++i)
            cutoff[i] = std::asin(std::min(1.f, read(block + 0x7612 + 2*i) / 32768.f)) * 32000 / pi;
        valid = rate[100] > rate[10] && duration[5] > duration[100];
    }

    double pitchTracking(unsigned setting) const {
        const unsigned index = setting >= 64 && setting <= 84 ? setting - 64 : 10;
        if (!valid || keyFollow[10] != 32767) return index / 10.0;
        return keyFollow[index] / 32767.0;
    }

    float gain(unsigned level) const {
        level &= 127;
        if (!level) return 0;
        return valid ? std::exp2(-attenuation[level] / 32.f) : level / 127.f;
    }

    float sinusoid(float phase) const {
        if (!valid) return std::sin(2 * pi * phase);
        const float x = phase * 256;
        const unsigned i = static_cast<unsigned>(x) & 127;
        const float y = sine[i] + (sine[i+1] - sine[i]) * (x - std::floor(x));
        return (phase < 0.5f ? y : -y) / sine[64];
    }
};

struct LFO {
    float phase = 0, step = 0, fade = 0, fadeStep = 0;
    float previous = 0, target = 0, from = 0, to = 0;
    unsigned delay = 0, shape = 0;
    uint32_t seed = 1;

    float randomLevel() {
        seed = 1664525u * seed + 1013904223u;
        return (seed >> 8) / 8388608.f - 1;
    }

    void start(const uint8_t *p, const ModTables &lut, uint32_t id) {
        shape = p[0] & 15;
        phase = (p[0] >> 4) / 16.f;
        seed = id;
        from = randomLevel();
        to = randomLevel();
        const unsigned speed = p[1] & 127;
        step = lut.valid ? lut.rate[speed] / 65535.f : 0.002f * std::exp2(speed / 16.f);
        auto ticks = [&](unsigned x) -> unsigned {
            x &= 127;
            if (!x) return 0;
            if (lut.valid && lut.duration[x]) return (65534u + lut.duration[x]) / lut.duration[x];
            return static_cast<unsigned>(std::ceil(std::exp2(x / 12.f)));
        };
        delay = ticks(p[2]);
        const auto length = ticks(p[3]);
        fade = length ? 0 : 1;
        fadeStep = length ? 1.f / length : 0;
        previous = target = 0;
    }

    void tick(const ModTables &lut) {
        previous = target;
        if (delay) { --delay; return; }
        float wave;
        switch (shape) {
            case 1: wave = phase < 0.5f ? 1 : -1; break;
            case 2: wave = 2 * phase - 1; break;
            case 3: wave = 1 - 4 * std::fabs(phase - 0.5f); break;
            case 8: wave = from; break;
            case 9: case 10: wave = from + (to - from) * phase; break;
            default: wave = lut.sinusoid(phase);
        }
        fade = std::min(1.f, fade + fadeStep);
        target = wave * fade;
        phase += step;
        if (phase >= 1) {
            phase -= 1;
            from = to;
            to = randomLevel();
        }
    }

    float value(unsigned frame) const {
        if (shape == 1 || shape == 8) return target;
        return previous + (target - previous) * ((frame + 1) / float(tickFrames));
    }
};

// Both segments must take time to form a two-stage attack. Compare
// decoded levels so that flag bits cannot turn a decay into a rise.
inline bool twoStageAttack(const Parameters &p, bool amp) {
    const unsigned level = amp ? 74 : 45;
    const unsigned time = amp ? 78 : 50;
    return (p[time] & 127) && (p[time+1] & 127) &&
           (p[level+1] & 127) > (p[level] & 127);
}

struct Envelope {
    struct Segment { float end, increment; bool linear; };
    Segment segments[5]{};
    unsigned stage = 0;
    float value = 0, origin = 0, progress = 0;
    bool released = false;

    void start(const Parameters &p, bool amp, int key, int velocity, const ModTables &lut) {
        *this = {};
        const bool risingAttack = twoStageAttack(p, amp);
        for (unsigned i = 0; i < 5; ++i) {
            const int time = p[(amp ? 78 : 50) + i];
            const int follow = p[(amp ? 87 : 59) + (i == 4)] - 64;
            const int sensitivity = p[(amp ? 89 : 62) + (i >= 2)] - 64;
            const int preset = p[(amp ? 85 : 57) + (i == 4)];
            const int distance = preset == 2 ? -67 : preset == 1 ? 60 - key : key - 60;
            // Provisional time law and key/velocity scaling, in seconds.
            // A negative key-follow shortens high notes. The inverted
            // preset reverses the distance, not the sign of sensitivity.
            const float keyScale = amp && !risingAttack && i < 2
                ? -distance * follow / 240.f : distance * follow / 220.f;
            const float scale = limit((127 - velocity) * sensitivity / 508.f + keyScale, -5, 5);
            const float seconds = (lut.valid ? lut.times[time & 127] * 0.0005f :
                                   0.002f * (std::exp2((time & 127) / 9.f) - 1)) * std::exp2(scale);
            float duration = seconds;
            // Dry reed attacks peak later on low keys. Approximate the
            // slower TVA rise and the broader TVF peak independently.
            if (risingAttack && amp && i == 0) duration *= 1.9f;
            if (risingAttack && !amp && i <= 2) duration *= 2.5f;
            // Instantaneous attacks with a steep first decay show a
            // key-dependent peak and decay rate in dry mk1 comparisons.
            float peakTrim = 0;
            if (!amp && !(p[50] & 127) && i < 2) {
                const int fall = (p[45] & 127) - (p[46] & 127);
                // Above-C4 key follow needs less transient attenuation
                // than the full-range setting on steep plucked attacks.
                // Deep filter dives retain the untrimmed initial peak.
                const float steep = limit((fall - 16) / 4.f, 0, 1) *
                    limit((32 - fall) / 12.f, 0, 1) * (p[40] == 1 ? 0.5f : 1.f);
                const float tracking = limit(-distance * follow / 24.f, -3, 2);
                if (i == 0) peakTrim = steep * fall * limit(0.3f - 0.3f * tracking, 0, 0.85f);
                else duration *= std::exp2(steep * tracking);
            }
            if (!amp && i == 0 && seconds > 0.5f) duration *= 2.2f;
            // Release traces show a short floor and a faster fall for long T5.
            if (amp && lut.valid && i == 4) duration = seconds * 0.76f + 0.019f;
            // A full-scale fall to silence spans more attenuation steps
            // than a transition between non-zero sustain levels.
            if (amp && lut.valid && i == 2 && !p[76] && !p[77] && seconds > 0)
                duration += std::min(0.21f, seconds * 0.65f);
            const float end = amp ? (i == 4 ? 0.f : lut.gain(p[74+i]))
                                  : float((p[45+i] & 127) - 64);
            const bool slowRise = !amp && i == 0 && seconds > 0.5f;
            const bool longFall = !amp && i == 1 && (time & 127) >= 35 &&
                                  p[45] - p[46] > 30 && p[50] == 0;
            const bool linear = (time & 128) || (!amp && risingAttack && i == 1) ||
                                slowRise || longFall;
            segments[i] = {end - peakTrim, 1.f / std::max(1.f, duration * sampleRate), linear};
        }
    }

    // TVP uses L0, L1, L2, L3, an implicit neutral sustain and L5.
    // Approximate depth in 1/1024 semitones, with signed Q6 levels.
    void startPitch(const Parameters &p, int key, int velocity, const ModTables &lut) {
        *this = {};
        const unsigned index = p[16] & 127;
        const int sensitivity = p[34] - 64;
        const float range = lut.valid ? lut.pitchDepth[index] * (100.f / 1024) : 2400.f * index / 127;
        const float reduction = std::abs(sensitivity) * 2.4f * (127 - velocity);
        const float scale = std::max(0.f, range - reduction) * (sensitivity < 0 ? -1 : 1) / 64.f;
        if (scale == 0) { stage = 4; return; }
        // Approximate the wider span of bipolar chirps.
        const float excursion = p[18] == 64 && p[19] > 64 && p[20] < 64 ? 1.6f : 1.f;
        auto level = [&](unsigned n) { return ((p[n] & 127) - 64) * scale * excursion; };
        origin = value = level(18);
        for (unsigned i = 0; i < 5; ++i) {
            const int follow = p[32 + (i == 4)] - 64;
            const unsigned time = p[23+i] & 127;
            // Pitch has its own time scale. A 1 ms tick matches the
            // descending sweep better than the TVA/TVF half-ms tick.
            const float seconds = lut.valid ? lut.times[time] * 0.001f :
                                  0.002f * (std::exp2(time / 9.f) - 1);
            const float factor = std::exp2(limit((key - 64) * follow / 240.f, -5, 5));
            const float end = i == 3 ? 0 : level(i == 4 ? 22 : 19+i);
            segments[i] = {end, 1.f / std::max(1.f, seconds * sampleRate * factor), true};
        }
    }

    void release() {
        if (released) return;
        released = true;
        stage = 4;
        origin = value;
        progress = 0;
    }

    bool held() const { return stage == (released ? 5u : 4u); }

    float next() {
        if (held()) return value;
        const Segment &s = segments[stage];
        progress += s.increment;
        if (progress >= 1) {
            ++stage;
            progress = 0;
            origin = value = s.end;
        } else {
            const float rest = 1 - progress;
            const float curve = s.linear ? progress : 1 - rest * rest * rest;
            value = origin + (s.end - origin) * curve;
        }
        return value;
    }
};

// Two-pole topology-preserving state variable filter. Interpolate the
// integrator coefficient between control updates to avoid zipper noise.
struct Filter {
    float base = 0, depth = 0, damping = 1, g = 0, delta = 0, z1 = 0, z2 = 0;
    unsigned type = 3;
    static constexpr unsigned interval = 32;

    void start(const Parameters &p, int key, float velocity, const ModTables &lut) {
        type = p[39] & 3;
        int d = key - 60;
        if (p[40] == 1) d = std::max(d, 0);
        if (p[40] == 2) d = std::max(key - 96, 0);
        // Mode 3 tracks up to C7, with zero deviation at C4. Using
        // C7 as the pivot instead attenuates low brass by several dB.
        if (p[40] == 3) d = std::min(key, 96) - 60;
        base = (p[37] & 127) + d * (p[41] - 64) / 10.f + (velocity - 1) * (p[61] - 64) * 4;
        // The residual cutoff error grows towards the bottom of the
        // register. Bound the empirical correction for extreme settings.
        if (type == 0 && twoStageAttack(p, false))
            base += limit(d * std::abs(d) * (p[41] - 64) / 96.f, -6, 6);
        depth = lut.valid ? lut.depth[p[44] & 127] / 16384.f : (p[44] & 127) / 127.f;
        // Approximate Q and cutoff until calibrated against mk1 sweeps.
        damping = lut.valid ? std::max(0.12f, lut.resonance[p[38] & 127] / 128.f) : 1.414214f;
        if (type == 0 && lut.valid) {
            // Approximate the extra roll-off at minimal resonance by
            // shifting cutoff instead of further damping the passband.
            const float loss = limit((damping - 1.25f) / 0.74f, 0, 1);
            const float falling = limit(((p[45] & 127) - (p[46] & 127)) / 32.f, 0, 1);
            const float transient = limit((p[45] - p[46] - 24) / 12.f, 0, 1);
            const float attack = limit(1 - (p[50] & 127) / 4.f, 0, 1);
            const float staticLoss = limit(1 - depth, 0, 1);
            const float dynamicLoss = limit(1 - 4 * depth, 0, 1);
            const float rolloff = (p[45] > p[46] && p[50] == 0) ? dynamicLoss : staticLoss;
            base -= 14 * loss * (1 - falling * attack) * rolloff;
            if (p[38] == 0 && p[50] != 0) base -= 10 * depth;
            base += 8 * transient * attack * limit(((p[51] & 127) - 30) / 12.f, 0, 1) * limit(depth * 4, 0, 1);
            if (p[40] == 0 && p[41] < 64) base += 5 * transient * attack;
            if (p[40] == 3 && p[41] > 64)
                base += 14 * loss * limit(depth * 2, 0, 1);
            if (p[40] == 2) base += 6 * transient;
            if (p[40] == 1 && (p[51] & 127) < 4 && p[41] < 64) base -= 12 * limit(((p[48] & 127) - 115) / 12.f, 0, 1);
            damping = std::min(damping, 1.25f);
            // In the dry comparison the shallow sweeps of bright synth
            // tones lose upper harmonics. Taper to zero for static filters
            // and full-depth envelopes.
            const float sweep = limit((0.75f - depth) * 4, 0, 1) * limit(depth * 4, 0, 1);
            base += limit((p[37] & 127) - 72, 0, 9) * sweep * limit(falling * 2, 0, 1);
            // With negative key follow, a fast, sustained open filter
            // needs more attenuation below middle C than a plucked tone.
            if (p[41] == 63 && p[40] <= 1) {
                const float open = limit(((p[48] & 127) - 100) / 20.f, 0, 1);
                const float fast = limit(1 - (p[50] & 127) * (p[40] == 1 ? 1.f : 0.4f), 0, 1);
                const float sustain = limit((p[51] & 127) / 10.f, 0, 1);
                base -= open * fast * sustain * limit((60 - key) * 0.75f + 7, 0, 16);
                if (p[40] == 1) base += (1 - open) * limit(2 + d * 0.1f, 0, 4);
            } else if (p[40] == 3 && p[41] > 64 && !twoStageAttack(p, false)) {
                base += limit(3 + d / 12.f, 1, 3) * limit(((p[48] & 127) - 80) / 10.f, 0, 1);
            }
        }
    }

    float process(float input, float envelope, float modulation, unsigned frame, const ModTables &lut) {
        if (type >= 2) return input;
        if (frame % interval == 0) {
            // Compensate for loss near the upper TVF roll-off without
            // adding a global treble boost to unfiltered instruments.
            const float cutoff = base + envelope * depth + modulation;
            const float note = cutoff + (type == 0 ? limit((112 - cutoff) * 0.25f, 0, 4) : 0);
            const float index = limit(note, 0, 127.99f);
            const unsigned i = static_cast<unsigned>(index);
            const float hz = lut.valid ? lut.cutoff[i] + (index-i) * (lut.cutoff[i+1]-lut.cutoff[i])
                                       : limit(440 * std::exp2((note - 69) / 12.f), 20, 15500);
            const float target = std::tan(pi * hz / sampleRate);
            if (!g) g = target;
            delta = (target - g) / interval;
        }
        g += delta;
        const float band = (z1 + g * (input - z2)) / (1 + g * (g + damping));
        const float low = z2 + g * band;
        z1 = 2 * band - z1;
        z2 = 2 * low - z2;
        return type == 0 ? low : input - damping * band - low;
    }
};
} // namespace x68sc
