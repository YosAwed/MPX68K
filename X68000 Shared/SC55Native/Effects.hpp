#pragma once

#include "Chip.hpp"
#include "ControlROM.hpp"

namespace x68sc {

// Reverb and chorus at 32 kHz. Both share one circular delay memory: a value
// written at address A is found at A + n, n samples later. Structure, taps and
// scales were derived from impulse responses of single parameters.
class Effects {
    static constexpr unsigned mask = 0x3fff;
    std::array<float, mask + 1> memory{};
    unsigned base = 0;

    // Reverb: a low-pass filter, four all-passes, and two loops in parallel.
    // Each loop is damping, all-pass, delay, all-pass, delay.
    enum Address { a0, a1, a2, a3, a4, a5, tapL0, tapR0, a6, a7, tapL1, tapR1,
                   b0, b1, tapL2, tapR2, b2, b3, tapL3, tapR3, b4, addresses };
    std::array<uint16_t, addresses> at{};
    float inputGain = 0, diffusion = 0, diffusion4 = 0, loopFirst = 0, loopSecond = 0;
    float poleA = 0, gainA = 0, poleB = 0, gainB = 0;
    float reverbState = 0, stateA = 0, stateB = 0;
    Ramp feedback;

    // Chorus: one line, read by two taps that move in opposite directions.
    static constexpr unsigned line = 0x3800;
    unsigned sweepStart = 0, sweepLength = 1, sweepSpeed = 0;
    uint32_t sweep = 0;
    bool returning = false;
    float chorusState = 0;
    // Outputs before the level control. They feed back one sample later.
    float chorusReturn = 0, reverbReturn = 0;

    // Filter coefficients: pole in the high byte, gain in the low byte.
    static float pole(unsigned word) { return int8_t(word >> 8) / 64.f; }
    static float gain(unsigned word) { return int8_t(word & 255) / 64.f; }
    unsigned reverbFilter = 0x3f, chorusFilter = 0x3f;
    unsigned reverbLevel = 0, reverbSend = 0, chorusLevel = 0, chorusFeedback = 0, chorusSend = 0;

    float &cell(unsigned address) { return memory[(base + address) & mask]; }
    static float flush(float x) { return std::fabs(x) < 1e-15f ? 0 : x; }

    // Read the end of the section before it is reused by the next one.
    float allpass(unsigned first, unsigned last, float input, float g) {
        const float delayed = cell(at[last]);
        const float inner = input - g * delayed;
        cell(at[first]) = flush(inner);
        return delayed + g * inner;
    }

public:
    std::array<uint8_t, 16> params{};

    // Slide to the new parameters, once per tick of the control program. A new
    // reverb character or chorus sweep fades out, waits, and starts afresh.
    void tick(const ControlROM &rom) {
        if (reverbMute.active(reverbLevel)) {
            if (reverbMute.done()) startReverb(rom);
        } else {
            slide(reverbLevel, params[3]);
            slide(reverbSend, params[6] / 2u);
            if (!reverbMute.wait()) slideFilter(reverbFilter, rom.effectFilter(params[2]), 2);
        }
        if (chorusMute.active(chorusLevel)) {
            slide(chorusFeedback, 0);
            if (chorusMute.done()) startChorus(rom);
        } else {
            slide(chorusLevel, params[10]);
            slide(chorusFeedback, params[11] / 2u);
            slide(chorusSend, params[15] / 2u);
            if (!chorusMute.wait()) slideFilter(chorusFilter, rom.effectFilter(params[9]), 3);
        }
    }

private:
    struct Mute {
        static constexpr unsigned pause = 34, settle = 2;
        bool fading = false;
        unsigned left = 0;
        // Fade the level to zero and count the pause that follows.
        bool active(unsigned &level) {
            if (!fading) return false;
            if (level) level -= std::min(level, 3u);
            else if (left) --left;
            return true;
        }
        bool done() {
            if (left) return false;
            fading = false;
            left = settle;
            return true;
        }
        bool wait() { return left && --left; }
        void begin() {
            if (!fading) left = pause;
            fading = true;
        }
    };
    Mute reverbMute, chorusMute;

    static void slide(unsigned &value, unsigned target) {
        if (value < target) value = std::min(value + 2, target);
        else value -= std::min(value - target, 3u);
    }
    // The pole changes while the gain is zero.
    static void slideFilter(unsigned &word, unsigned target, unsigned up) {
        const unsigned low = word & 255;
        if ((word ^ target) >> 8) {
            word -= std::min(low, 3u);
            if (!(word & 255)) word = target & 0xff00;
        } else if (low < (target & 255)) {
            word += std::min((target & 255) - low, up);
        } else {
            word -= std::min(low - (target & 255), 3u);
        }
    }

    void setTime(unsigned rate) {
        const unsigned amount = params[1] < 6 ? (params[4] * 0xe3u * 2) >> 8 : params[5] * 2u;
        feedback.command(static_cast<uint16_t>(std::min(amount, 0xbfu) << 8 | rate));
        if (params[1] < 6) return;
        const unsigned time = params[4] * 0x70u, far = time + 0x16;
        const unsigned near = params[1] == 7 ? time / 2 + 0x16 : far;
        for (unsigned i : {tapL0, tapL1, tapL2, tapL3}) at[i] = near & mask;
        for (unsigned i : {tapR0, tapR1, tapR2, tapR3, b4}) at[i] = far & mask;
    }

    void startReverb(const ControlROM &rom) {
        unsigned word[26];
        for (unsigned i = 0; i < 26; ++i) word[i] = rom.effectWord(params[1] & 7, i);
        for (unsigned i = 0; i < addresses; ++i) at[i] = word[i] & mask;
        inputGain = pole(word[21]);
        diffusion = gain(word[21]);
        diffusion4 = gain(word[22]);
        loopSecond = -pole(word[23]);
        loopFirst = gain(word[23]);
        poleA = pole(word[24]);
        gainA = 2 * gain(word[24]);
        poleB = pole(word[25]);
        gainB = 2 * gain(word[25]);
        memoryClear(0, line);
        reverbState = stateA = stateB = reverbReturn = 0;
        setTime(0xba);
        reverbFilter = rom.effectFilter(params[2]) & 0xff00;
        reverbLevel = params[3];
        reverbSend = params[6] / 2u;
    }

    void startChorus(const ControlROM &rom) {
        chorusFilter = rom.effectFilter(params[9]) & 0xff00;
        chorusLevel = params[10];
        chorusFeedback = params[11] / 2u;
        chorusSend = params[15] / 2u;
        sweepStart = line + 2 + 6 * params[12];
        sweepLength = 10 + 10 * params[14];
        sweepSpeed = 10u * params[14] * params[13] / 8;
        sweep = 1u << 14;
        returning = false;
        chorusState = chorusReturn = 0;
        memoryClear(line, mask + 1);
    }

    void memoryClear(unsigned from, unsigned to) {
        for (unsigned i = from; i < to; ++i) cell(i) = 0;
    }

public:
    void reset(const ControlROM &rom) {
        feedback = {};
        reverbMute = chorusMute = {};
        for (unsigned i = 0; i < 16; ++i) params[i] = rom.patch(0x2a + i);
        startReverb(rom);
        startChorus(rom);
        reverbFilter = rom.effectFilter(params[2]);
        chorusFilter = rom.effectFilter(params[9]);
    }

    // Go back to the power-on settings, but let the sound in the memory ring on.
    void restore(const ControlROM &rom) {
        std::array<uint8_t, 16> initial;
        for (unsigned i = 0; i < 16; ++i) initial[i] = rom.patch(0x2a + i);
        write(rom, 0, initial.data(), initial.size());
    }

    void write(const ControlROM &rom, unsigned start, const uint8_t *bytes, size_t count) {
        if (start >= 16 || count > 16 - start) return;
        const auto old = params;
        for (size_t i = 0; i < count; ++i) {
            const unsigned n = start + unsigned(i);
            params[n] = bytes[i];
            if (n == 0 || n == 8)
                for (unsigned j = 0; j < (n ? 7u : 6u); ++j)
                    params[n + 1 + j] = rom.effectPreset(n != 0, bytes[i], j);
        }
        if (old[1] != params[1]) reverbMute.begin();
        else if (old[4] != params[4] || old[5] != params[5]) setTime(0x0a);
        if (!std::equal(old.begin() + 12, old.begin() + 15, params.begin() + 12)) chorusMute.begin();
    }

    Stereo process(float chorusIn, float reverbIn, unsigned clock) {
        // Chorus taps move linearly between two delays, half a cycle apart.
        const uint32_t range = sweepLength << 14;
        const float left = tap(range - sweep), right = tap(sweep - (1u << 14));
        if (!returning) {
            sweep += sweepSpeed;
            const uint32_t top = range + (1u << 14);
            if (sweep >= top) { sweep = 2 * top - sweep; returning = true; }
        } else {
            if (sweep < sweepSpeed) { sweep = sweepSpeed - sweep; returning = false; }
            else sweep -= sweepSpeed;
        }

        const float amount = feedback.step(clock) / 32768.f;
        reverbState = flush(gain(reverbFilter) * (reverbIn + chorusReturn * (chorusSend / 64.f)) +
                            pole(reverbFilter) * reverbState);
        float x = reverbState * inputGain;
        x = allpass(a0, a1, x, diffusion);
        x = allpass(a1, a2, x, diffusion);
        x = allpass(a2, a3, x, diffusion);
        x = allpass(a3, a4, x, diffusion4);

        const float endA = cell(at[b0]), endB = cell(at[b4]);
        stateA = flush(poleA * stateA + gainA * amount * endA);
        stateB = flush(poleB * stateB + gainB * amount * endB);
        float y = allpass(a4, a5, x + stateA, loopFirst);
        cell(at[a5]) = y;
        y = allpass(a6, a7, cell(at[a6]), loopSecond);
        cell(at[a7]) = y;
        y = allpass(b0, b1, x + stateB, loopFirst);
        cell(at[b1]) = y;
        y = allpass(b2, b3, cell(at[b2]), loopSecond);
        cell(at[b3]) = y;

        const Stereo wet{cell(at[tapL0]) + cell(at[tapL1]) + cell(at[tapL2]) + cell(at[tapL3]),
                         cell(at[tapR0]) + cell(at[tapR1]) + cell(at[tapR2]) + cell(at[tapR3])};
        chorusState = flush(gain(chorusFilter) * (chorusIn + chorusReturn * (chorusFeedback / 64.f) +
                                                  reverbReturn * (reverbSend / 64.f)) +
                            pole(chorusFilter) * chorusState);
        cell(line) = chorusState;
        chorusReturn = left;
        reverbReturn = wet.left + wet.right;
        base = (base - 1) & mask;
        const float hall = 2 * reverbLevel / 128.f, mod = 2 * chorusLevel / 128.f;
        return {hall * wet.left + mod * left, hall * wet.right + mod * right};
    }

private:
    float tap(uint32_t position) {
        const unsigned address = sweepStart + (position >> 14);
        const float f = (position & 16383) / 16384.f;
        const float a = cell(address);
        return a + f * (cell(address + 1) - a);
    }
};

} // namespace x68sc
