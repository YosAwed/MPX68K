#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace x68sc {

// Independent reader for the documented mk1 v1.20 control layout.
// Field reference: https://github.com/skjelten/emusc/wiki/SC%E2%80%9055-Control-ROM
// Preserve the encoded pitch fields until the scale and bias are calibrated.
enum class Loop : uint8_t { forward, alternating, once };

struct Sample {
    uint32_t address;
    uint16_t attackSkip;
    uint16_t length;
    uint16_t loopLength;
    Loop loop;
    uint8_t key;
    uint8_t level;
    uint16_t initialPitch;
    uint16_t sustainPitch;
};

struct Layer {
    uint16_t tone;
    uint16_t sampleIndex;
    Sample sample;
    std::array<uint8_t, 92> parameters;
};

struct VoicePlan {
    uint16_t instrument;
    std::array<uint8_t, 32> common;
    std::array<Layer, 2> layers;
    uint8_t mask;
    uint8_t key;
};

struct Drum {
    uint8_t level, group, pan, reverb, chorus, flags;
};

class ControlROM {
public:
    // Explicit layout selection. Accept a doubled dump only if both halves agree.
    // Own these bytes: the host's Swift Data pointers expire after loading.
    bool loadMk1V120(const uint8_t *bytes, size_t size);
    unsigned velocity(unsigned curve, unsigned input) const {
        if (curve >= 10 || input > 127 || data.empty()) return input;
        return data[0x3d1e8 + curve * 128 + input] & 127;
    }
    // Initial patch common and part blocks (mk1 layout).
    uint8_t patch(unsigned offset) const {
        return !data.empty() && offset < 0x748 ? data[0x3ca00 + offset] & 127 : 0;
    }
    // mk1 v1.21 macro records precede the control program.
    uint8_t effectPreset(bool chorus, unsigned index, unsigned field) const {
        if (data.empty() || index >= 8 || field >= (chorus ? 7u : 6u)) return 0;
        return data[chorus ? 64 + index * 7 + field : 16 + index * 6 + field] & 127;
    }
    bool melodic(unsigned bank, unsigned program, unsigned key, VoicePlan &out) const;
    bool percussion(unsigned kit, unsigned note, VoicePlan &out, Drum &drum) const;

private:
    std::vector<uint8_t> data;
    bool resolve(unsigned instrument, unsigned key, VoicePlan &out) const;
};

} // namespace x68sc
