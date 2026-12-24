#pragma once

#include "Chip.hpp"
#include "ControlROM.hpp"
#include "Tables.hpp"
#include <cstdlib>

namespace x68sc {

// Field layouts: https://github.com/skjelten/emusc/wiki/SC%E2%80%9055-Control-ROM
using Parameters = std::array<uint8_t, 92>;
using Common = std::array<uint8_t, 32>;

inline int clamp(int x, int low, int high) { return std::max(low, std::min(high, x)); }

// Effect of the controllers on a partial, in the units of the parameters.
struct Controls {
    int pitch = 0, cutoff = 0, amplitude = 0;
    struct { int rate = 0, pitch = 0, filter = 0, amplitude = 0; } lfo[2];
};

// Everything outside the tone that shapes a partial. The part owns it and may
// change it while the partial sounds.
struct PartState {
    std::array<int, 8> tone{};   // GS Tone Modify 1..8, relative to 64
    unsigned volume = 100, expression = 127, masterVolume = 127;
    int pan = 64, masterPan = 64; // Part pan 0 selects a random position.
    unsigned reverb = 40, chorus = 0;
    int pitch = 0;               // Tuning, 1/1000 semitones
    Controls controls;
    unsigned portamentoTime = 0;
};

struct DrumState {
    bool present;
    unsigned level, reverb, chorus;
    int pan;
};

// Scales by key or velocity, with 0x100 as unity.
struct Scaling {
    static unsigned key(const Tables &t, unsigned curve, unsigned amount) {
        int steps = int(amount) - 64;
        if (!steps) return 0x100;
        if (steps < 0) {
            steps = -steps;
            curve = curve ? 256 - curve : 255;
        }
        const int distance = int(curve) - 128;
        if (!distance) return 0x100;
        const int offset = int(t.share(steps) * std::abs(distance) * 2 >> 8);
        return t.timeFactor(unsigned(128 + (distance < 0 ? -offset : offset)));
    }
    static unsigned velocity(const Tables &t, unsigned value, unsigned amount) {
        const int steps = int(amount) - 64;
        if (!steps) return 0x100;
        constexpr unsigned full = 0x1fc0;
        const unsigned drop = (127 - value) * t.share(unsigned(std::abs(steps)));
        if (steps < 0) return drop > 0x1f40 ? 4 : (full - drop) * 0x810 >> 16;
        return full - drop <= 0x20 ? 0xffff : 0x1fc000 / (full - drop);
    }
    static unsigned apply(unsigned time, unsigned factor) {
        const unsigned long long product = 1ull * time * factor;
        return product >> 16 >= 0xff ? 0xffff : unsigned(product >> 8);
    }
};

// Progress through one envelope segment, in 1/65536 of its length.
struct Segment {
    unsigned phase = 0, carry = 0;
    bool done() const { return phase == 0xffff; }
    void restart() { phase = 0; }
    void step(unsigned increment, unsigned ticks) {
        const unsigned long long sum = 1ull * (ticks + carry) * increment + phase;
        carry = 0;
        if (sum > 0xffff) {
            // Unused time counts towards the next segment.
            carry = increment ? unsigned((sum - 0xffff) / increment) : 0;
            phase = 0xffff;
        } else {
            phase = unsigned(sum);
        }
    }
};

struct LFO {
    int amplitude = 0, filter = 0, pitch = 0;       // Full depth
    int nowAmplitude = 0, nowFilter = 0, nowPitch = 0; // After delay and fade
    unsigned rate = 0, shape = 0, phase = 0;
    unsigned delayStep = 0, fadeStep = 0, delay = 0, fade = 0;
    int random = 0, slewed = 0, value = 0, speed = 0;

    template<class Random>
    void start(const Tables &t, unsigned wave, unsigned speed, unsigned wait, unsigned rise, Random &&next) {
        phase = (wave & 0xc0) << 8;
        shape = t.lfoShape(wave & 15);
        rate = speed & 127;
        // The top bit of the delay time holds the LFO until the key is released.
        delayStep = wait & 128 ? 0 : t.lfoTime(wait);
        fadeStep = t.lfoTime(rise & 127);
        delay = fade = 0;
        nowAmplitude = nowFilter = nowPitch = value = 0;
        random = slewed = wrap(next());
    }
    void release() { if (!delayStep) delayStep = 0xffff; }

    static int scale(int depth, unsigned amount) {
        const int x = int(unsigned(std::abs(depth)) * 1ull * amount >> 16);
        return depth < 0 ? -x : x;
    }
    static int16_t wrap(unsigned x) { return static_cast<int16_t>(x & 0xffff); }

    template<class Random>
    void step(const Tables &t, unsigned ticks, Random &&next) {
        if (delay != 0xffff) delay = std::min(0xffffu, delay + delayStep * ticks);
        if (delay == 0xffff) {
            if (fade != 0xffff) {
                fade = std::min(0xffffu, fade + fadeStep * ticks);
                nowAmplitude = scale(amplitude, fade);
                nowFilter = scale(filter, fade);
                nowPitch = scale(pitch, fade);
            } else {
                nowAmplitude = amplitude;
                nowFilter = filter;
                nowPitch = pitch;
            }
        }
        const unsigned step = unsigned(clamp(int(t.lfoRate(rate)) + speed, 0, 0x28f6));
        const uint64_t position = phase + uint64_t(step) * ticks * (shape < 8 ? 1 : 2);
        phase = position & 0xffff;
        const int centered = int(phase) - 0x8000;
        switch (shape) {
            case 0: {
                const unsigned x = unsigned(std::abs(centered));
                const int a = int(t.sine(x >> 8)), b = int(t.sine(std::min(128u, (x >> 8) + 1)));
                const int y = (a * 256 + (b - a) * int(x & 255)) >> 1;
                value = phase > 0x8000 ? -y : y;
                break;
            }
            case 2: value = phase < 0x8000 ? 0x7fff : -0x7fff; break;
            case 4: value = centered; break;
            case 6: {
                const int x = std::abs(std::abs(centered) - 0x4000);
                // The second half repeats the ramp of the first without its sign.
                value = !centered ? 0 : wrap(centered < 0 ? unsigned(x ? 0x8000 - 2 * x : 0x7fff) : unsigned(2 * x));
                break;
            }
            default:
                // A delayed update may cross several sample-and-hold
                // boundaries. Consume each draw, retaining only the last.
                for (auto cycles = position >> 16; cycles; --cycles) random = wrap(next());
                if (shape == 8) {
                    slewed = random;
                } else {
                    slewed += clamp(random - slewed, -0x50, 0x50);
                }
                value = slewed;
        }
    }

    // Depths add before the waveform is applied.
    static int mix(int depth, int extra, int wave, int cap) {
        const int total = clamp(depth + extra, -cap, cap);
        const unsigned product = unsigned(std::abs(total)) * ((2u * unsigned(std::abs(wave))) & 0xffff);
        const int y = int((product + 0x8000) >> 16);
        return (total < 0) != (wave < 0) ? -y : y;
    }
};

// Control program of one partial. It runs once per tick and drives the ramps
// of the wave generator, in the units of the hardware registers.
struct Partial {
    static constexpr unsigned hold = 0xff00;
    enum Stage : uint8_t { waiting, first, second, third, fourth, sustaining, releasing, dead };

    Parameters p{};
    Common common{};
    unsigned key = 60, noteVelocity = 127, levelVelocity = 127, filterVelocity = 127;
    unsigned trackedKey = 60; // After transposition and key follow
    int pitch = 0, root = 0, loopRoot = 0;
    uint8_t sampleLevel = 0;
    PartState part;
    DrumState drum{false, 127, 127, 127, 64};
    LFO lfo[2];
    bool released = false;
    bool triggered = false; // The delay has passed and the partial has a pitch.

    // Amplitude
    Stage stage = first;
    unsigned waitStep = 0, waited = 0;
    Segment amplitude;
    unsigned levels[5]{}, fromLevel = 0, toLevel = 0, segment = 0;
    unsigned ampKey = 0x100, ampReleaseKey = 0x100, ampAttackVelocity = 0x100, ampVelocity = 0x100;
    unsigned envelope = 0, envelopeCommand = 0;
    unsigned gain = 0, gainCommand = 0;
    unsigned fade = 0xffff; // Rises in 8 ticks when a mono note glides from a held key

    // Filter
    bool bypass = false;
    Stage filterStage = first;
    Segment filterPhase;
    int cutoffs[6]{}, fromCutoff = 0, toCutoff = 0, cutoffNow = 0;
    unsigned filterSegment = 0, dampingMinimum = 0, damping = 64, filterMode = 1;
    unsigned filterKey = 0x100, filterReleaseKey = 0x100, filterAttackVelocity = 0x100, filterVelocityScale = 0x100;
    unsigned cutoff = 0, cutoffCommand = 0, initialCutoff = 0;

    // Pitch
    Stage pitchStage = first;
    Segment pitchPhase;
    int pitches[6]{}, fromPitch = 0, toPitch = 0, pitchNow = 0, pitchFinal = 0;
    unsigned pitchSteps[5]{}, pitchStep = 0;
    int source = -1, glide = 0; // Portamento
    int spread = 0;             // Random part of the pitch
    unsigned increment = 0;

    // Position and sends
    int panNow = 64;
    bool fixedPan = false;
    unsigned panLeft = 0, panRight = 0, reverb = 0, chorus = 0;

    bool alive() const { return stage != dead; }

    template<class Random>
    void start(const Tables &t, const ControlROM &rom, Random &&next, const Partial *const *partner) {
        startLFOs(t, next, partner);
        startAmplitude(t, rom);
        startPan(t, next);
        gain = fade ? volume(t) : 0;
        gainCommand = (gain & 0xff00) | (fade ? 0xba : 0xb4);
        startFilter(t, rom);
        startPitch(t, rom, next);
        waited = 0;
        const unsigned wait = p[0] & 128 ? 0 : (t.time(p[0]) + 4) >> 3;
        waitStep = wait ? 0xffff / wait : 0;
        triggered = !(p[0] & 128) && !wait;
        stage = triggered ? first : waiting;
        if (!triggered) {
            envelopeCommand = 0xb6;
            amplitude.restart();
        }
    }

    // Continue the partial of the key that a mono part glides from. The new
    // sample and pitch take over, and all envelopes and vibratos go on.
    void glideFrom(const Tables &t, const Partial &old) {
        const Partial fresh = *this;
        *this = old;
        const int shift = fresh.pitch - fresh.spread - (old.pitch - old.spread);
        for (int *x : {&pitches[0], &pitches[1], &pitches[2], &pitches[3], &pitches[4], &pitches[5],
                       &fromPitch, &toPitch, &pitchNow})
            *x = std::max(0, *x + shift);
        pitch = old.pitch + shift;
        key = fresh.key;
        trackedKey = fresh.trackedKey;
        source = fresh.source;
        root = fresh.root;
        loopRoot = fresh.loopRoot;
        sampleLevel = fresh.sampleLevel;
        part = fresh.part;
        // The pitch moves on from where it is, unless CC84 names a key.
        glide = source < 0 ? old.glide - shift : source * 1000 - pitch;
        if (!old.glide) glide = slide(t, 1);
        pitchFinal = std::max(0, pitchFinal - old.glide + shift + glide);
        increment = t.increment(pitchFinal - root);
    }
    void fadeIn() {
        fade = gain = 0;
        gainCommand = 0xb4;
        envelopeCommand = (envelope & 0xff00) | 0xaf;
        initialCutoff = cutoff;
    }

    // One pass of the control program, after `ticks` periods of 8 ms. The ramp
    // arguments are values read from the chip.
    template<class Random>
    void tick(const Tables &t, unsigned ticks, Random &&next, unsigned rampVolume, unsigned rampEnvelope,
              unsigned rampCutoff, const Partial *const *partner) {
        if (gainCommand != hold) gain = 2 * rampVolume;
        if (envelopeCommand != hold) envelope = 2 * rampEnvelope;
        if (cutoffCommand != hold) cutoff = 2 * rampCutoff;
        if (released && stage < releasing) release();
        if (stage == dead) return;
        refreshVibrato(t);

        for (unsigned i = 0; i < 2; ++i) {
            if (partner[i]) {
                copyWave(lfo[i], partner[i]->lfo[i]);
                continue;
            }
            lfo[i].step(t, ticks, next);
        }
        if (stage == waiting) {
            waited += waitStep * ticks;
            if (waited > 0xffff) {
                stage = first;
                triggered = true;
            }
            return;
        }
        stepAmplitude(t, ticks);
        if (stage == dead) return;
        if (!bypass) {
            advanceFilter();
            stepFilter(t, ticks);
        }
        advancePitch();
        stepPitch(t, ticks);
        stepVolume(t, ticks);
        stepPan(t);
    }

    // The sample reached its loop, which has its own tuning.
    void enterLoop(const Tables &t) {
        root = loopRoot;
        increment = t.increment(pitchFinal - root);
    }

private:
    static int modified(int value, int offset) { return clamp(value + 2 * offset, 0, 127); }

    void release() {
        if (stage == waiting) {
            // A partial that waits for key-off starts now; a delayed one is dropped.
            if (waitStep) { stage = dead; return; }
            stage = first;
            triggered = true;
            return;
        }
        stage = releasing;
        fromLevel = envelope >> 8;
        toLevel = 0;
        segment = 4;
        amplitude = {};
        filterStage = pitchStage = releasing;
        filterPhase = {};
        filterSegment = 4;
        fromCutoff = cutoffNow;
        toCutoff = cutoffs[5];
        fromPitch = pitchNow;
        toPitch = pitches[5];
        pitchStep = pitchSteps[4];
        pitchPhase = {};
        for (auto &osc : lfo) osc.release();
    }

    // LFOs

    static void copyWave(LFO &to, const LFO &from) {
        const LFO own = to;
        to = from;
        to.amplitude = own.amplitude;
        to.filter = own.filter;
        to.pitch = own.pitch;
        const unsigned amount = to.delay == 0xffff ? to.fade : 0;
        const auto scaled = [amount](int depth) { return amount == 0xffff ? depth : LFO::scale(depth, amount); };
        to.nowAmplitude = scaled(to.amplitude);
        to.nowFilter = scaled(to.filter);
        to.nowPitch = scaled(to.pitch);
    }

public:
    // Vibrato depth and rate follow the part while the partial sounds.
    void refreshVibrato(const Tables &t) {
        const auto depth = [&t](unsigned x) {
            const int y = int(t.pitchDepth(x & 127));
            return x & 128 ? -y : y;
        };
        const int change = p[14] & 128 ? -part.tone[1] : part.tone[1];
        lfo[0].pitch = depth((p[14] & 128) | unsigned(modified(p[14] & 127, change)));
        lfo[1].pitch = depth(p[15]);
        lfo[0].rate = unsigned(clamp((common[15] & 127) + part.tone[0], 0, 127));
        for (unsigned i = 0; i < 2; ++i) lfo[i].speed = part.controls.lfo[i].rate;
    }

private:
    template<class Random>
    void startLFOs(const Tables &t, Random &&next, const Partial *const *partner) {
        for (unsigned i = 0; i < 2; ++i) {
            const auto signedByte = [](unsigned x) { return x & 128 ? -int(x & 127) : int(x); };
            lfo[i].amplitude = signedByte(p[72 + i]) * 256;
            const int f = int(t.filterDepth(p[42 + i] & 127));
            lfo[i].filter = p[42 + i] & 128 ? -f : f;
        }
        const unsigned wait = common[16] & 128 ? common[16] : unsigned(modified(common[16], part.tone[7]));
        lfo[0].start(t, common[14], common[15], wait, common[17], next);
        lfo[1].start(t, p[4], p[5], p[6], p[7], next);
        refreshVibrato(t);
        for (unsigned i = 0; i < 2; ++i) {
            if (partner[i]) copyWave(lfo[i], partner[i]->lfo[i]);
            else lfo[i].step(t, 1, next);
        }
    }

    // Amplitude envelope

    void startAmplitude(const Tables &t, const ControlROM &rom) {
        int acc = 255;
        const auto drop = [&](unsigned amount) { acc = std::max(1, acc - int(amount)); };
        drop(t.attenuation(p[69]));
        const int bias = int(p[71]) - 64, distance = int(rom.keyCurve(0, p[70], key)) - 128;
        const unsigned change = t.keyLevel(t.share(unsigned(std::abs(bias))) * unsigned(std::abs(distance)) * 2 >> 8);
        if ((bias < 0) == (distance < 0)) acc = std::min(255, acc + int(change));
        else drop(change);
        drop(t.attenuation(levelVelocity));
        drop(t.attenuation(sampleLevel));
        drop(t.attenuation(common[12]));
        for (unsigned i = 0; i < 4; ++i)
            levels[i] = t.level(unsigned(std::max(0, acc - int(t.attenuation(p[74 + i])))));
        levels[4] = 0;

        ampKey = Scaling::key(t, rom.keyCurve(1, p[85], key), p[87]);
        ampReleaseKey = Scaling::key(t, rom.keyCurve(2, p[86], key), p[88]);
        ampAttackVelocity = Scaling::velocity(t, levelVelocity, p[89]);
        ampVelocity = Scaling::velocity(t, levelVelocity, p[90]);
        stage = first;
        amplitude = {};
        fromLevel = envelope = 0;
        toLevel = levels[0];
        segment = 0;
        renderAmplitude(t, 1);
        if ((envelopeCommand & 255) == 0xaf) envelopeCommand = (envelopeCommand & 0xff00) | 0xba;
    }

    unsigned segmentTicks(const Tables &t, unsigned base, unsigned index, unsigned keyScale, unsigned releaseKey,
                          unsigned attackVelocity, unsigned otherVelocity) const {
        const int offset = index < 2 ? part.tone[4] : index < 4 ? part.tone[5] : part.tone[6];
        const unsigned time = t.time(unsigned(modified(p[base + index] & 127, offset)));
        return Scaling::apply(Scaling::apply(time, index == 4 ? releaseKey : keyScale),
                              index < 2 ? attackVelocity : otherVelocity);
    }

    void stepAmplitude(const Tables &t, unsigned ticks) {
        if (amplitude.done()) {
            amplitude.restart();
            stage = static_cast<Stage>(stage + 1);
            if (stage >= second && stage <= fourth) {
                segment = stage - 1u;
                fromLevel = toLevel;
                toLevel = levels[segment];
            } else if (stage > sustaining) {
                stage = dead;
                return;
            }
        }
        if (stage == sustaining) {
            amplitude.carry = 0;
            envelope = toLevel << 8;
            envelopeCommand = hold;
            if (!toLevel) stage = dead;
            return;
        }
        if (stage == releasing && !envelope) {
            stage = dead;
            return;
        }
        renderAmplitude(t, ticks);
    }

    void renderAmplitude(const Tables &t, unsigned ticks) {
        const unsigned time = segmentTicks(t, 78, segment, ampKey, ampReleaseKey, ampAttackVelocity, ampVelocity);
        const unsigned old = envelope;
        if (!time) {
            envelope = toLevel << 8;
            envelopeCommand = envelope | 0xaf;
            amplitude.phase = 0xffff;
            return;
        }
        unsigned exponent = 7;
        if (time <= 8) {
            exponent = t.shortRate(time);
            amplitude.phase = 0xffff;
            envelope = toLevel << 8;
        } else {
            amplitude.step(0x80000 / time, ticks);
            const unsigned a = fromLevel << 8, b = toLevel << 8;
            const unsigned size = b < a ? a - b : b - a;
            if (amplitude.done()) {
                envelope = b;
            } else if (p[78 + segment] & 128) {
                const unsigned part = unsigned(1ull * size * amplitude.phase >> 16);
                envelope = b < a ? a - part : a + part;
            } else {
                const unsigned rest = t.curve(0xffff - amplitude.phase);
                envelope = b < a ? b + unsigned(1ull * size * rest >> 16)
                                 : a + unsigned(1ull * size * (0xffff - rest) >> 16);
            }
        }
        envelopeCommand = ramp(t, old, envelope, exponent, 0xff00);
    }

    // Reach the value within one tick: a target byte, and a rate with a
    // 4-bit exponent and a 4-bit mantissa taken from the distance.
    static unsigned ramp(const Tables &t, unsigned from, unsigned to, unsigned exponent, unsigned cap) {
        if (from == to) return hold;
        unsigned target = to & 0xff00, distance = from - to;
        if (to > from) {
            distance = to - from;
            if (target == (from & 0xff00)) target = std::min(cap, target + 0x100);
        }
        const unsigned rate = encode(t, distance, exponent);
        return rate ? target | rate : hold;
    }
    static unsigned encode(const Tables &t, unsigned distance, unsigned exponent) {
        for (;;) {
            const bool carry = distance & 0x8000;
            distance = (distance << 1) & 0xffff;
            if (carry) break;
            if (!exponent--) {
                exponent = 0;
                distance >>= 1;
                break;
            }
        }
        return (((distance >> 11) + 1) >> 1) | t.rateExponent(exponent);
    }

    // Volume, tremolo, position and sends

    unsigned volume(const Tables &) const {
        unsigned x = part.expression * part.volume * part.masterVolume >> 6 & 0xffff;
        if (drum.present) {
            x = x * drum.level >> 7 & 0xffff;
            x = unsigned(2ull * x * 0x830e >> 16);
        } else {
            x = unsigned(2ull * x * 0x8208 >> 16);
        }
        if (!x) return 0;
        x = unsigned(std::max(0, int(x) + part.controls.amplitude)) & 0xffff;
        for (unsigned i = 0; i < 2; ++i) {
            const auto &osc = lfo[i];
            const int total = clamp(osc.nowAmplitude + part.controls.lfo[i].amplitude, -0x7f00, 0x7f00);
            const unsigned product = unsigned(std::abs(total)) * unsigned(std::abs(osc.value)) * 2u;
            const int y = int((product + 0xffffu) >> 16);
            x = unsigned(std::max(0, int(x) + ((total < 0) != (osc.value < 0) ? -y : y))) & 0xffff;
        }
        x = unsigned(1ull * x * x >> 16) * 0x208;
        return x >> 16 >= 0xff ? 0xffff : x >> 8;
    }

    void stepVolume(const Tables &t, unsigned ticks) {
        const unsigned old = gain;
        fade = std::min(0xffffu, fade + 0x2000 * ticks);
        gain = unsigned(1ull * volume(t) * fade >> 16);
        const unsigned size = gain > old ? gain - old : old - gain;
        gainCommand = size > 0x10 ? (gain & 0xff00) | 0xb4 : hold;
    }

    int panTarget() const {
        int x = clamp(p[9] + part.pan - 64, 0, 127);
        // Order matters at the limits.
        if (drum.present) x = clamp(p[9] + clamp(part.pan + drum.pan - 64, 0, 127) - 64, 0, 127);
        return part.masterPan ? clamp(x + part.masterPan - 64, 0, 127) : x;
    }
    void place(const Tables &t) {
        panLeft = t.pan(unsigned(128 - panNow));
        panRight = t.pan(unsigned(panNow));
    }
    template<class Random>
    void startPan(const Tables &t, Random &&next) {
        fixedPan = !part.pan || (drum.present && !drum.pan);
        panNow = fixedPan ? (next() >> 9) & 127 : panTarget();
        place(t);
        reverb = send(part.reverb, drum.reverb);
        chorus = send(part.chorus, drum.chorus);
    }
    unsigned send(unsigned amount, unsigned scale) const {
        return drum.present ? (2 * amount * scale + 255) >> 8 : amount;
    }
    static unsigned approach(unsigned x, unsigned target) {
        return x < target ? x + 1 : x > target ? x - 1 : x;
    }
    void stepPan(const Tables &t) {
        if (!fixedPan) {
            panNow = int(approach(unsigned(panNow), unsigned(panTarget())));
            place(t);
        }
        reverb = approach(reverb, send(part.reverb, drum.reverb));
        chorus = approach(chorus, send(part.chorus, drum.chorus));
    }

    // Filter envelope

    int baseCutoff() const {
        const int x = part.tone[2];
        // Bit 2 of the switches lifts the limit on brightening.
        return clamp(p[37] + (x > 16 && !(p[8] & 4) ? 16 : p[8] & 4 && x > 0 ? 0 : x), 0, 127);
    }
    static int addCutoff(int envelope, int base) {
        const int x = envelope + base * 256;
        return clamp(x, 0, 0x7fff);
    }
    unsigned dampingTarget() const {
        const int x = int(p[38]) - 2 * part.tone[3];
        return x < 0 ? 0 : std::min(unsigned(x), dampingMinimum);
    }

    void startFilter(const Tables &t, const ControlROM &rom) {
        bypass = p[39] >= 2;
        filterMode = std::min<unsigned>(p[39], 1) << 1 | 1;
        if (bypass) {
            filterMode = 3;
            damping = 64;
            cutoff = initialCutoff = cutoffCommand = 0;
            return;
        }
        const int amount = int(p[41]) - 64;
        const int curve = int(rom.cutoffKey(p[40], key)) - 0x4000;
        int x = int(1ull * unsigned(std::abs(curve)) * t.cutoffKey(unsigned(std::abs(amount))) >> 8 & 0xffff);
        cutoffs[0] = LFO::wrap(unsigned((amount < 0) != (curve < 0) ? -x : x));

        const int sensitivity = int(p[61]) - 64;
        int response = 0x7fff;
        if (sensitivity) {
            response -= int((127 - filterVelocity) * t.cutoffVelocity(unsigned(std::abs(sensitivity))) & 0xffff);
            if (sensitivity < 0) response = -response;
        }
        const unsigned range = t.filterRange(p[44]);
        int highest = cutoffs[0];
        for (unsigned i = 0; i < 5; ++i) {
            const int level = int(p[45 + i]) - 64;
            const unsigned long long scaled = 2ull * unsigned(std::abs(response)) * range >> 16;
            const int y = int(2 * scaled * t.amount(unsigned(std::abs(level))) >> 8 & 0xffff);
            cutoffs[i + 1] = clamp(cutoffs[0] + ((level < 0) != (response < 0) ? -y : y), -0x7fff, 0x7fff);
            highest = std::max(highest, cutoffs[i + 1]);
        }
        const int peak = std::min(0x7fff, addCutoff(highest, baseCutoff()) + 255) >> 8;
        const unsigned open = std::min(0xff00u, 2 * t.cutoffStep(unsigned(peak)) + 255) >> 8;
        dampingMinimum = t.dampingLimit(open);
        damping = dampingTarget();

        filterKey = Scaling::key(t, rom.keyCurve(4, p[57], key), p[59]);
        filterReleaseKey = Scaling::key(t, rom.keyCurve(5, p[58], key), p[60]);
        filterAttackVelocity = Scaling::velocity(t, filterVelocity, p[62]);
        filterVelocityScale = Scaling::velocity(t, filterVelocity, p[63]);
        filterStage = first;
        filterPhase = {};
        filterSegment = 0;
        fromCutoff = cutoffNow = cutoffs[0];
        toCutoff = cutoffs[1];
        cutoff = 0;
        renderCutoff(t, 0);
        initialCutoff = cutoff;
        stepFilter(t, 1);
    }

    void advanceFilter() {
        if (!filterPhase.done()) return;
        filterPhase.restart();
        // The last segment holds its target, like the sustained level.
        filterStage = filterStage < sustaining ? static_cast<Stage>(filterStage + 1) : sustaining;
        if (filterStage >= second && filterStage <= fourth) {
            filterSegment = filterStage - 1u;
            fromCutoff = toCutoff;
            toCutoff = cutoffs[filterSegment + 1];
        }
    }

    void stepFilter(const Tables &t, unsigned ticks) {
        if (filterStage == sustaining) {
            filterPhase.carry = 0;
            cutoffNow = toCutoff;
            renderCutoff(t, 8);
            return;
        }
        const unsigned time = segmentTicks(t, 50, filterSegment, filterKey, filterReleaseKey,
                                           filterAttackVelocity, filterVelocityScale);
        unsigned speed = time;
        if (time <= 8) {
            filterPhase.phase = 0xffff;
            cutoffNow = toCutoff;
        } else {
            speed = 8;
            filterPhase.step(0x80000 / time, ticks);
            const int size = std::min(0x7fff, std::abs(toCutoff - fromCutoff));
            const int part = int(1ll * size * filterPhase.phase >> 16);
            cutoffNow = filterPhase.done() ? toCutoff : fromCutoff + (toCutoff < fromCutoff ? -part : part);
        }
        renderCutoff(t, speed);
    }

    // The time selects the slope; 0 jumps.
    void renderCutoff(const Tables &t, unsigned time) {
        int x = addCutoff(cutoffNow, baseCutoff());
        x = clamp(x + part.controls.cutoff, 0, 0x7fff);
        for (unsigned i = 0; i < 2; ++i)
            x = clamp(x + LFO::mix(lfo[i].nowFilter, part.controls.lfo[i].filter, lfo[i].value, 0x1800), 0, 0x7fff);

        const unsigned target = dampingTarget();
        if (target != damping) {
            damping = std::min(approach(damping, target),
                               t.dampingLimit(std::min(0xff00u, cutoff + 255) >> 8));
        }
        damping = std::max(8u, damping);
        const unsigned cap = std::min(0xe600u, t.cutoffLimit(damping) << 8);
        const unsigned old = cutoff;
        cutoff = std::min(cap, t.cutoff(unsigned(x)));
        if (!time) {
            cutoffCommand = (cutoff & 0xff00) | 0xaf;
            return;
        }
        cutoffCommand = ramp(t, old, cutoff, t.shortRate(time), cap & 0xff00);
    }

    // Pitch

    template<class Random>
    void startPitch(const Tables &t, const ControlROM &rom, Random &&next) {
        const auto above = [](int x) { return std::max(0, x); };
        const auto spread = [&](unsigned amount) {
            const int r = int8_t(next() >> 8 & 255);
            const int x = int((unsigned(std::abs(r)) * amount + 128) >> 8) * 10;
            return r < 0 ? -x : x;
        };
        if (common[19]) pitch = above(pitch + int(rom.pitchCurve(common[19], trackedKey)) - 0x8000);
        pitch = above(pitch + (int(p[11]) - 64) * 10);
        this->spread = spread(p[12]);
        pitch = above(pitch + this->spread);
        glide = source < 0 ? 0 : source * 1000 - pitch;

        const int sensitivity = int(p[34]) - 64;
        unsigned range = t.pitchRange(p[16]);
        if (sensitivity) {
            const unsigned steps = unsigned(std::abs(sensitivity));
            range = (((t.pitchBase(steps) + noteVelocity * t.pitchSlope(steps)) & 0xffff) * range + 0x8000) >> 16;
        }
        const auto level = [&](unsigned x) {
            int steps = int(x) - 64;
            if (sensitivity < 0) steps = -steps;
            const int y = int(2ull * range * t.amount(unsigned(std::abs(steps))) >> 8 & 0xffff);
            return above(pitch + (steps < 0 ? -y : y));
        };
        for (unsigned i = 0; i < 4; ++i) pitches[i] = level(p[18 + i]);
        pitches[4] = pitch;
        pitches[5] = level(p[22]);
        pitches[0] = above(pitches[0] + spread(p[17]));

        const unsigned keyScale = Scaling::key(t, rom.keyCurve(6, p[30] & 15, key), p[32]);
        const unsigned releaseKey = Scaling::key(t, rom.keyCurve(7, p[31], key), p[33]);
        const unsigned velocity = Scaling::velocity(t, noteVelocity, p[35]);
        for (unsigned i = 0; i < 5; ++i) {
            const unsigned time = Scaling::apply(Scaling::apply(t.time(p[23 + i] & 127), i == 4 ? releaseKey : keyScale), velocity);
            pitchSteps[i] = time <= 8 ? 0xffff : 0x80000 / time;
        }
        pitchStage = first;
        pitchPhase = {};
        fromPitch = pitchNow = pitches[0];
        toPitch = pitches[1];
        pitchStep = pitchSteps[0];
        stepPitch(t, 1);
    }

    void advancePitch() {
        if (!pitchPhase.done()) return;
        pitchPhase.restart();
        pitchStage = pitchStage < sustaining ? static_cast<Stage>(pitchStage + 1) : sustaining;
        if (pitchStage >= second && pitchStage <= fourth) {
            fromPitch = toPitch;
            toPitch = pitches[pitchStage];
            pitchStep = pitchSteps[pitchStage - 1];
        }
    }

    int slide(const Tables &t, unsigned ticks) const {
        const int step = int(t.portamento(part.portamentoTime) * ticks);
        return glide < 0 ? std::min(0, glide + step) : std::max(0, glide - step);
    }

    void stepPitch(const Tables &t, unsigned ticks) {
        if (pitchStage == sustaining) {
            pitchPhase.carry = 0;
            pitchNow = toPitch;
        } else {
            pitchPhase.step(pitchStep, ticks);
            const int part = int(1ll * std::abs(toPitch - fromPitch) * pitchPhase.phase >> 16);
            pitchNow = fromPitch + (toPitch < fromPitch ? -part : part);
        }
        int x = pitchNow;
        x = clamp(x + part.controls.pitch, 0, 0x1f018);
        for (unsigned i = 0; i < 2; ++i)
            x = std::max(0, x + LFO::mix(lfo[i].nowPitch, part.controls.lfo[i].pitch, lfo[i].value, 0x1770));
        x = std::max(0, x + part.pitch);
        if (glide) {
            glide = slide(t, ticks);
            x += glide;
        }
        pitchFinal = x;
        increment = t.increment(x - root);
    }
};

} // namespace x68sc
