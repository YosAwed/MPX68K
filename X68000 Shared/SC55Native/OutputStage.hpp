#pragma once

#include "Chip.hpp"

namespace x68sc {

// Converter and output coupling at twice the rate of the sound chip. The
// chip holds each sample for two frames, but the mk1 converter can
// quantize the two halves differently.
class OutputStage {
    double left = 0, right = 0;

    uint32_t seed = 1;
    float bias = 0;
    float randomUnit() {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) * (1.f / 16777216);
    }

    // The mix has a resolution of 14 bits and a small positive offset.
    static float convert(float x, float shift) {
        constexpr float offset = 1.f / 64, step = 16384;
        const float units = (x + offset) * step;
        const float y = std::floor(units + shift) / step;
        return std::max(-1.f, std::min(1 - 1 / step, y));
    }
    static float couple(float x, double &dc) {
        constexpr double coupling = 1 - 0.9995092466; // 5 Hz
        const double y = x - dc;
        dc += coupling * y;
        return static_cast<float>(y);
    }

public:
    OutputStage() { left = right = 1.0 / 64; }
    Stereo process(Stereo mix, float shift = 0) {
        return {couple(convert(mix.left, shift), left), couple(convert(mix.right, shift), right)};
    }

    Stereo processMk1(Stereo mix, bool second) {
        // Approximate the dry v1.21 captures, in converter steps. The
        // second frame is typically unchanged or one step higher and
        // occasionally two steps higher. Mean rise = .05 + 1.2/3 = .45.
        // Centre the pair around half a step for rounding to nearest.
        // With floor(), a zero mean shift biases quiet signals down.
        // Share the shift across channels independently of the voice RNG.
        const float u = randomUnit();
        if (!second) bias = (u - 0.5f) * 1.025f + (0.5f - 0.225f);
        else bias += 0.05f + u * u * 1.2f;
        // Bypass both noise and truncation for either sign of a tiny tail.
        const auto quantize = [this](float x) {
            return std::fabs(x) * 16384 < 1.f / 64 ? convert(0, 0) : convert(x, bias);
        };
        return {couple(quantize(mix.left), left), couple(quantize(mix.right), right)};
    }
};

// Band-limited conversion between two similar rates. SC-55mkII runs its chip
// at 33.1 kHz, while the host asks for 64 kHz from every model.
class Resampler {
    static constexpr unsigned taps = 24, phases = 256;
    std::vector<float> kernel;
    std::array<Stereo, 2 * taps> history{}; // Two copies, so that reads never wrap
    unsigned at = 0;
    double step = 1, position = 0;

public:
    Resampler() = default;
    explicit Resampler(double inputPerOutput) : step(inputPerOutput) {
        if (!active()) return;
        constexpr double pi = 3.14159265358979323846;
        kernel.resize((phases + 1) * taps);
        for (unsigned p = 0; p <= phases; ++p) {
            double sum = 0;
            for (unsigned k = 0; k < taps; ++k) {
                const double x = double(p) / phases + taps / 2. - 1 - k, w = pi * x / (taps / 2.);
                const double c = 0.94 * pi * x;
                const double window = std::fabs(w) >= pi ? 0 : 0.42 + 0.5 * std::cos(w) + 0.08 * std::cos(2 * w);
                sum += kernel[p * taps + k] = float((std::fabs(c) < 1e-9 ? 1 : std::sin(c) / c) * window);
            }
            for (unsigned k = 0; k < taps; ++k) kernel[p * taps + k] /= float(sum);
        }
    }
    bool active() const { return std::fabs(step - 1) > 1e-9; }
    void reset() {
        history = {};
        at = 0;
        position = 0;
    }
    template<class Input>
    Stereo next(Input &&input) {
        for (position += step; position >= 1; position -= 1) {
            history[at] = history[at + taps] = input();
            at = (at + 1) % taps;
        }
        const double x = position * phases;
        const unsigned p = unsigned(x);
        const float f = float(x - p);
        const float *a = &kernel[p * taps], *b = a + taps;
        Stereo out{};
        for (unsigned k = 0; k < taps; ++k) {
            const float g = a[k] + f * (b[k] - a[k]);
            out.left += g * history[at + k].left;
            out.right += g * history[at + k].right;
        }
        return out;
    }
};
} // namespace x68sc
