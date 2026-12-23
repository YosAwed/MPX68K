#include "ControlROM.hpp"
#include <algorithm>

namespace x68sc {
namespace {
constexpr size_t romSize = 0x40000;

uint16_t word(const uint8_t *p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

// Each of two 64 KiB pages has its own instrument, tone and sample tables.
template<size_t Start, size_t End, size_t Stride>
const uint8_t *record(const uint8_t *rom, unsigned index) {
    static_assert(End <= 0x10000 && Start < End && (End - Start) % Stride == 0,
                  "Invalid control ROM table");
    constexpr size_t perPage = (End - Start) / Stride;
    if (index >= 2 * perPage) return nullptr;
    return rom + (1 + index / perPage) * 0x10000 + Start + (index % perPage) * Stride;
}

// mk1 decodes its three chips at wave banks 0, 2 and 4. mkII has a double-size
// chip at banks 0 and 1, followed by the other at bank 2.
bool usesMk2Banks(const uint8_t *rom) {
    bool found = false;
    for (size_t page : {0x10000, 0x20000})
        for (size_t i = page + 0xdec0; i < page + 0x10000; i += 16) {
            const unsigned bank = (rom[i + 1] >> 4) & 7;
            if (rom[i + 10] > 2) continue; // Unused record
            if (bank > 2) return false;
            found |= bank == 1;
        }
    return found;
}
} // namespace

bool ControlROM::load(const uint8_t *bytes, size_t size) {
    if (!bytes || (size != romSize && size != 2 * romSize)) return false;
    ControlROM candidate;
    if (size == 2 * romSize && !std::equal(bytes, bytes + romSize, bytes + romSize)) {
        if (!usesMk2Banks(bytes)) return false;
        candidate.kind = Model::mk2;
    }
    // Every table lies in the first half; the rest of a mkII ROM is firmware.
    candidate.data.assign(bytes, bytes + romSize);
    VoicePlan plan;
    // Structural sanity check, not firmware identification.
    if (!candidate.melodic(0, 0, 60, plan)) return false;
    for (unsigned i = 0; i < 2; ++i)
        if (plan.mask & (1u << i) && !candidate.select(plan.layers[i], 60)) return false;
    data.swap(candidate.data);
    kind = candidate.kind;
    return true;
}

bool ControlROM::select(Layer &layer, unsigned key) const {
    const auto tone = record<0xbd00, 0xdec0, 60>(data.data(), layer.tone);
    if (data.empty() || !tone) return false;

    // Layout: 12-byte name, 16 inclusive upper keys, 16 big-endian references.
    unsigned split = 0;
    while (split < 16 && key > tone[12 + split]) ++split;
    if (split == 16) return false;
    const auto index = word(tone + 28 + 2 * split);
    const auto s = record<0xdec0, 0x10000, 16>(data.data(), index);
    if (!s || s[10] > 2 || s[11] > 127 || s[0] > 127) return false;
    layer.sampleIndex = index;
    layer.sample = {
        (uint32_t(s[1]) << 16) | word(s + 2), word(s + 4), word(s + 6),
        word(s + 8), static_cast<Loop>(s[10]), s[11], s[0], word(s + 12), word(s + 14)
    };
    return true;
}

bool ControlROM::resolve(unsigned instrument, unsigned key, VoicePlan &out) const {
    if (key > 127) return false;
    const auto p = record<0, 0xbd00, 216>(data.data(), instrument);
    if (!p || !p[18] || p[18] > 3) return false;
    VoicePlan plan{};
    plan.instrument = static_cast<uint16_t>(instrument);
    plan.key = static_cast<uint8_t>(key);
    plan.mask = p[18];
    std::copy_n(p, plan.common.size(), plan.common.begin());
    for (unsigned i = 0; i < 2; ++i) {
        const auto params = p + 32 + 92 * i;
        auto &layer = plan.layers[i];
        std::copy_n(params, layer.parameters.size(), layer.parameters.begin());
        layer.tone = word(params + 2);
        if (!record<0xbd00, 0xdec0, 60>(data.data(), layer.tone)) plan.mask &= ~(1u << i);
    }
    if (!plan.mask) return false;
    out = plan;
    return true;
}

// A missing variation plays the tone of the next lower multiple of eight, and
// then the capital tone. Sound effects and the MT-32 banks have no substitute,
// and neither has any tone of the mkII.
unsigned ControlROM::melodicBank(unsigned bank, unsigned program) const {
    if (data.empty() || bank > 127 || program > 127) return none;
    const auto defined = [&](unsigned b) { return word(data.data() + 0x30000 + b * 256 + program * 2) != 0xffff; };
    if (defined(bank)) return bank;
    if (program >= 120 || bank >= 64 || kind == Model::mk2) return none;
    if (defined(bank & 0x38)) return bank & 0x38;
    return defined(0) ? 0 : none;
}
unsigned ControlROM::drumSet(unsigned kit) const {
    if (data.empty() || kit > 127) return none;
    if (data[0x38000 + kit] != 0xff) return kit;
    return kit < 64 && kind != Model::mk2 && data[0x38000 + (kit & 0x38)] != 0xff ? kit & 0x38 : none;
}

bool ControlROM::melodic(unsigned bank, unsigned program, unsigned key, VoicePlan &out) const {
    if (data.empty() || bank > 127 || program > 127) return false;
    // The three highest keys play extra sounds of the instrument, if present.
    if (key >= 125) {
        VoicePlan base;
        if (!melodic(bank, program, 60, base)) return false;
        const auto extra = &base.common[0x14 + 2 * (key - 125)];
        return resolve(word(extra), base.common[0x1a + key - 125], out);
    }
    const size_t offset = 0x30000 + bank * 256 + program * 2;
    return resolve(word(data.data() + offset), key, out);
}

bool ControlROM::percussion(unsigned kit, unsigned note, VoicePlan &out, Drum &drum) const {
    if (data.empty() || kit > 127 || note > 127) return false;
    const unsigned index = data[0x38000 + kit];
    constexpr unsigned kitSize = 1164;
    if (index >= (0x3c028 - 0x38080) / kitSize) return false;
    const auto p = data.data() + 0x38080 + index * kitSize;
    if (!resolve(word(p + note * 2), p[384 + note], out)) return false;
    drum = {p[256 + note], p[512 + note], p[640 + note], p[768 + note],
            p[896 + note], p[1024 + note]};
    return true;
}
} // namespace x68sc
