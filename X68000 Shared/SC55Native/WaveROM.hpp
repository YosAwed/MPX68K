#pragma once

#include "Chip.hpp"
#include "ControlROM.hpp"

namespace x68sc {

// Pin mapping reference: Kitrinx / NewRisingSun, SC55_Soundfont main.c
// https://github.com/Kitrinx/SC55_Soundfont/blob/main/main.c#L405-L447
// NewRisingSun is credited for the address mapping. See ../../SC55Native.md
// for the inverse address permutation and data-bit weights.
class WaveROM {
    static constexpr size_t chipSize = 1u << 20;
    std::vector<int32_t> deltas; // Expanded DPCM steps of all three chips
    Model model = Model::mk1;

    static size_t physical(size_t logical) {
        if (logical < 32) return logical;
        // Logical bit driven at each physical address pin A0 ... A19.
        constexpr unsigned pin[] = {1,4,0,2,3,15,10,17,14,5,7,12,16,6,18,11,13,9,8,19};
        size_t address = 0;
        for (unsigned i = 0; i < 20; ++i)
            address |= ((logical >> pin[i]) & 1u) << i;
        return address;
    }

public:
    // For mkII, a and b are the two halves of the 2 MiB chip.
    bool load(const uint8_t *a, const uint8_t *b, const uint8_t *c, size_t bytes, Model kind) {
        if (!a || !b || !c || bytes != chipSize) return false;
        std::array<unsigned, 256> bus{};
        constexpr unsigned bitWeight[] = {2,128,1,64,4,8,32,16};
        for (unsigned x = 0; x < bus.size(); ++x)
            for (unsigned i = 0; i < 8; ++i)
                if (x & (1u << i)) bus[x] += bitWeight[i];

        const uint8_t *chips[] = {a, b, c};
        model = kind;
        deltas.resize(3 * chipSize);
        for (size_t base = 0; base < chipSize; base += 32) {
            const auto scaleAddress = physical(base / 32);
            for (size_t i = 0; i < 32; ++i) {
                const auto source = physical(base + i);
                for (unsigned chip = 0; chip < 3; ++chip) {
                    const auto raw = chips[chip];
                    const unsigned scales = bus[raw[scaleAddress]];
                    const unsigned exponent = (scales >> (i < 16 ? 0 : 4)) & 15;
                    const int mantissa = static_cast<int>(bus[raw[source]]);
                    const int value = mantissa < 128 ? mantissa : mantissa - 256;
                    deltas[chip * chipSize + base + i] = value * (1 << exponent);
                }
            }
        }
        return true;
    }

    // Positions of the first, loop and last sample. The attack skip only
    // applies to a partial that is restarted while it sounds.
    bool locate(const Sample &s, uint32_t &first, uint32_t &loop, uint32_t &last) const {
        const unsigned bank = (s.address >> 20) & 7;
        if (model == Model::mk1 && (bank & 1)) return false;
        const unsigned chip = model == Model::mk1 ? bank / 2 : bank;
        const size_t offset = s.address & (chipSize - 1);
        if (chip > 2 || offset + s.length >= chipSize || s.loopLength > s.length) return false;
        first = uint32_t(chip * chipSize + offset);
        last = first + s.length;
        loop = last - s.loopLength;
        return true;
    }

    bool start(const Sample &s, ChipVoice &voice, bool skipAttack = false) const {
        uint32_t first, loop, last;
        if (!locate(s, first, loop, last)) return false;
        if (skipAttack) first = std::min(first + s.attackSkip, loop);
        voice.start(deltas.data(), first, loop, last, s.loop == Loop::alternating);
        return true;
    }
};
} // namespace x68sc
