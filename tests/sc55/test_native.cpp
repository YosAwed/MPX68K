// Checks of the sound chip model that need neither firmware nor samples. The
// whole engine depends on tables in the CPU ROM; see test_native_gs.cpp.
#include "../../X68000 Shared/SC55/SC55Bridge.h"
#include "../../X68000 Shared/SC55Native/ControlROM.hpp"
#include "../../X68000 Shared/SC55Native/OutputStage.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace x68sc;

static constexpr double pi = 3.14159265358979323846;

static void testOutput() {
    OutputStage silent;
    for (int i = 0; i < 1024; ++i) {
        const auto y = silent.process({0, 0});
        assert(y.left == 0 && y.right == 0);
    }
    // The mix is rounded down to 14 bits and clipped, and DC is removed.
    OutputStage small;
    assert(small.process({0.9f / 16384, 1.f / 16384}).left == 0);
    OutputStage loud;
    assert(loud.process({4, -4}).left < 1 && loud.process({4, -4}).right > -1.1f);
    OutputStage dc;
    float last = 0;
    for (int i = 0; i < 64000; ++i) last = dc.process({0.25f, 0}).left;
    assert(std::fabs(last) < 1e-6);
}

static void testResampler() {
    assert(!Resampler(1).active());
    const double input = 66206.8965517, output = 64000;
    const auto gain = [=](double hz) {
        Resampler resampler(input / output);
        assert(resampler.active());
        long n = 0;
        double sum = 0;
        for (int i = 0; i < 16000; ++i) {
            const auto y = resampler.next([&] {
                const float x = float(std::sin(2 * pi * hz * n++ / input));
                return Stereo{x, -x};
            });
            assert(std::fabs(y.left + y.right) < 1e-6);
            if (i >= 8000) sum += y.left * y.left;
        }
        return std::sqrt(sum / 4000);
    };
    const double low = gain(1000), high = gain(15000);
    std::printf("Resampler gain: 1 kHz %.5f, 15 kHz %.5f\n", low, high);
    assert(std::fabs(low - 1) < 0.001 && std::fabs(high - 1) < 0.001);
}

static void testKernel() {
    const Kernel kernel;
    for (unsigned i = 0; i <= Kernel::phases; ++i) {
        double sum = 0;
        for (unsigned j = 0; j < 4; ++j) {
            sum += kernel.tap[i][j];
            assert(std::fabs(kernel.tap[i][j] - kernel.tap[Kernel::phases - i][3 - j]) < 1e-6);
        }
        assert(std::fabs(sum - 1) < 1e-6);
    }
}

static void testRamp() {
    Ramp ramp;
    ramp.command(0x4000); // No rate: stay
    assert(ramp.step(0) == 0);
    ramp.command(0x40a0); // 16 << 5 per sample
    assert(ramp.step(0) == 512 && ramp.step(1) == 1024);
    for (unsigned i = 0; i < 64; ++i) ramp.step(i);
    assert(ramp.value == 0x2000);
    ramp.command(0x00b6); // Exponential fade that ends at exactly zero
    float before = ramp.value;
    for (unsigned i = 0; i < 1024; ++i) {
        const float now = ramp.step(i);
        assert(now <= before);
        before = now;
    }
    assert(ramp.value == 0);
}

// Record the positions that are played by giving every step its own size.
static std::vector<double> playSteps(bool alternating) {
    static const int32_t deltas[] = {1, 10, 100, 1000, 10000};
    ChipVoice voice;
    voice.start(deltas, 0, 2, 4, alternating);
    std::vector<double> steps;
    double sum = 0;
    for (int i = 0; i < 10; ++i) {
        const double now = std::round(voice.history[0] * 131072.0);
        steps.push_back(now - sum);
        sum = now;
        voice.advance();
    }
    return steps;
}

static void testLoops() {
    // The first two steps are taken when the voice starts. Integration goes on
    // in every direction, so a backwards part adds its steps too.
    const auto forward = playSteps(false), alternating = playSteps(true);
    const std::vector<double> a{111, 1000, 10000, 100, 1000, 10000, 100, 1000, 10000, 100};
    const std::vector<double> b{111, 1000, 10000, 10000, 1000, 100, 100, 1000, 10000, 10000};
    assert(forward == a);
    assert(alternating == b);
}

// A damaged ROM can ask for an alternating loop without a length. The voice must
// stay on its last sample instead of running backwards out of the wave memory.
static void testEmptyLoop() {
    const std::vector<int32_t> deltas(8, 1);
    ChipVoice voice;
    voice.start(deltas.data(), 0, 4, 4, true);
    for (int i = 0; i < 100; ++i) {
        voice.advance();
        assert(voice.position <= 4);
    }
}

// The smallest control ROM that loads, with every curve pointer past the end.
static void testDamagedCurves() {
    std::vector<uint8_t> rom(0x40000);
    rom[0x10000 + 18] = 1;                                 // One partial
    for (int i = 0; i < 16; ++i) rom[0x1bd00 + 12 + i] = 127; // Key splits
    for (unsigned at = 0x3dc72; at < 0x3dd82; ++at) rom[at] = 0xff;
    ControlROM control;
    assert(control.load(rom.data(), rom.size()));
    for (unsigned key = 0; key < 128; ++key) {
        for (unsigned kind : {0, 1, 2, 4, 5, 6, 7}) {
            const unsigned x = control.keyCurve(kind, 0, key);
            assert(key ? x == 128 : x == 0); // Only the first byte is inside
        }
        assert(control.cutoffKey(0, key) == 0x4000 && control.pitchCurve(0, key) == 0x8000);
    }
}

static void testVoice() {
    const int32_t deltas[] = {16384, 0, 0, 0};
    const Kernel kernel;
    for (uint8_t mode : {1, 2}) {
        ChipVoice voice;
        voice.start(deltas, 0, 1, 3, false);
        voice.pitch = 16384;
        voice.filterMode = mode;
        voice.volume.set(0x7fff);
        voice.envelope.set(0x7fff);
        voice.cutoff.set(0x1000);
        voice.panLeft = 1;
        voice.panRight = 0.5f;
        ChipVoice::Output y{};
        for (unsigned i = 0; i < 4096; ++i) {
            y = voice.next(i, kernel);
            assert(std::isfinite(y.left) && y.right == 0.5f * y.left && !y.reverb && !y.chorus);
        }
        // A constant passes the low-pass filter only: 16384 / 131072 * 4.
        assert(std::fabs(y.left - (mode == 1 ? 0.5f : 0)) < 0.001f);
    }
}

static void testLoad() {
    // ROMs of the right size without known contents must be refused.
    std::vector<uint8_t> cpu(0x8000), control(0x40000), wave(0x100000);
    assert(!X68Native_Load(nullptr, 0, control.data(), control.size(),
                           wave.data(), wave.data(), wave.data(), wave.size()));
    assert(!X68Native_Load(cpu.data(), cpu.size(), control.data(), control.size(),
                           wave.data(), wave.data(), wave.data(), wave.size()));
    float l[16], r[16];
    assert(!X68Native_Render(l, r, 16));
    X68Native_Unload();
}

int main() {
    testOutput();
    testResampler();
    testKernel();
    testRamp();
    testLoops();
    testEmptyLoop();
    testDamagedCurves();
    testVoice();
    testLoad();
}
