#pragma once
#include "SamplePlayer.hpp"
#include <algorithm>

namespace x68sc {

// Pin mapping reference: Kitrinx / NewRisingSun, SC55_Soundfont main.c
// https://github.com/Kitrinx/SC55_Soundfont/blob/main/main.c#L405-L447
// NewRisingSun is credited for the address mapping. See ../../SC55Native.md
// for the inverse address permutation and data-bit weights.
// Decode to floating point at load time to preserve all mantissa/exponent bits.
class WaveROM {
    static constexpr size_t chipSize = 1u << 20;
    // Prefix sums allow overlapping instruments to have independent origins.
    // Double retains the exact binary fractions even across an entire chip.
    std::vector<double> pcm;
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
        pcm.resize(3 * chipSize);
        double sum[3]{};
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
                    // Accumulate source deltas before resampling. Integrating
                    // output frames instead changes gain with note pitch.
                    sum[chip] += value * (1 << exponent) / 131072.0;
                    pcm[chip * chipSize + base + i] = sum[chip];
                }
            }
        }
        return true;
    }

    bool play(const Sample &s, SamplePlayer &player) const {
        const unsigned bank = (s.address >> 20) & 7;
        if (model == Model::mk1 && (bank & 1)) return false;
        const unsigned chip = model == Model::mk1 ? bank / 2 : bank;
        if (chip > 2) return false;
        const size_t offset = s.address & (chipSize - 1);
        // A full-span alternating loop uses both endpoints (including
        // frame zero). Its loop distance equals the last frame index.
        const bool fullSpan = s.loop == Loop::alternating && s.loopLength == s.length;
        const size_t frames = size_t(s.length) + (s.loop == Loop::once || fullSpan);
        if (!frames || frames > chipSize - offset) return false;
        const size_t index = chipSize * chip + offset;
        if (index >= pcm.size()) return false;
        return player.start(pcm.data(), pcm.size(), index, frames, s.loop,
                            size_t(s.loopLength) + 1, 0, offset ? pcm[index-1] : 0);
    }
};
} // namespace x68sc
