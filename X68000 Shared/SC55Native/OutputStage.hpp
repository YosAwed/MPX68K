#pragma once

#include "Stereo.hpp"

namespace x68sc {

// Approximate the mk1 output path at the host's 64 kHz render rate.
// Service notes, main board: IC7 -> IC9 A/B -> IC12 A/B.
// Component values and exact DAC clock have not been calibrated on hardware.
class OutputStage {
    struct LowPass {
        double b, a1, a2, z1 = 0, z2 = 0;

        explicit LowPass(double q) {
            const double k = std::tan(pi * 14000.0 / sampleRate);
            const double norm = 1 / (1 + k/q + k*k);
            b = k*k * norm;
            a1 = 2 * (k*k - 1) * norm;
            a2 = (1 - k/q + k*k) * norm;
        }

        double process(double x) {
            const double y = b*x + z1;
            z1 = 2*b*x - a1*y + z2;
            z2 = b*x - a2*y;
            if (std::fabs(z1) + std::fabs(z2) < 1e-18) z1 = z2 = 0;
            return y;
        }
    };

    struct Channel {
        // Fourth-order Butterworth approximation plus AC coupling.
        LowPass first{0.5411961}, second{1.3065630};
        double dc = 0;
        float process(float x) {
            constexpr double coupling = 1 - 0.9995092466; // 5 Hz at 64 kHz
            const double filtered = second.process(first.process(x));
            const double y = filtered - dc;
            dc += coupling * y;
            if (std::fabs(dc) < 1e-15) dc = 0;
            return limit(static_cast<float>(y), -1, 1);
        }
    };
    Channel left, right;
    // Dry mk1 reference renders change in steps of 2/32768 before AC coupling.
    // Approximate the measured low-level spectrum with deterministic
    // triangular dither. Share it across channels to preserve mono and
    // taper below one step so silent channels remain exactly silent.
    uint32_t state = 1;
    float randomUnit() {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) * (1.f / 16777216);
    }
public:
    static float quantize(float x, float dither = 0) {
        return limit(std::round(x * 16384 + dither), -16384, 16383) / 16384;
    }
    Stereo process(Stereo mix) {
        float noise = randomUnit();
        noise -= randomUnit();
        auto convert = [noise](float x) {
            return quantize(x, noise * std::min(1.f, std::fabs(x) * 16384));
        };
        return {left.process(convert(mix.left)), right.process(convert(mix.right))};
    }
};
} // namespace x68sc
