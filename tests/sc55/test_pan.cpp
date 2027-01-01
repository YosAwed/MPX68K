// Checks how a part's pan is set, without ROMs: the engine runs on made-up ROMs that hold
// only what is set below. Includes the engine to look at its parts and voices directly.
#include "../../X68000 Shared/SC55Native/Native.cpp"
#include <cstdio>
#include <cstdlib>
#include <set>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAILED: %s (line %d)\n", #cond, __LINE__); std::exit(1); } } while (0)

using Bytes = std::vector<uint8_t>;

static void put16(Bytes &rom, size_t at, unsigned value) {
    rom[at] = uint8_t(value >> 8);
    rom[at + 1] = uint8_t(value);
}

static Bytes cpuROM() {
    // The least that passes for the v1.21 layout, plus tables for a sound that lasts.
    Bytes rom(0x8000);
    rom[0x7412 + 64] = 127;
    for (unsigned i = 0; i <= 20; ++i) put16(rom, 0x14c6 + 2 * i, i * 0x7fff / 10);
    for (unsigned i = 0; i < 256; ++i) rom[0x6b8f + i] = 255;
    for (unsigned i = 0; i < 129; ++i) rom[0x6c8f + i] = 127;
    for (unsigned i = 0; i < 257; ++i) put16(rom, 0x6d10 + 2 * i, i * 255);
    for (unsigned i = 0; i < 128; ++i) put16(rom, 0x6f12 + 2 * i, 1 + i);
    return rom;
}

static Bytes controlROM() {
    Bytes rom(0x40000);
    std::fill(rom.begin() + 0x30000, rom.begin() + 0x38080, uint8_t(0xff));
    // Instrument 0 with one centered partial, played by tone 0 and sample 0 on every key.
    put16(rom, 0x30000, 0);
    rom[0x10000 + 18] = 1;
    uint8_t *layer = &rom[0x10000 + 32];
    layer[9] = 64;               // Pan
    layer[10] = 64;              // No transposition
    layer[13] = 64 + 10;         // Key follow
    layer[67] = layer[68] = 127; // Every velocity
    for (int i = 0; i < 16; ++i) rom[0x1bd00 + 12 + i] = 127;
    uint8_t *sample = &rom[0x1dec0];
    sample[0] = 127;
    put16(rom, 0x1dec0 + 6, 1000); // Length
    put16(rom, 0x1dec0 + 8, 1000); // All of it loops
    sample[11] = 60;
    put16(rom, 0x1dec0 + 12, 1024);
    put16(rom, 0x1dec0 + 14, 1024);
    // Power-on: volume 100 and pan 64 on every part.
    for (unsigned part = 0; part < 16; ++part) {
        rom[0x3ca00 + 0x48 + 112 * part + 8] = 100;
        rom[0x3ca00 + 0x48 + 112 * part + 9] = 64;
    }
    return rom;
}

static void send(const Bytes &bytes) {
    float left[1024], right[1024];
    CHECK(X68Native_Send(bytes.data(), bytes.size()));
    CHECK(X68Native_Render(left, right, 1024));
}
static void gs(uint8_t page, uint8_t offset, uint8_t value) {
    const unsigned sum = 0x40 + page + offset + value;
    send({0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, page, offset, value, uint8_t((128 - (sum & 127)) & 127), 0xf7});
}

// The positions of a few notes of part 1.
static std::set<int> positions() {
    std::set<int> found;
    for (uint8_t note = 60; note < 68; ++note) {
        send({0x90, note, 100});
        int sounding = 0;
        for (const auto &v : synth->voices) {
            if (!v.used) continue;
            found.insert(v.control.panNow);
            ++sounding;
        }
        CHECK(sounding == 1);
        send({0xb0, 120, 0});
    }
    return found;
}

int main() {
    const Bytes cpu = cpuROM(), control = controlROM(), wave(0x100000, 0x11);
    CHECK(X68Native_Load(cpu.data(), cpu.size(), control.data(), control.size(),
                         wave.data(), wave.data(), wave.data(), wave.size()));
    const auto &part = synth->channels[0];
    CHECK(part.state.pan == 64 && positions() == std::set<int>{64});

    // CC10 = 0 is the left end. Only GS can select the random position.
    send({0xb0, 10, 0});
    CHECK(part.state.pan == 1 && positions() == std::set<int>{1});
    gs(0x11, 0x1c, 0);
    CHECK(part.state.pan == 0 && positions().size() > 1);
    CHECK(synth->channels[1].state.pan == 64);
    send({0xb0, 10, 0});
    CHECK(part.state.pan == 1 && positions() == std::set<int>{1});
    for (int pan : {1, 64, 127}) {
        gs(0x11, 0x1c, uint8_t(pan));
        CHECK(part.state.pan == pan && positions() == std::set<int>{pan});
    }

    // Either way of setting the pan moves an assignable controller that is set to CC10.
    gs(0x11, 0x1f, 10);
    gs(0x21, 0x40, 64 + 24); // It bends the pitch by up to 24 semitones
    const int &bend = part.performance.matrix.added[ControllerMatrix::first][0];
    gs(0x11, 0x1c, 100);
    CHECK(part.state.pan == 100 && bend == 24 * 100);
    gs(0x11, 0x1c, 0);
    CHECK(part.state.pan == 0 && bend == 0);
    send({0xb0, 10, 100});
    CHECK(part.state.pan == 100 && bend == 24 * 100);
    send({0xb0, 10, 0});
    CHECK(part.state.pan == 1 && bend == 0);

    X68Native_Unload();
    std::printf("SC-55 pan checks passed (no ROMs)\n");
}
