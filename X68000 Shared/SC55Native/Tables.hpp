#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace x68sc {

// Conversion tables of the control program. They are the same in every known
// CPU ROM, but the code around them moves them. Addresses refer to SC-55 v1.21.
class Tables {
    std::vector<uint8_t> rom;
    unsigned shift = 0; // Subtracted from the v1.21 address of the main block.
    unsigned track = 0; // Pitch tracking lies outside that block.
    int tuning = 0;     // Makes up for the clock of the sound chip.
    double clock = 32000;

    struct Layout { unsigned shift, track; int tuning; double clock; };

    static const Layout *find(const uint8_t *rom, size_t size) {
        static constexpr Layout known[] = {
            {0, 0x14c6, 0, 32000},                     // SC-55 v1.21
            {0x1e, 0x14e8, 0, 32000},                  // SC-155
            {0x28c, 0x1310, -587, 24000000 / 725.},     // SC-55mkII
        };
        if (!rom || size != 0x8000) return nullptr;
        for (const auto &layout : known) {
            // A half sine from 0 to 0 and unity tracking at its center entry.
            const auto sine = rom + 0x7412 - layout.shift;
            bool match = sine[0] <= 8 && sine[64] >= 100 && sine[128] <= 8 &&
                         rom[layout.track + 20] == 0x7f && rom[layout.track + 21] == 0xff;
            for (unsigned i = 0; match && i < 64; ++i)
                match = sine[i] <= sine[i + 1] && sine[128 - i] <= sine[127 - i];
            if (match) return &layout;
        }
        return nullptr;
    }

    unsigned byte(unsigned at, unsigned i) const { return rom[at - shift + i]; }
    unsigned word(unsigned at, unsigned i) const {
        return byte(at, 2 * i) << 8 | byte(at, 2 * i + 1);
    }

public:
    // The tables are read as data. ROM code is never executed.
    bool load(const uint8_t *bytes, size_t size) {
        const auto layout = find(bytes, size);
        if (!layout) return false;
        rom.assign(bytes, bytes + size);
        shift = layout->shift;
        track = layout->track;
        tuning = layout->tuning;
        clock = layout->clock;
        return true;
    }

    // Samples per second of the sound chip.
    double rate() const { return clock; }
    // v1.21 or SC-155, whose control programs share their tables and timing.
    bool isMk1() const { return clock == 32000 && !rom.empty(); }
    // Time the control program needs, relative to v1.21: 20 or 24 MHz.
    double latency() const { return clock > 32000 ? 20. / 24 : 1; }

    unsigned share(unsigned steps) const { return byte(0x679a, std::min(20u, steps)); }
    unsigned rateExponent(unsigned e) const { return byte(0x67ba, e); }
    unsigned timeFactor(unsigned i) const { return word(0x67c6, i & 255); }
    unsigned keyLevel(unsigned i) const { return byte(0x69c6, i); }
    unsigned shortRate(unsigned ticks) const { return byte(0x6b06, ticks); }
    unsigned attenuation(unsigned i) const { return byte(0x6b0f, i & 127); }
    unsigned level(unsigned i) const { return byte(0x6b8f, i); }
    unsigned pan(unsigned i) const { return byte(0x6c8f, i); }
    unsigned curve(unsigned x) const { // Linear interpolation, 16-bit argument
        const unsigned a = word(0x6d10, x >> 8), b = word(0x6d10, (x >> 8) + 1);
        return a + ((b - a) * (x & 255) >> 8);
    }
    unsigned time(unsigned i) const { return word(0x6f12, i); }
    unsigned lfoRate(unsigned i) const { return word(0x7012, i); }
    unsigned lfoTime(unsigned i) const { return word(0x7112, i); }
    unsigned filterDepth(unsigned i) const { return word(0x7212, i); }
    unsigned pitchDepth(unsigned i) const { return word(0x7312, i); }
    unsigned sine(unsigned i) const { return byte(0x7412, i); }
    unsigned lfoShape(unsigned i) const { return byte(0x7493, i); }
    unsigned cutoffKey(unsigned i) const { return word(0x74d2, std::min(20u, i)); }
    unsigned cutoffVelocity(unsigned i) const { return word(0x74fc, std::min(10u, i)); }
    unsigned filterRange(unsigned i) const { return word(0x7512, i); }
    unsigned cutoff(unsigned x) const { // Linear interpolation, 15-bit argument
        const unsigned a = word(0x7612, x >> 8), b = word(0x7612, (x >> 8) + 1);
        return 2 * (a + ((b - a) * (x & 255) >> 8));
    }
    unsigned cutoffStep(unsigned i) const { return word(0x7612, i); }
    unsigned dampingLimit(unsigned i) const { return byte(0x7714, i); }
    unsigned cutoffLimit(unsigned i) const { return byte(0x7816, i); }
    unsigned pitchBase(unsigned i) const { return word(0x78c6, std::min(10u, i)); }
    unsigned pitchSlope(unsigned i) const { return word(0x78dc, std::min(10u, i)); }
    unsigned pitchRange(unsigned i) const { return word(0x78f2, i); }
    unsigned amount(unsigned i) const { return byte(0x79f2, std::min(64u, i)); }
    unsigned portamento(unsigned i) const { return word(0x7a32, i); }
    unsigned fineRatio(unsigned i) const { return word(0x7b7a, i); }
    unsigned coarseRatio(unsigned i) const { return word(0x7d7a, i); }
    unsigned tracking(unsigned i) const {
        const unsigned at = track + 2 * std::min(20u, i);
        return unsigned(rom[at]) << 8 | rom[at + 1];
    }

    // Playback increment for a distance in 1/1000 semitones. 16384 is unity.
    unsigned increment(int distance) const {
        constexpr int octave = 12000;
        const int x = distance + tuning - octave;
        if (x >= octave) return 0xffff;
        unsigned right = 0, r = unsigned(x);
        if (x < 0) {
            right = unsigned(-x + octave - 1) / octave;
            r = unsigned(x + int(right) * octave);
        }
        const unsigned c = coarseRatio(r >> 8);
        const unsigned ratio = std::min(0xffffu, c + (fineRatio(r & 255) * c >> 22));
        return right < 16 ? ratio >> right : 0;
    }
};

} // namespace x68sc
