#pragma once

#include "Chip.hpp"

namespace x68sc {

// Converter and output coupling at twice the rate of the sound chip. The
// converter holds each sample for two frames.
class OutputStage {
    double left = 0, right = 0;

    // The mix has a resolution of 14 bits and a small positive offset.
    static float convert(float x) {
        constexpr float offset = 1.f / 64, step = 16384;
        const float y = std::floor((x + offset) * step) / step;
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
    Stereo process(Stereo mix) {
        return {couple(convert(mix.left), left), couple(convert(mix.right), right)};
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
