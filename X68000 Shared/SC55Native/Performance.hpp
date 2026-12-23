#pragma once

#include "GS.hpp"
#include "Partial.hpp"

namespace x68sc {

// GS controller assignment: what each of the six sources does to a part.
struct ControllerMatrix {
    enum Source : unsigned { modulation, bend, channelPressure, keyPressure, first, second, sources };
    // Fields in the order of the GS address map (40 2n x0-xA): pitch, cutoff,
    // amplitude, then rate, pitch, filter and amplitude depth of both LFOs.
    static constexpr unsigned fields = 11;
    std::array<std::array<uint8_t, fields>, sources> amount{};
    // What each source adds. It is worked out when a message arrives, so a new
    // depth or bend range waits for the next message of its source.
    std::array<std::array<int, fields>, sources> added{};

    // 0..127, except for the 14-bit bend
    void set(unsigned source, int x) {
        for (unsigned f = 0; f < fields; ++f) added[source][f] = x ? contribution(source, f, x) : 0;
    }

    static bool centered(unsigned field) { return field < 4 || field == 7; }

    // Each source is rounded before the sum, in 1/127 of the parameter.
    int contribution(unsigned source, unsigned field, int x) const {
        const int depth = int(amount[source][field]) - (centered(field) ? 64 : 0);
        if (source == bend) {
            const unsigned scale = !field ? 0xfe16 : centered(field) ? 0x7f00 : 0x3f81;
            const unsigned size = unsigned(std::abs(x)) * 4u * unsigned(std::abs(depth)) >> 8;
            const int y = int(size * scale >> 16);
            return (x < 0) != (depth < 0) ? -y : y;
        }
        const int y = std::abs(depth) * x >> (!field ? 0 : centered(field) ? 1 : 2);
        return depth < 0 ? -y : y;
    }

    Controls sum(unsigned pressure) const {
        // Limit and conversion factor of the total.
        static constexpr struct { int limit; unsigned gain; } scale[] = {
            {0xbe8, 8 * 0xfbf8u}, {0xfa0, 8 * 0xc49cu}, {0xfa0, 16 * 0x820du},
            {0xfa0, 2 * 0xa7c7u}, {0xfc0, 2 * 0xbe7au}, {0xfc0, 2 * 0xc30du}, {0xfc0, 16 * 0x8105u},
            {0xfa0, 2 * 0xa7c7u}, {0xfc0, 2 * 0xbe7au}, {0xfc0, 2 * 0xc30du}, {0xfc0, 16 * 0x8105u},
        };
        int total[fields];
        for (unsigned f = 0; f < fields; ++f) {
            int x = 0;
            for (unsigned s = 0; s < sources; ++s) {
                if (s != keyPressure) x += added[s][f];
                else if (pressure) x += contribution(s, f, int(pressure));
            }
            const int y = int(1ull * unsigned(std::min(scale[f].limit, std::abs(x))) * scale[f].gain >> 16);
            total[f] = x < 0 ? -y : y;
        }
        Controls c;
        c.pitch = total[0];
        c.cutoff = total[1];
        c.amplitude = total[2];
        for (unsigned i = 0; i < 2; ++i) {
            c.lfo[i].rate = total[3 + 4 * i];
            c.lfo[i].pitch = total[4 + 4 * i];
            c.lfo[i].filter = total[5 + 4 * i];
            c.lfo[i].amplitude = total[6 + 4 * i];
        }
        return c;
    }
};

// SC-55 owner's manual, MIDI Implementation pp. 74-76.
// Keep selectors and tuning per part, including when several parts share an Rx channel.
struct Performance {
    ControllerMatrix matrix;
    unsigned fine = 8192, coarse = 64;
    bool nrpn = false, portamento = false;
    unsigned msb = 127, lsb = 127, time = 0;
    int source = -1;   // Portamento control: start key of the next note
    int previous = -1; // Last key played

    // 1/1000 semitones
    int tuning() const { return (int(fine) - 8192) * 1000 / 8192; }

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
            if (lsb == 0 && high)
                matrix.amount[ControllerMatrix::bend][0] = static_cast<uint8_t>(64 + std::min(24u, value));
            if (lsb == 1) fine = high ? (value << 7) | (fine & 127) : (fine & 0x3f80) | value;
            if (lsb == 2 && high) coarse = std::max(40u, std::min(88u, value));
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

// The hardware ranks part 10 first, followed by 1..9 and 11..16.
inline unsigned priority(unsigned part) {
    return part == 9 ? 0 : part < 9 ? part + 1 : part;
}
} // namespace x68sc
