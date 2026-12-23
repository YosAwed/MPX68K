#pragma once

#include "Modulation.hpp"

namespace x68sc {

struct Stereo {
    float left = 0, right = 0;
};

struct PanLaw {
    std::array<float, 129> gain{};

    void load(const uint8_t *cpu, size_t bytes) {
        const auto layout = CPULayout::find(cpu, bytes);
        const uint8_t *table = layout ? cpu + 0x6c8f - layout->shift : nullptr;
        if (table && (table[0] || !table[64] || table[128] != 127 ||
                      !std::is_sorted(table, table + 129))) table = nullptr;
        for (unsigned i = 0; i <= 128; ++i)
            gain[i] = table ? table[i] / 127.f : std::sin(i * pi / 256);
    }

    Stereo position(int pan) const {
        const int index = std::max(0, std::min(128, pan));
        return {gain[128-index], gain[index]};
    }
};

// Shared stereo returns. Delay lengths and time/depth conversions are
// approximations, not measured impulse responses of an SC-55.
class StereoEffects {
    static constexpr unsigned mask = 4095;
    using Line = std::array<float, mask + 1>;
    Line chorus{};
    // Series all-pass sections spread the first reflections over time
    // without changing the steady-state energy of the input.
    std::array<Line, 4> diffusion{};
    float diffuse(float input) {
        constexpr unsigned lengths[] = {683, 1129, 1931, 2957};
        for (unsigned i = 0; i < diffusion.size(); ++i) {
            auto &line = diffusion[i];
            const float y = line[(cursor - lengths[i]) & mask] - 0.64f * input;
            const float next = input + 0.64f * y;
            line[cursor] = std::fabs(next) < 1e-20f ? 0 : next;
            input = y;
        }
        return input;
    }
    std::array<Line, 8> hall{};
    std::array<float, 8> damping{}, feedback{};
    std::array<uint8_t, 16> params{};
    std::array<float, 65536> echo{};
    unsigned echoPos = 0, echoTime = 1, character = 4;
    float echoGain = 0, hallLP = 0, chorusLP = 0, hallState = 0, chorusState = 0;
    std::array<unsigned, 8> delays{};
    const std::array<unsigned, 8> lengths{{1429, 1627, 1999, 2269, 2543, 2851, 3163, 3623}};
    unsigned cursor = 0;
    double phase = 0, speed = 0;
    float delay = 0, depth = 0, regeneration = 0, toHall = 0;
    float chorusLevel = 0, hallLevel = 0;

    float tap(float frames) const {
        const unsigned offset = static_cast<unsigned>(frames);
        const unsigned pos = cursor - offset;
        const float a = chorus[pos & mask];
        return a + (frames - offset) * (chorus[(pos - 1) & mask] - a);
    }

public:
    void reset(const ControlROM &rom) {
        cursor = 0;
        phase = 0.055; // Start near the short end of the left delay sweep.
        for (auto &line : diffusion) line.fill(0);
        chorus.fill(0);
        damping.fill(0);
        echo.fill(0);
        echoPos = 0;
        hallState = chorusState = 0;
        for (auto &line : hall) line.fill(0);
        for (unsigned i = 0; i < 16; ++i) params[i] = rom.patch(0x2a + i);
        configure();
    }

    void write(const ControlROM &rom, unsigned start, const uint8_t *bytes, size_t count) {
        if (start >= 16 || count > 16 - start) return;
        for (size_t i = 0; i < count; ++i) {
            const unsigned n = start + i;
            const unsigned value = bytes[i];
            params[n] = value;
            if (n == 0 || n == 8) {
                for (unsigned j = 0; j < (n ? 7u : 6u); ++j)
                    params[n+1+j] = rom.effectPreset(n != 0, value, j);
            }
        }
        configure();
    }

private:
    void configure() {
        // Factory chorus 3 at CC93=100: ~18.2 ms centre delay and
        // opposing slopes of approximately 4.2 ms per second.
        chorusLevel = 1.9f * params[10] / 127.f;
        regeneration = 0.7f * params[11] / 127.f;
        delay = sampleRate * (0.0022f + 0.0002f * params[12]);
        speed = (0.025 + 0.1 * params[13]) / sampleRate;
        depth = std::min(delay * 0.8f, sampleRate * 0.00017f * params[14]);
        toHall = params[15] / 127.f;
        hallLevel = params[3] / 127.f;
        if (character != (params[1] & 7u)) {
            for (auto &line : diffusion) line.fill(0);
            echo.fill(0);
            for (auto &line : hall) line.fill(0);
            damping.fill(0);
            character = params[1] & 7;
        }
        hallLP = std::exp2(-0.5f * (params[2] & 7));
        chorusLP = std::exp2(-0.5f * (params[9] & 7));
        echoTime = 640 + 400 * params[4];
        echoGain = 0.94f * params[5] / 127.f;
        constexpr float size[] = {0.38f, 0.5f, 0.66f, 0.84f, 1.f, 0.74f, 1.f, 1.f};
        const float decay = 0.38f * std::exp2(params[4] / 28.f);
        for (unsigned i = 0; i < hall.size(); ++i) {
            delays[i] = static_cast<unsigned>(lengths[i] * size[character]) | 1u;
            feedback[i] = std::pow(0.001f, delays[i] / (decay * sampleRate));
        }
    }

public:
    Stereo process(float chorusIn, float hallIn) {
        const float sweep = depth * (1 - 4 * std::fabs(static_cast<float>(phase) - 0.5f));
        const float l = tap(delay + sweep);
        const float r = tap(delay - sweep);
        phase += speed;
        if (phase >= 1) phase -= 1;
        chorusState += chorusLP * (chorusIn - chorusState);
        if (std::fabs(chorusState) < 1e-20f) chorusState = 0;
        const float next = chorusState + regeneration * (l + r) * 0.5f;
        chorus[cursor] = std::fabs(next) < 1e-20f ? 0 : next;
        hallIn += (l + r) * 0.5f * chorusLevel * toHall;

        hallState += hallLP * (hallIn - hallState);
        if (std::fabs(hallState) < 1e-20f) hallState = 0;
        hallIn = hallState;
        if (character >= 6) {
            const float tail = echo[(echoPos - echoTime) & 65535];
            const float first = echo[(echoPos - echoTime / 2) & 65535];
            const float write = hallIn + tail * echoGain;
            echo[echoPos] = std::fabs(write) < 1e-20f ? 0 : write;
            echoPos = (echoPos + 1) & 65535;
            cursor = (cursor + 1) & mask;
            return {chorusLevel * l + hallLevel * (character == 7 ? first : tail),
                    chorusLevel * r + hallLevel * tail};
        }

        // Short wall reflections precede the diffuse return.
        echo[echoPos] = hallIn;
        const float earlyL = echo[(echoPos - 1189) & 65535];
        const float earlyR = echo[(echoPos - 1373) & 65535];
        echoPos = (echoPos + 1) & 65535;
        hallIn = diffuse(hallIn);
        // Eight delay lines coupled by an orthogonal Householder reflection.
        float total = 0;
        for (unsigned i = 0; i < hall.size(); ++i) {
            const float sample = hall[i][(cursor - delays[i]) & mask];
            damping[i] += (character == 5 ? 0.78f : 0.49f) * (sample - damping[i]);
            if (std::fabs(damping[i]) < 1e-20f) damping[i] = 0;
            total += damping[i];
        }
        for (unsigned i = 0; i < hall.size(); ++i)
            hall[i][cursor] = hallIn + feedback[i] * (damping[i] - total * 0.25f);
        cursor = (cursor + 1) & mask;
        const auto &d = damping;
        const float left = d[0] + d[2] - d[4] - d[6];
        const float right = d[1] + d[3] - d[5] - d[7];
        return {chorusLevel * l + hallLevel * 0.163f * (left - 0.18f * right + 0.20f * earlyL),
                chorusLevel * r + hallLevel * 0.163f * (right - 0.18f * left + 0.20f * earlyR)};
    }
};

} // namespace x68sc
