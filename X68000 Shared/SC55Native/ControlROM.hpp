#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace x68sc {

// Independent reader for the documented mk1 v1.20 control layout. SC-155 and
// CM-300 share it; SC-55mkII moves only the effect presets and wave banks.
// Field reference: https://github.com/skjelten/emusc/wiki/SC%E2%80%9055-Control-ROM
// Preserve the encoded pitch fields until the scale and bias are calibrated.
enum class Model : uint8_t { mk1, mk2 };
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
    std::array<Layer, 2> layers; // Without a sample until one is selected
    uint8_t mask;
    uint8_t key;
};

struct Drum {
    uint8_t level, group, pan, reverb, chorus, flags;
};

class ControlROM {
public:
    // Accept a doubled mk1 dump only if both halves agree; mkII fills 512 KiB.
    // Own these bytes: the host's Swift Data pointers expire after loading.
    bool load(const uint8_t *bytes, size_t size);
    Model model() const { return kind; }
    unsigned velocity(unsigned curve, unsigned input) const {
        if (curve >= 10 || input > 127 || data.empty()) return input;
        return data[0x3d1e8 + curve * 128 + input] & 127;
    }
    // Initial patch common and part blocks (mk1 layout).
    uint8_t patch(unsigned offset) const {
        return !data.empty() && offset < 0x748 ? data[0x3ca00 + offset] & 127 : 0;
    }
    // Macro records precede the control program.
    uint8_t effectPreset(bool chorus, unsigned index, unsigned field) const {
        if (data.empty() || index >= 8 || field >= (chorus ? 7u : 6u)) return 0;
        const unsigned base = kind == Model::mk2 ? 0 : 16;
        return data[base + (chorus ? 48 + index * 7 : index * 6) + field] & 127;
    }
    // Velocity offset of each drum in instruments that share one program.
    unsigned drumVelocity(unsigned key) const { return data.empty() ? 0 : data[0x3d168 + (key & 127)]; }
    // Reverb register image of a character, and the pre-filter coefficients.
    unsigned effectWord(unsigned character, unsigned index) const {
        if (data.empty() || character >= 8 || index >= 26) return 0;
        const unsigned at = wordAt((kind == Model::mk2 ? 0x68 : 0x78) + 2 * character) + 2 * index;
        return at + 1 < data.size() ? wordAt(at) : 0;
    }
    unsigned effectFilter(unsigned index) const {
        return data.empty() ? 0x3f : wordAt((kind == Model::mk2 ? 0x78 : 0x88) + 2 * (index & 7));
    }
    // Curves over the key. The first group belongs to the amplitude, the
    // second to the filter and the third to the pitch envelope. The pointers come
    // from the ROM: a curve that leaves a damaged one counts as neutral.
    unsigned keyCurve(unsigned kind, unsigned curve, unsigned key) const {
        static constexpr unsigned at[] = {0xdc72, 0xdc92, 0xdcb2, 0, 0xdcf2, 0xdd12, 0xdd42, 0xdd62};
        const unsigned i = data.empty() ? 0 : curveStart(at[kind], curve) + key;
        return i < data.size() ? data[i] : 128;
    }
    unsigned cutoffKey(unsigned curve, unsigned key) const {
        const unsigned i = data.empty() ? 0 : curveStart(0xdcd2, curve) + 2 * key;
        return i + 1 < data.size() ? wordAt(i) : 0x4000;
    }
    unsigned pitchCurve(unsigned curve, unsigned key) const {
        const unsigned i = data.empty() ? 0 : curveStart(0xdd32, curve & 7) + 2 * key;
        return i + 1 < data.size() ? wordAt(i) : 0x8000;
    }
    // The bank or drum set that a selection really plays, or `none`.
    static constexpr unsigned none = 128;
    unsigned melodicBank(unsigned bank, unsigned program) const;
    unsigned drumSet(unsigned kit) const;
    bool melodic(unsigned bank, unsigned program, unsigned key, VoicePlan &out) const;
    // The multisample is chosen by the key after transposition and tracking.
    bool select(Layer &layer, unsigned key) const;
    bool percussion(unsigned kit, unsigned note, VoicePlan &out, Drum &drum) const;

private:
    unsigned curveStart(unsigned table, unsigned curve) const {
        const unsigned at = 0x30000 + table + (kind == Model::mk2 ? 0x10a : 0) + 2 * (curve & 15);
        return 0x30000 + wordAt(at);
    }
    unsigned wordAt(unsigned at) const { return unsigned(data[at]) << 8 | data[at + 1]; }
    std::vector<uint8_t> data;
    Model kind = Model::mk1;
    bool resolve(unsigned instrument, unsigned key, VoicePlan &out) const;
};

} // namespace x68sc
