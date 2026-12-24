// Optional integration test: pass the directory containing the five dumps. For
// mkII, waverom1 and waverom2 are the halves of its 2 MiB PCM ROM.
#include "../../X68000 Shared/SC55/SC55Bridge.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using Bytes = std::vector<uint8_t>;

static void send(const Bytes &bytes) {
    assert(X68Native_Send(bytes.data(), bytes.size()));
}

static Bytes dt1(uint8_t page, uint8_t offset, Bytes data, uint8_t area = 0x40) {
    Bytes packet{0xf0, 0x41, 0x10, 0x42, 0x12, area, page, offset};
    packet.insert(packet.end(), data.begin(), data.end());
    unsigned sum = 0;
    for (size_t i = 5; i < packet.size(); ++i) sum += packet[i];
    packet.push_back((128 - (sum & 127)) & 127);
    packet.push_back(0xf7);
    return packet;
}

// Let the emulated processor finish the preceding messages.
static void settle() {
    float left[4096], right[4096];
    assert(X68Native_Render(left, right, 4096));
}

// Start from identical chip state too, so that renders can be compared exactly.
static void reset() {
    X68Native_Reset();
    send({0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7});
    settle(); // The reset itself takes about 50 ms.
}

struct Audio {
    std::vector<float> left, right;
    double l = 0, r = 0, high = 0;
    explicit Audio(uint8_t channel = 0, uint8_t note = 60) : left(32000), right(32000) {
        settle();
        send({uint8_t(0x90 + channel), note, 100});
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        for (size_t i = 0; i < left.size(); ++i) {
            assert(std::isfinite(left[i]) && std::isfinite(right[i]));
            l += left[i] * left[i];
            r += right[i] * right[i];
            if (i) high += std::pow(left[i] - left[i-1], 2);
        }
    }
    // Messages take processor time, which can move the start of a voice by a
    // few samples. Accept a residual 25 dB below the sound at the best offset.
    bool operator==(const Audio &other) const {
        double best = INFINITY;
        for (int lag = -4; lag <= 4; ++lag) {
            double residual = 0;
            for (size_t i = 4; i + 4 < left.size(); ++i)
                residual += std::pow(left[i] - other.left[i + lag], 2) + std::pow(right[i] - other.right[i + lag], 2);
            best = std::min(best, residual);
        }
        return best <= 3e-3 * (other.l + other.r);
    }
};

// Measure the strongest fundamental in a band using a Hann window. The
// sustained Ocarina patch has little vibrato and one active partial.
static double frequency(const std::vector<float> &samples, int begin, int length,
                        double low, double high) {
    std::vector<double> window;
    for (int i = 0; i < length; i += 4)
        window.push_back(samples.at(begin+i) * (1 - std::cos(6.283185307 * i / length)));
    double best = 0, peak = 0;
    for (double hz = low; hz <= high; hz += 0.25) {
        const double c = 2 * std::cos(6.283185307 * hz / 16000);
        double u = 0, v = 0;
        for (double x : window) {
            const double next = x + c*u - v;
            v = u;
            u = next;
        }
        const double power = u*u + v*v - c*u*v;
        if (power > peak) { best = hz; peak = power; }
    }
    assert(peak > 0);
    return best;
}

static void performanceTest() {
    reset();
    send({0xc0, 79, 0xb0, 91, 0, 0x90, 60, 100});
    auto measure = [] {
        std::vector<float> l(24000), r(l.size());
        assert(X68Native_Render(l.data(), r.data(), l.size()));
        return frequency(l, 8000, 16000, 180, 580);
    };
    const double base = measure();
    send({0xe0, 127, 127});
    const double up = measure();
    send({0, 0}); // running status
    const double down = measure();
    send({0xb0, 101, 0, 100, 0, 6, 12, 0xe0, 127, 127});
    const double octave = measure();
    send({0xe0, 0, 64, 0xb0, 101, 0, 100, 1, 6, 96, 38, 0});
    const double fine = measure();
    send({0xb0, 100, 1, 6, 64, 100, 2, 6, 76, 101, 127, 100, 127, 6, 64});
    // Coarse tuning is a key shift, which only new notes receive.
    assert(std::abs(measure() - base) < 2);
    send({0x90, 60, 0, 60, 100});
    const double coarse = measure();
    std::printf("C4 %.2f, +2 %.2f, -2 %.2f, +12 %.2f, +50 cents %.2f, coarse %.2f Hz\n",
                base, up, down, octave, fine, coarse);
    assert(std::abs(base-261.63) < 5);
    for (auto sample : {up / std::exp2(2./12), down * std::exp2(2./12), octave/2,
                        fine / std::exp2(0.5/12), coarse/2})
        assert(std::abs(sample - base) < 2);

    reset();
    send({0xc0, 79, 0xb0, 91, 0, 5, 48, 65, 127, 84, 48});
    const Audio slide;
    const auto first = frequency(slide.left, 1600, 4000, 100, 310);
    const auto middle = frequency(slide.left, 9600, 4000, 100, 310);
    const auto last = frequency(slide.left, 24000, 8000, 100, 310);
    std::printf("Portamento %.2f -> %.2f -> %.2f Hz\n", first, middle, last);
    assert(first < middle && middle < last && std::abs(last-base) < 3);

    reset();
    send({0xb0, 99, 1, 98, 0x20, 6, 40, 38, 127});
    const Audio nrpn;
    reset();
    send(dt1(0x11, 0x32, {40}));
    assert(nrpn == Audio());
    auto held = [](bool modify) {
        reset();
        send({0xc0, 81, 0x90, 60, 90});
        std::vector<float> left(4096), right(4096);
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        if (modify) send({0xb0, 99, 1, 98, 0x20, 6, 22});
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        return left;
    };
    assert(held(true) != held(false));
    reset();
    send({0xb9, 99, 0x1a, 98, 38, 6, 0});
    assert(Audio(9, 38).l == 0);
}

// Choosing sounds, compared with the behaviour of the v1.21 and mkII firmware.
static void selectionTest(bool mk2) {
    const auto play = [](const Bytes &setup, uint8_t channel = 0, uint8_t note = 60) {
        reset();
        send({uint8_t(0xb0 + channel), 91, 0});
        if (!setup.empty()) send(setup);
        return Audio(channel, note);
    };
    const auto join = [](std::initializer_list<Bytes> parts) {
        Bytes all;
        for (const auto &p : parts) all.insert(all.end(), p.begin(), p.end());
        return all;
    };
    const Audio piano = play({}), organ = play({0xc0, 16});
    const Audio variation = play({0xb0, 0, 8, 0xc0, 16});
    assert(!(organ == variation));
    // A missing variation: mk1 finds a substitute, the mkII stays silent.
    const Audio third = play({0xb0, 0, 3, 0xc0, 16}), ninth = play({0xb0, 0, 9, 0xc0, 16});
    assert(mk2 ? third.l == 0 && ninth.l == 0 : third == organ && ninth == variation);
    assert(play({0xb0, 0, 9, 0xc0, 122}).l == 0); // No substitute for sound effects
    // The bank waits for a program.
    assert(play({0xc0, 16, 0xb0, 0, 8}) == organ);
    assert(play(dt1(0x11, 0, {8, 16})) == variation);
    assert(play(join({{0xc0, 16}, dt1(0x11, 1, {40})})) == organ);

    // Drums are noise, which shows a shift of half a sample. Compare the power.
    const auto close = [](const Audio &x, const Audio &y) { return std::abs(x.l / y.l - 1) < 0.05; };
    const Audio standard = play({}, 9, 38), room = play({0xc9, 16}, 9, 38);
    assert(!close(standard, room));
    assert(close(play({0xc9, 17}, 9, 38), mk2 ? standard : room));
    assert(close(play({0xb9, 0, 8, 0xc9, 16}, 9, 38), mk2 ? room : standard));
    // A program change brings back the sounds of the set.
    const Bytes quiet = dt1(0x02, 38, {20}, 0x41);
    assert(!close(play(quiet, 9, 38), standard));
    assert(close(play(join({quiet, {0xc9, 0}}), 9, 38), standard));
    // Both parts of a map share its set. A part that leaves it plays the piano.
    assert(close(play(join({dt1(0x11, 0x15, {1}), {0xc0, 16}}), 9, 38), room));
    assert(play(join({{0xc0, 16}, dt1(0x11, 0x15, {0})})) == piano);

    const Audio left = play({0xb0, 10, 0});
    assert(left.l > 0 && left.r < left.l * 0.001); // CC10 cannot select random
    assert(play(dt1(0x11, 0x32, {0})) == play(dt1(0x11, 0x32, {14})));
    // A new bend range waits for the next bend.
    assert(play({0xe0, 127, 127, 0xb0, 101, 0, 100, 0, 6, 12}) == play({0xe0, 127, 127}));
    // System Reset has no effect, and GM System On is a reset.
    assert(play({0xc0, 16, 0xff}) == organ);
    assert(!(play({0xc0, 16, 0xf0, 0x7e, 0x7f, 9, 1, 0xf7}).l < piano.l * 0.5));
    const Bytes edit{0xb9, 99, 0x1a, 98, 38, 6, 0}, gm{0xf0, 0x7e, 0x7f, 9, 1, 0xf7};
    assert((play(join({gm, edit}), 9, 38).l == 0) == !mk2);
    X68Native_Reset();
    send(edit); // NRPNs are off after power-on
    assert(Audio(9, 38).l > 0);
}

// A mono part that glides from a held key keeps the envelope and skips the
// attack; without a glide the note starts again.
static void monoTest() {
    const auto level = [](bool glide) {
        reset();
        send({0xc0, 0, 0xb0, 91, 0, 126, 1, 5, 32, 65, uint8_t(glide ? 127 : 0), 0x90, 60, 100});
        std::vector<float> left(32000), right(left.size());
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        send({0x90, 67, 100});
        double power = 0;
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        for (size_t i = 6000; i < 16000; ++i) power += left[i] * left[i];
        return power;
    };
    const double again = level(false), legato = level(true);
    std::printf("Mono legato %.1f dB below a new note\n", 10 * std::log10(again / legato));
    // The v1.21 reference gives about 12 dB.
    assert(again > 5 * legato && legato > 0);
}

// A reset stops the notes, but the reverb of the last ones rings on.
static void resetTailTest() {
    const auto tail = [](uint8_t depth, const Bytes &message) {
        reset();
        send({0xc0, 48, 0xb0, 91, depth, 0x90, 60, 127});
        std::vector<float> left(32000), right(left.size());
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        send(message);
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        double power = 0;
        for (size_t i = 6400; i < 16000; ++i) power += left[i] * left[i];
        return power / 9600;
    };
    for (const Bytes &message : {Bytes{0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7},
                                 Bytes{0xf0, 0x7e, 0x7f, 9, 1, 0xf7}}) {
        const double wet = tail(127, message), dry = tail(0, message);
        std::printf("Reset tail %.1f dBFS, without reverb %.1f\n",
                    10 * std::log10(wet + 1e-14), 10 * std::log10(dry + 1e-14));
        assert(wet > 1e-6 && wet > 1000 * dry);
    }
}

// The frame at which each side starts to sound.
static std::pair<int, int> onsets() {
    std::vector<float> left(4000), right(left.size());
    assert(X68Native_Render(left.data(), right.data(), left.size()));
    const auto first = [](const std::vector<float> &x) {
        float peak = 0; // The other side leaks a little.
        for (float v : x) peak = std::max(peak, std::fabs(v));
        return int(std::find_if(x.begin(), x.end(), [&](float v) { return std::fabs(v) > peak / 4; }) - x.begin());
    };
    return {first(left), first(right)};
}

// Notes of a chord start in the order of their voices, and small differences
// in time move the image of two parts that play together.
static void startOrderTest(unsigned polyphony) {
    const auto lead = [&](bool reversed) {
        reset();
        for (uint8_t part : {0, 1, 2}) send({uint8_t(0xc0 + part), 80, uint8_t(0xb0 + part), 91, 0, 93, 0});
        send({0xb1, 10, 1, 0xb2, 10, 127});
        // Free the voices one by one, which decides who gets them next.
        for (unsigned i = 0; i < polyphony; ++i) send({0x90, uint8_t(40 + i), 1});
        settle();
        for (unsigned i = 0; i < polyphony; ++i) {
            send({0x80, uint8_t(40 + (reversed ? polyphony - 1 - i : i)), 0});
            for (int n = 0; n < 4; ++n) settle();
        }
        for (int n = 0; n < 16; ++n) settle();
        send({0x91, 60, 127, 0x92, 60, 127});
        const auto t = onsets();
        return t.second - t.first;
    };
    const int forward = lead(false), backward = lead(true);
    std::printf("Second part starts %d and %d frames after the first\n", forward, backward);
    // Each note has two partials, which take about 3 ms to prepare.
    assert(forward > 120 && forward < 240 && backward < -120 && backward > -240);
}

// The v1.21 reference takes about 245 frames for eight controller messages.
static void messageTimeTest() {
    const auto start = [](bool busy) {
        reset();
        send({0xc0, 80, 0xb0, 91, 0, 93, 0});
        settle();
        Bytes data;
        if (busy) for (int i = 0; i < 8; ++i) data.insert(data.end(), {0xb0, 1, 0});
        data.insert(data.end(), {0x90, 60, 127});
        send(data);
        return onsets().first;
    };
    const int time = start(true) - start(false);
    std::printf("Eight controller messages delay a note by %d frames\n", time);
    assert(time > 170 && time < 280);
}

static void allocationTest(unsigned polyphony) {
    // Isolate the first part following overload. Different keys of about the
    // same level add up in power, which counts the remaining notes.
    auto remaining = [](unsigned part, unsigned preset, bool custom) {
        reset();
        if (custom) {
            Bytes reserve(16, 0);
            reserve[15] = 3;
            send(dt1(1, 0x10, reserve));
        }
        const uint8_t cc = 0xb0 + part;
        send({cc, 91, 0, uint8_t(0xc0 + part), 79});
        for (int i = 0; i < 6; ++i) send({uint8_t(0x90 + part), uint8_t(60 + i), 70});
        settle();
        send({0xb1, 91, 0, 0xc1, uint8_t(preset)});
        for (int i = 0; i < 20; ++i) send({0x91, uint8_t(40 + i), 80});
        settle();
        send({0xb1, 120, 0});
        settle();
        std::vector<float> l(16000), r(l.size());
        assert(X68Native_Render(l.data(), r.data(), l.size()));
        double sum = 0;
        for (float x : l) sum += x*x;
        return sum;
    };
    const double six = remaining(0, 79, false);
    const double four = remaining(15, 79, false);
    const double three = remaining(15, 80, true);
    const double zero = remaining(15, 80, false);
    std::printf("Overload: %.2f, %.2f, %.2f, %.2f remaining partials\n",
                6., 6*four/six, 6*three/six, 6*zero/six);
    // 20 overloading partials leave this many of the 24 or 28 slots.
    const double kept = std::min(6u, polyphony - 20);
    assert(six > 0 && std::abs(6*four/six - kept) < 0.4);
    assert(std::abs(6*three/six - 3) < 0.4 && zero < 1e-3 * six);

    // One partial too many evicts a single note, which is the oldest for
    // this instrument.
    auto sounds = [=](unsigned key) {
        reset();
        send({0xc0, 79, 0xb0, 91, 0});
        for (unsigned i = 0; i <= polyphony; ++i) send({0x90, uint8_t(48 + i), 45});
        for (int i = 0; i < 4; ++i) settle();
        for (unsigned i = 0; i <= polyphony; ++i) if (i != key) send({0x80, uint8_t(48 + i), 0});
        for (int i = 0; i < 8; ++i) settle();
        std::vector<float> left(4096), right(4096);
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        double sum = 0;
        for (float x : left) sum += x*x;
        return sum > 1e-3;
    };
    unsigned count = 0;
    for (unsigned key = 0; key <= polyphony; ++key) count += sounds(key);
    std::printf("Chord of %u keys: %u sound\n", polyphony + 1, count);
    assert(count == polyphony && !sounds(0));
}

// A timer tick shortly before a key-on must not cut the initial ramps short.
// That dulled some starts of Acou Bass 2, depending on the phase of the timer.
static void startPhaseTest() {
    double lowest = INFINITY, highest = 0;
    for (unsigned phase = 0; phase < 16; ++phase) {
        reset();
        send({0xb0, 0, 127, 0xc0, 65, 0xb0, 91, 0, 0xb0, 93, 0});
        std::vector<float> left(16000), right(16000);
        // The timer period is about 513 frames.
        assert(X68Native_Render(left.data(), right.data(), 6400 + 32 * phase));
        send({0x90, 72, 100});
        assert(X68Native_Render(left.data(), right.data(), left.size()));
        double energy = 0, high = 0;
        for (size_t i = 1; i < left.size(); ++i) {
            energy += left[i] * left[i];
            high += std::pow(left[i] - left[i-1], 2);
        }
        assert(energy > 0);
        lowest = std::min(lowest, high / energy);
        highest = std::max(highest, high / energy);
    }
    std::printf("Acou Bass 2 first difference over 16 start phases: %.4f to %.4f\n", lowest, highest);
    assert(lowest > 0.88 * highest);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    auto read = [&](std::string name, size_t size) {
        std::ifstream f(std::string(argv[1]) + "/sc55_" + name + ".bin", std::ios::binary);
        Bytes data(size);
        f.read(reinterpret_cast<char *>(data.data()), size);
        data.resize(f.gcount());
        assert(f.peek() == EOF && (data.size() == size || (name == "rom2" && data.size() == 0x40000)));
        return data;
    };
    auto cpu = read("rom1", 0x8000), rom = read("rom2", 0x80000);
    auto a = read("waverom1", 0x100000), b = read("waverom2", 0x100000), c = read("waverom3", 0x100000);
    assert(X68Native_Load(cpu.data(), cpu.size(), rom.data(), rom.size(), a.data(), b.data(), c.data(), a.size()));
    reset();
    const Audio base;
    assert(base.l > 0);
    reset();
    // These v1.21 instruments use alternating loops spanning the full sample.
    for (uint8_t program : {49, 119}) {
        send({0xc0, program, 0xb0, 91, 0});
        assert(Audio().l > 0.001);
        reset();
    }
    const auto mute = dt1(0, 4, {0});
    for (uint8_t v : mute) send({v, 0xf8});
    assert(Audio().l == 0);
    reset();
    assert(Audio() == base);
    for (unsigned i : {1, 2, 3, 4, 9}) {
        reset();
        auto bad = mute;
        bad[i] ^= 1;
        send(bad);
        assert(Audio() == base);
    }
    reset();
    send(dt1(0, 4, {0, 127}));
    send(dt1(0, 4, Bytes(129, 0)));
    send({0xf0, 0x41, 0x10});
    assert(Audio() == base);
    reset();
    send(dt1(0, 4, {64}));
    const Audio half;
    // The level follows a squared curve. The v1.21 firmware gives 0.2532 here.
    assert(std::abs(std::sqrt(half.l / base.l) - 0.2532) < 0.002);
    reset();
    send(dt1(0x11, 0x1c, {1}));
    send(dt1(0x11, 0x22, {0}));
    const Audio left;
    assert(left.l > 0 && left.r < left.l * 0.001);
    reset();
    send(dt1(0x11, 2, {16}));
    assert(Audio().l == 0);
    reset();
    send(dt1(0x11, 0, {0, 40}));
    const Audio violin;
    reset();
    send({0xc0, 40});
    assert(Audio() == violin && !(base == violin));
    reset();
    send(dt1(0x11, 0x32, {40}));
    const Audio dark;
    assert(dark.high / dark.l < base.high / base.l);
    reset();
    send(dt1(0x11, 0x16, {76}));
    const Audio shifted;
    reset();
    assert(shifted == Audio(0, 72));
    reset();
    send(dt1(0x11, 0x15, {1}));
    assert(Audio(0, 38).l > 0);
    reset();
    send(dt1(0x02, 38, {0}, 0x41));
    assert(Audio(9, 38).l == 0);
    reset();
    assert(Audio(9, 38).l > 0);
    reset();
    send(dt1(0x10, 0x15, {2}));
    send(dt1(0x18, 38, {0}, 0x41));
    assert(Audio(9, 38).l == 0);
    for (unsigned i = 0; i < 8; ++i) {
        reset();
        send(dt1(1, 0x30, {uint8_t(i)}));
        send(dt1(1, 0x38, {uint8_t(i)}));
        send(dt1(0x11, 0x21, {100, 100}));
        const Audio wet;
        assert(wet.left != wet.right && !(wet == base));
        reset();
        assert(Audio() == base);
    }
    std::printf("Master ratio %.4f, normalized first difference %.7f -> %.7f, 8 macro pairs OK\n",
                std::sqrt(half.l / base.l), base.high/base.l, dark.high/dark.l);
    reset();
    send({0xc0, 118, 0xb0, 91, 0});
    const Audio synthDrum;
    const auto early = frequency(synthDrum.left, 3000, 1280, 50, 400);
    const auto late = frequency(synthDrum.left, 9000, 1280, 50, 400);
    std::printf("Synth Drum dominant frequency %.2f -> %.2f Hz\n", early, late);
    // Same 20 ms windows on the v1.21 reference give about 217 and 167 Hz.
    assert(std::abs(early - 217) < 10 && std::abs(late - 167) < 10);
    reset();
    send({0xc0, 118, 0xb0, 91, 0});
    const Audio lowDrum(0, 48);
    const double lowPitch = frequency(lowDrum.left, 2600, 2304, 70, 250);
    const double midPitch = frequency(synthDrum.left, 2600, 2304, 120, 310);
    // At this point in the sweep the reference pitches are ~154 and 216 Hz.
    assert(std::abs(lowPitch - 154) < 6 && std::abs(midPitch / lowPitch - std::sqrt(2.)) < 0.05);
    performanceTest();
    // mkII firmware fills the 512 KiB control ROM; mk1 dumps repeat 256 KiB.
    const bool mk2 = rom.size() == 0x80000 && !std::equal(rom.begin(), rom.begin() + 0x40000, rom.begin() + 0x40000);
    selectionTest(mk2);
    monoTest();
    resetTailTest();
    messageTimeTest();
    if (!mk2) startPhaseTest();
    startOrderTest(mk2 ? 28 : 24);
    allocationTest(mk2 ? 28 : 24);
    X68Native_Unload();
}
