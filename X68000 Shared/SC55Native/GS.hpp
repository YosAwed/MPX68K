#pragma once
#include "ControlROM.hpp"

namespace x68sc {

// Roland GS DT1, model 42H. The device number is fixed at the factory ID.
// MIDI real-time messages are dispatched before this parser by Synth.
struct GSStream {
    std::array<uint8_t, 4 + 3 + 128 + 1> data{};
    size_t used = 0;
    bool active = false;

    void begin() { used = 0; active = true; }
    void push(uint8_t value) {
        if (used == data.size()) active = false;
        else data[used++] = value;
    }
    bool complete() const {
        if (used < 9 || data[0] != 0x41 || data[1] != 0x10 ||
            data[2] != 0x42 || data[3] != 0x12) return false;
        unsigned sum = 0;
        for (size_t i = 4; i < used; ++i) sum += data[i];
        return (sum & 127) == 0 && data[6] + used - 8 <= 128;
    }
};

struct DrumEdit {
    int pitch = 0;
    // 0xff means the current kit supplies this property.
    std::array<uint8_t, 8> fields{{255,255,255,255,255,255,255,255}};

    void apply(Drum &drum, uint8_t &key) const {
        uint8_t *dest[] = {&key, &drum.level, &drum.group, &drum.pan, &drum.reverb, &drum.chorus};
        for (unsigned i = 0; i < 6; ++i)
            if (fields[i] != 255) *dest[i] = fields[i];
        if (fields[6] != 255) drum.flags = (drum.flags & ~1) | fields[6];
        if (fields[7] != 255) drum.flags = (drum.flags & ~16) | (fields[7] << 4);
    }
};

struct PartEdit {
    unsigned rx = 0, rhythm = 0, low = 0, high = 127;
    unsigned velocityDepth = 64, velocityOffset = 64;
    bool receiveBend = true, receiveRPN = true, receiveNRPN = true, receivePortamento = true;
    bool notes = true, programs = true, controllers = true;
    int shift = 0;
    std::array<int, 8> tone{};
    std::array<int, 12> tuning{};
    std::array<unsigned, 2> controller{{16, 17}}; // Assignable CC1 and CC2
};
} // namespace x68sc
