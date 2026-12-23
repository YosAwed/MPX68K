#pragma once

#include "ControlROM.hpp"
#include <cmath>

namespace x68sc {

// A single decoded partial. The immutable sample pool must outlive playback.
// Supply frame counts after translating the ROM's endpoint conventions.
// Steps are source frames per output frame, including current pitch modulation.
class SamplePlayer {
public:
    bool start(const double *pool, size_t poolSize, size_t offset, size_t frames,
               Loop mode, size_t loopFrames, size_t skip = 0, double baseline = 0) {
        if (!pool || offset > poolSize || frames > poolSize - offset ||
            frames > 0x10000 || skip >= frames) return false;
        if (mode != Loop::once && mode != Loop::alternating && mode != Loop::forward)
            return false;
        if (mode != Loop::once && (!loopFrames || loopFrames > frames)) return false;

        smoothBypass = false;
        pcm = pool + offset;
        origin = baseline;
        count = frames;
        loop = mode;
        first = mode == Loop::once ? 0 : frames - loopFrames;
        // The alternating path visits both endpoints exactly once per period.
        period = mode == Loop::alternating && loopFrames > 1
            ? 2 * (loopFrames - 1) : loopFrames;
        phase = static_cast<double>(skip);
        sustained = false;
        return true;
    }

    // Approximate the source bandwidth of partials with TVF bypassed.
    // The three-tap kernel uses the same wrapped neighbours as the cubic
    // interpolation, so its cutoff follows playback speed through a sweep.
    bool smoothBypass = false;

    bool active() const { return pcm != nullptr; }
    void stop() { pcm = nullptr; }

    // Four-point cubic Hermite interpolation. Address the taps on the
    // playback path so a loop never reads from the next ROM sample.
    float next(double initialStep, double sustainStep) {
        if (!pcm) return 0;
        const double step = sustained ? sustainStep : initialStep;
        if (!std::isfinite(step) || step <= 0 || step > 65536) {
            stop();
            return 0;
        }
        const size_t i = static_cast<size_t>(phase);
        const float t = static_cast<float>(phase - i);
        const float a = tap(i);
        const float b = tap(i + 1);
        const float before = sustained && i == first ? tap(first + period - 1)
                                                     : (i ? tap(i - 1) : a);
        const float after = tap(i + 2);
        const float m0 = (b - before) * 0.5f;
        const float m1 = (after - a) * 0.5f;
        const float delta = b - a;
        float value = a + t * (m0 + t * (3 * delta - 2 * m0 - m1 +
                                                  t * (m0 + m1 - 2 * delta)));

        if (smoothBypass) {
            const float lowA = (before + 2*a + b) * 0.25f;
            const float lowB = (a + 2*b + after) * 0.25f;
            value += 0.75f * (lowA + (lowB - lowA) * t - value);
        }
        phase += step;
        if (loop == Loop::once) {
            if (phase >= count) stop();
        } else {
            if (phase >= count) sustained = true;
            if (phase >= first + period)
                phase = first + std::fmod(phase - first, static_cast<double>(period));
        }
        return value;
    }

private:
    float tap(size_t i) const {
        if (loop == Loop::once && i >= count) return 0;
        return static_cast<float>(pcm[position(i)] - origin);
    }

    size_t position(size_t i) const {
        if (i < count) return i;
        const size_t distance = (i - first) % period;
        if (distance >= count - first) return first + (period - distance);
        return first + distance;
    }

    const double *pcm = nullptr;
    size_t count = 0, first = 0, period = 0;
    Loop loop = Loop::once;
    double phase = 0, origin = 0;
    bool sustained = false;
};

} // namespace x68sc
