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

    static uint8_t adjust(uint8_t x, int delta) {
        const int n = (x & 127) + delta;
        return (x & 128) | (n < 0 ? 0 : n > 127 ? 127 : n);
    }

    // GS Tone Modify 1..8. Apply before looking up rates and envelope times.
    void modify(std::array<uint8_t, 32> &common, std::array<uint8_t, 92> &p) const {
        common[15] = adjust(common[15], tone[0]);
        common[16] = adjust(common[16], tone[7]);
        p[14] = adjust(p[14], tone[1]);
        p[37] = adjust(p[37], tone[2]);
        p[38] = adjust(p[38], tone[3]);
        for (int base : {50, 78}) {
            p[base] = adjust(p[base], tone[4]);
            for (int i = 1; i <= 3; ++i) p[base+i] = adjust(p[base+i], tone[5]);
            p[base+4] = adjust(p[base+4], tone[6]);
        }
    }
};
} // namespace x68sc
