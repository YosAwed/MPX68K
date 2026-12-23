#pragma once

#include "GS.hpp"
#include "Modulation.hpp"

namespace x68sc {

// SC-55 owner's manual, MIDI Implementation pp. 74-76.
// Keep selectors and tuning per part, including when several parts share an Rx channel.
struct Performance {
    unsigned bendRange = 2, fine = 8192, coarse = 64;
    int bend = 0;
    bool nrpn = false, portamento = false;
    unsigned msb = 127, lsb = 127, time = 0;
    int source = -1, previous = -1;
    float cents = 0;

    void update() {
        cents = (int(coarse) - 64) * 100.f +
                (int(fine) - 8192 + bend * int(bendRange)) * (100.f / 8192);
    }

    void select(unsigned cc, unsigned value) {
        const bool nonRegistered = cc == 98 || cc == 99;
        if (nonRegistered != nrpn) msb = lsb = 127;
        nrpn = nonRegistered;
        if (cc & 1) msb = value;
        else lsb = value;
    }

    void dataEntry(bool high, unsigned value, PartEdit &part, DrumEdit *map) {
        if (!nrpn) {
            if (msb != 0) return;
            if (lsb == 0 && high) bendRange = std::min(24u, value);
            if (lsb == 1) fine = high ? (value << 7) | (fine & 127) : (fine & 0x3f80) | value;
            if (lsb == 2 && high) coarse = std::max(40u, std::min(88u, value));
            update();
            return;
        }
        if (!high) return;
        if (msb == 1) {
            // Indexed by GS tone modify offset, not NRPN order.
            constexpr unsigned ids[] = {8, 9, 0x20, 0x21, 0x63, 0x64, 0x66, 10};
            for (unsigned i = 0; i < 8; ++i)
                if (lsb == ids[i]) part.tone[i] = std::max(-50, std::min(50, int(value) - 64));
        } else if (map) {
            auto &drum = map[lsb];
            switch (msb) {
                case 0x18: drum.pitch = int(value) - 64; break;
                case 0x1a: drum.fields[1] = value; break;
                case 0x1c: drum.fields[3] = value; break;
                case 0x1d: drum.fields[4] = value; break;
                case 0x1e: drum.fields[5] = value; break;
            }
        }
    }
};

struct Glide {
    float cents = 0;
    float decay = 0;

    void start(const Performance &p, int note, const ModTables &lut) {
        const int from = p.source >= 0 ? p.source : p.previous;
        if (from < 0 || from == note || !p.time || (!p.portamento && p.source < 0)) return;
        cents = (from - note) * 100.f;
        // The v1.21 ROM contains 128 decreasing big-endian words at 0x7a32.
        // Model a Q16 decay of the remaining pitch difference. The 8 kHz
        // coefficient update clock is provisional pending hardware timing.
        if (lut.valid && lut.portamento[p.time]) {
            decay = std::pow(1.f - lut.portamento[p.time] / 65536.f,
                             8000.f * Filter::interval / sampleRate);
        } else {
            const float seconds = 0.012f * (std::exp2(p.time / 14.f) - 1);
            decay = std::exp(-7.f * Filter::interval / (seconds * sampleRate));
        }
    }

    float advance() {
        cents *= decay;
        if (std::fabs(cents) < 0.05f) cents = 0;
        return cents;
    }
};

// The hardware ranks part 10 first, followed by 1..9 and 11..16.
inline unsigned priority(unsigned part) {
    return part == 9 ? 0 : part < 9 ? part + 1 : part;
}
} // namespace x68sc
