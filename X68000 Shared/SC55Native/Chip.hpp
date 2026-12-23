#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace x68sc {

struct Stereo {
    float left = 0, right = 0;
};

// Four-tap windowed-sinc interpolation, tabulated in 1/128 sample steps.
// The curve is fitted to the impulse response of a resampled unit step.
struct Kernel {
    static constexpr unsigned phases = 128;
    std::array<std::array<float, 4>, phases + 1> tap{};

    Kernel() {
        for (unsigned i = 0; i <= phases; ++i) {
            double sum = 0, h[4];
            for (unsigned j = 0; j < 4; ++j) sum += h[j] = shape(double(i) / phases - 2 + j);
            for (unsigned j = 0; j < 4; ++j) tap[i][j] = static_cast<float>(h[j] / sum);
        }
    }

private:
    static double bessel(double x) {
        double sum = 1, term = 1;
        for (int k = 1; k < 40; ++k) sum += term *= (x / (2 * k)) * (x / (2 * k));
        return sum;
    }
    static double shape(double x) {
        constexpr double pi = 3.14159265358979323846, beta = 8.884, width = 0.3498;
        const double t = x / 2;
        if (std::fabs(t) >= 1) return 0;
        const double a = pi * width * x;
        return (std::fabs(a) < 1e-9 ? 1 : std::sin(a) / a) *
               bessel(beta * std::sqrt(1 - t * t)) / bessel(beta);
    }
};

// A 15-bit parameter that slides towards a target. A command holds the target
// in its high byte and the rate in its low byte.
struct Ramp {
    float value = 0, target = 0, rate = 0;
    enum Mode : uint8_t { hold, linear, exponential } mode = hold;
    uint8_t divider = 1;

    void command(uint16_t word) {
        const unsigned r = word & 255, e = r >> 4, m = r & 15;
        target = float((word >> 8) << 7);
        divider = 1;
        if (!r) {
            mode = hold;
        } else if (r < 0xb0) {
            mode = linear;
            rate = e ? std::ldexp(16.f + m, int(e) - 5) : m / 16.f;
        } else {
            mode = exponential;
            rate = std::min(1.f, std::ldexp(1.f, int(r < 0xc0 ? m : 0) - 10));
            if (r >= 0xc0) divider = static_cast<uint8_t>(1 << std::min(6u, 2 * (e - 11)));
        }
    }
    void set(unsigned raw) { value = float(raw & 0x7fff); }
    unsigned read() const { return static_cast<unsigned>(value); }
    float step(unsigned clock) {
        // Steps round towards minus infinity in units of 1/16, so a falling
        // ramp moves one unit faster than a rising one.
        if (mode == linear) {
            if (value < target) value = std::min(target, value + rate);
            else if (value > target) value = std::max(target, value - rate - 1.f / 16);
        } else if (mode == exponential && !(clock & (divider - 1))) {
            value += std::floor((target - value) * rate * 16) / 16;
        }
        return value;
    }
};

// One partial of the wave generator, running at 32 kHz.
struct ChipVoice {
    // The DPCM stream is integrated along the path that is played.
    const int32_t *pool = nullptr;
    uint32_t position = 0, loop = 0, end = 0;
    bool alternating = false, backwards = false, running = false;
    bool passed = false; // Has reached the loop
    uint32_t fraction = 0;
    unsigned pitch = 0;
    int64_t sum = 0;
    float history[4]{};

    Ramp volume, envelope, cutoff;
    float damping = 1, low = 0, band = 0;
    uint8_t filterMode = 1;
    float panLeft = 0, panRight = 0, reverb = 0, chorus = 0;

    struct Output { float left, right, reverb, chorus; };

    void start(const int32_t *data, uint32_t first, uint32_t loopStart, uint32_t last, bool pingpong) {
        pool = data;
        position = first;
        loop = loopStart;
        end = last;
        alternating = pingpong && loopStart < last; // An empty loop has no way back
        backwards = passed = false;
        running = true;
        fraction = 0;
        low = band = 0;
        sum = pool[first];
        for (float &h : history) h = 0;
        push();
        advance();
        advance();
    }
    void push() {
        history[3] = history[2];
        history[2] = history[1];
        history[1] = history[0];
        history[0] = static_cast<float>(sum) * (1.f / 131072);
    }
    void advance() {
        if (!backwards) {
            if (position == end) {
                if (alternating) {
                    backwards = true;
                    sum += pool[position];
                    --position;
                } else {
                    position = loop;
                    sum += pool[position];
                }
            } else {
                sum += pool[++position];
            }
            if (position >= loop) passed = true;
        } else {
            // Both ends of the loop are played twice in a row.
            sum += pool[position];
            if (position-- == loop) backwards = false;
        }
        push();
    }

    Output next(unsigned clock, const Kernel &kernel) {
        const float a = volume.step(clock), b = envelope.step(clock), g = cutoff.step(clock) / 16384.f;
        if (!running) return {0, 0, 0, 0};
        const auto &k = kernel.tap[fraction >> 7];
        const float input = k[0] * history[0] + k[1] * history[1] + k[2] * history[2] + k[3] * history[3];
        for (fraction += pitch; fraction >= 16384; fraction -= 16384) advance();
        // The low-pass output is taken before the integrators are updated.
        const float high = input - low - damping * band;
        const float tone = (filterMode & 2) ? high : low;
        band += g * high;
        low += g * band;
        if (std::fabs(band) < 1e-15f) band = 0;
        const float out = tone * 4 * (a / 32768) * (b / 32768);
        return {out * panLeft, out * panRight, out * reverb, out * chorus};
    }
};

} // namespace x68sc
