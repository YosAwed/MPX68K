// Minimal synthetic mk1 instrument. No firmware or sampled audio required.
#include "../../X68000 Shared/SC55/SC55Bridge.h"
#include "../../X68000 Shared/SC55Native/Modulation.hpp"
#include "../../X68000 Shared/SC55Native/OutputStage.hpp"
#include "../../X68000 Shared/SC55Native/SamplePlayer.hpp"
#include <cstdio>
#include <cassert>
#include <cmath>
#include <vector>

static void testOutput() {
    using namespace x68sc;
    assert(OutputStage::quantize(-2) == -1);
    assert(OutputStage::quantize(2) == 16383.f/16384);
    assert(OutputStage::quantize(0.49f/16384) == 0);
    assert(OutputStage::quantize(0.51f/16384) == 1.f/16384);
    OutputStage silent;
    for (int i = 0; i < 1024; ++i) {
        const auto y = silent.process({0, 0});
        assert(y.left == 0 && y.right == 0);
    }
    OutputStage dc;
    double residual = 0, power = 0;
    for (int i = 0; i < 32000; ++i) {
        const auto y = dc.process({0.25f, 0});
        assert(y.right == 0);
        if (i >= 27904) {
            residual += y.left;
            power += y.left * y.left;
        }
    }
    // Check the DC component separately from the dither noise floor.
    assert(std::fabs(residual / 4096) < 1e-6);
    const double noise = std::sqrt(power / 4096);
    assert(noise > 1e-5 && noise < 3e-5);
    auto response = [](float hz) {
        OutputStage output;
        double sum = 0;
        for (int i = 0; i < 8192; ++i) {
            const float input = 0.25f * std::sin(2*pi*hz*i/sampleRate);
            float y = output.process({input, 0}).left;
            if (i >= 4096) sum += y*y;
        }
        return std::sqrt(sum / 2048) * 4;
    };
    const double pass = response(1000), corner = response(14000), stop = response(24000);
    std::printf("Output gain (dB) 1 kHz %.3f, 14 kHz %.3f, 24 kHz %.3f\n",
                20*std::log10(pass), 20*std::log10(corner), 20*std::log10(stop));
    assert(std::abs(pass-1) < 0.001 && std::abs(corner-0.7071) < 0.001 && stop < 0.02);
}

static void testInterpolation() {
    using namespace x68sc;
    const double data[] = {100, 0, 1, 4, 9, 100};
    SamplePlayer player;
    assert(player.start(data, 6, 1, 4, Loop::once, 0, 1));
    assert(player.next(0.5, 0.5) == 1);
    assert(player.next(0.5, 0.5) == 2.25f);
    for (int i = 0; i < 5; ++i) assert(std::fabs(player.next(0.5, 0.5)) < 10);
    assert(!player.active());
    for (Loop mode : {Loop::forward, Loop::alternating}) {
        assert(player.start(data, 6, 1, 4, mode, 1, 3));
        for (int i = 0; i < 16; ++i) assert(player.next(1, 0.25) == 9);
        assert(player.start(data, 6, 1, 4, mode, 3, 3));
        assert(player.next(1, 0.5) == 9);
        if (mode == Loop::forward) {
            assert(player.next(1, 0.5) == 1);
            assert(player.next(1, 0.5) == 1.6875f);
        } else {
            assert(player.next(1, 0.5) == 4);
            assert(player.next(1, 0.5) == 2.0f);
        }
    }
}

static void testPitchEnvelope() {
    using namespace x68sc;
    Parameters p{};
    p.fill(64);
    p[18] = 127;
    p[22] = 1;
    ModTables tables;
    tables.valid = true;
    tables.pitchDepth[64] = 12288;
    tables.times[64] = 1;
    Envelope env;
    env.startPitch(p, 60, 127, tables);
    assert(env.value == 1181.25f);
    for (int i = 0; i < 32; ++i) env.next();
    assert(env.value == 590.625f);
    env.release();
    assert(env.value == 590.625f);
    for (int i = 0; i < 64; ++i) env.next();
    assert(env.held() && env.value == -1181.25f);
    p[34] = 63;
    env.startPitch(p, 60, 100, tables);
    assert(env.value < 0 && env.value > -1181.25f);
}

static void testModulation() {
    using namespace x68sc;
    ModTables tables{};
    Parameters params{};
    params.fill(64);
    params[74] = 127;
    params[78] = 128 + 30;
    params[82] = 18;
    Envelope amp;
    amp.start(params, true, 60, 100, tables);
    for (int i = 0; i < 128; ++i) amp.next();
    const float before = amp.value;
    assert(before > 0 && before < 1);
    amp.release();
    assert(amp.next() < before && amp.value > 0);
    for (int i = 0; i < 1024; ++i) amp.next();
    assert(amp.held() && amp.value == 0);

    assert(tables.pitchTracking(69) == 0.5);
    assert(tables.pitchTracking(74) == 1);
    assert(tables.pitchTracking(255) == 1);
    Parameters bell = params;
    bell[45] = 127;
    bell[46] = 107;
    bell[50] = 0;
    bell[51] = 29;
    bell[59] = 60;
    Envelope bass, treble;
    bass.start(bell, false, 48, 100, tables);
    treble.start(bell, false, 72, 100, tables);
    assert(bass.next() < treble.next());
    assert(bass.segments[1].increment > treble.segments[1].increment);
    bell[46] = 120;
    bass.start(bell, false, 48, 100, tables);
    assert(bass.next() == 63);
    Parameters reed = params;
    reed[74] = 118;
    reed[75] = 127;
    reed[78] = 128 + 4;
    reed[79] = 128 + 7;
    reed[87] = 55;
    reed[45] = 114;
    reed[46] = 127;
    reed[50] = 2;
    reed[51] = 5;
    reed[59] = 56;
    assert(twoStageAttack(reed, true) && twoStageAttack(reed, false));
    bass.start(reed, true, 48, 100, tables);
    treble.start(reed, true, 72, 100, tables);
    assert(bass.segments[0].increment < treble.segments[0].increment);
    bass.start(reed, false, 48, 100, tables);
    assert(bass.segments[1].linear && !bass.segments[2].linear);
    reed[39] = 0;
    reed[40] = 3;
    reed[41] = 65;
    Filter reedFilter;
    reedFilter.start(reed, 36, 1, tables);
    assert(std::fabs(reedFilter.base - 55.6f) < 0.001f);
    reed[78] = 128;
    reed[46] = 128 + 110;
    assert(!twoStageAttack(reed, true) && !twoStageAttack(reed, false));

    Filter tracked;
    params[37] = 62;
    params[40] = 3;
    params[41] = 66;
    tracked.start(params, 60, 1, tables);
    assert(tracked.base == 62);
    tracked.start(params, 48, 1, tables);
    assert(std::fabs(tracked.base - 59.6f) < 0.001f);
    tracked.start(params, 108, 1, tables);
    assert(std::fabs(tracked.base - 69.2f) < 0.001f);
    params[40] = 0;
    params[41] = 64;
    Filter low, high;
    params[39] = 0;
    low.start(params, 60, 1, tables);
    params[39] = 1;
    high.start(params, 60, 1, tables);
    for (unsigned i = 0; i < 2048; ++i) {
        const float a = low.process(1, 0, 0, i, tables);
        const float b = high.process(1, 0, 0, i, tables);
        assert(std::isfinite(a) && std::isfinite(b));
        if (i == 2047) assert(std::fabs(a-1) < 0.001f && std::fabs(b) < 0.001f);
    }

    LFO osc;
    tables.valid = true;
    tables.duration[1] = 32768;
    tables.rate[20] = 16384;
    const uint8_t settings[] = {1, 20, 1, 1};
    osc.start(settings, tables, 1);
    for (float expected : {0.f, 0.f, 0.5f, 1.f, -1.f}) {
        osc.tick(tables);
        assert(osc.value(0) == expected);
    }
}

int main() {
    testOutput();
    testInterpolation();
    testPitchEnvelope();
    testModulation();
    std::vector<uint8_t> control(0x40000), wave(0x100000), blank(0x100000);
    control[0x3d1e8 + 100] = 100;
    control[0x10000 + 12] = 127;
    auto params = control.data() + 0x10020;
    control[0x3ca48 + 112 + 8] = 127;
    control[0x3ca48 + 112 + 9] = 64;
    control[0x3ca2b] = 4;
    control[0x3ca2d] = control[0x3ca2e] = control[0x3ca34] = 64;
    control[0x3ca38] = 19;
    params[9] = params[10] = params[11] = 64;
    params[39] = 3;
    params[69] = params[74] = params[75] = params[76] = params[77] = 127;
    control[0x10000 + 18] = 1;
    control[0x1bd00 + 12] = 127;
    auto s = control.data() + 0x1dec0;
    s[0] = 127;
    s[1] = 0x28; // Second chip, logical offset 0x80000.
    s[7] = 32;
    s[9] = 31;
    s[11] = 60;
    s[12] = s[14] = 4;
    // Scale byte at logical 0x4000, exponent 9 for both groups.
    wave[0x100] = 0xa6;
    // Logical deltas +64, fifteen zeros, -128, fifteen zeros.
    // The decoded waveform must hold +/-0.25 until the next transition.
    wave[0x80000] = 0x08;
    wave[0x80002] = 0x02;
    assert(X68Native_Load(nullptr, 0, control.data(), control.size(), blank.data(), wave.data(),
                          blank.data(), wave.size()));
    wave.clear();
    float l[512], r[512];
    const uint8_t on[] = {0x90, 60, 100};
    assert(X68Native_Send(on, 1) && X68Native_Send(on + 1, 2));
    assert(X68Native_Render(l, r, 512));
    const float dry = std::sqrt(0.5f) * 0.25f * (100.f / 127);
    x68sc::OutputStage output;
    for (int i = 0; i < 176; ++i) {
        assert(l[i] == 0 && r[i] == 0);
    }
    assert(std::fabs(l[176] - output.process({dry, dry}).left) < 1e-7f);
    assert(l[326] > 0.05f && l[358] < -0.05f);
    for (unsigned i = 0; i < 512; ++i) assert(l[i] == r[i]);
    const uint8_t off[] = {60, 0};
    assert(X68Native_Send(off, 2));
    for (int i = 0; i < 40; ++i) assert(X68Native_Render(l, r, 512));
    assert(std::fabs(l[511]) < 0.5f / 32768); // AC coupling tail below half a DAC step
    auto send = [](uint8_t cc, uint8_t value) {
        const uint8_t msg[] = {0xb0, cc, value};
        assert(X68Native_Send(msg, 3));
    };
    send(10, 1);
    assert(X68Native_Send(on, 3) && X68Native_Render(l, r, 512));
    assert(std::fabs(l[326]) > 10 * std::fabs(r[326]));
    send(10, 127);
    assert(X68Native_Render(l, r, 512));
    assert(std::fabs(l[176]) > 10 * std::fabs(r[176]));
    assert(std::fabs(r[326]) > 10 * std::fabs(l[326]));
    send(10, 64);
    send(93, 127);
    assert(X68Native_Render(l, r, 512));
    bool stereo = false;
    for (int i = 0; i < 512; ++i) stereo |= l[i] != r[i];
    assert(stereo);
    X68Native_Reset();
    send(91, 127);
    assert(X68Native_Send(on, 3) && X68Native_Render(l, r, 512));
    send(120, 0);
    assert(X68Native_Render(l, r, 512) && X68Native_Render(l, r, 512));
    // Subtract a dry run to isolate the first reflection from the DC tail.
    const float wetLeft = l[400], wetRight = r[400];
    X68Native_Reset();
    assert(X68Native_Send(on, 3) && X68Native_Render(l, r, 512));
    send(120, 0);
    assert(X68Native_Render(l, r, 512) && X68Native_Render(l, r, 512));
    assert(std::fabs(wetLeft - l[400]) > 0.001f && wetRight == r[400]);
    X68Native_Reset();
    assert(X68Native_Render(l, r, 512));
    for (unsigned i = 0; i < 512; ++i) assert(l[i] == 0 && r[i] == 0);
    X68Native_Unload();
    assert(!X68Native_Render(l, r, 512));
}
