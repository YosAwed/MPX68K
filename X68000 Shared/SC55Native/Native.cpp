#include "../SC55/SC55Bridge.h"
#include "WaveROM.hpp"
#include "OutputStage.hpp"
#include "Performance.hpp"
#include <memory>

namespace {
using namespace x68sc;

struct Voice {
    SamplePlayer player;
    Glide glide;
    Parameters original{};
    uint8_t baseRate = 0, key = 0, velocity = 0;
    float filterVelocity = 0;
    Stereo last;
    uint64_t age = 0;
    double initial = 0, sustain = 0;
    float level = 0, ratio = 1, ratioDelta = 0;
    Envelope amp, cutoff, pitchEnvelope;
    Filter filter;
    LFO lfo[2];
    float vibrato[2]{}, wah[2]{}, tremolo[2]{};
    unsigned frame = 0;
    unsigned channel = 0, note = 0;
    bool keyUp = false, acceptsOff = true;
    unsigned group = 0, choke = 0;
    int panOffset = 0, randomPan = 64;
    Stereo pan, targetPan;
    float hallSend = 0, chorusSend = 0;
    unsigned panFrames = 0, sendFrames = 0;
    float reverb = 1, chorus = 1;

    void position(const PanLaw &law, int partPan, int masterPan, bool smooth = false) {
        targetPan = law.position(masterPan + (partPan == 0 ? randomPan : partPan + panOffset));
        panFrames = smooth ? 128 : 0;
        if (!smooth) pan = targetPan;
    }

    // Smooth changes over 2 ms, starting from the instantaneous mix.
    void updateMix(float hall, float mod) {
        if (panFrames) {
            pan.left += (targetPan.left - pan.left) / panFrames;
            pan.right += (targetPan.right - pan.right) / panFrames;
            --panFrames;
        }
        if (sendFrames) {
            hallSend += (hall - hallSend) / sendFrames;
            chorusSend += (mod - chorusSend) / sendFrames;
            --sendFrames;
        }
    }

    // Recalculate from the original patch, preserving phase, filter memory,
    // and progress through the current envelope segment during live edits.
    void refreshTone(const PartEdit &edit, const ModTables &lut) {
        auto p = original;
        std::array<uint8_t, 32> common{};
        common[15] = baseRate;
        edit.modify(common, p);
        filter.start(p, key, filterVelocity, lut);
        Envelope shape;
        shape.start(p, true, key, velocity, lut);
        std::copy_n(shape.segments, 5, amp.segments);
        shape.start(p, false, key, velocity, lut);
        std::copy_n(shape.segments, 5, cutoff.segments);
        const unsigned speed = common[15] & 127;
        lfo[0].step = lut.valid ? lut.rate[speed] / 65535.f : 0.002f * std::exp2(speed / 16.f);
        const unsigned amount = p[14] & 127;
        vibrato[0] = (p[14] & 128 ? -1.f : 1.f) * (lut.valid ? lut.pitch[amount] * 0.1f : amount);
    }

    void release() {
        amp.release();
        cutoff.release();
        pitchEnvelope.release();
    }

    float render(const ModTables &lut, float wheel, double tuning, float pitch) {
        if (!frame) for (auto &osc : lfo) osc.tick(lut);
        const float a = lfo[0].value(frame), b = lfo[1].value(frame);
        const float envelopeCents = pitchEnvelope.next();
        if (frame % Filter::interval == 0) {
            const float cents = pitch + envelopeCents + glide.advance() + a * (vibrato[0] + wheel * 50) + b * vibrato[1];
            ratioDelta = (std::exp2(cents / 1200.f) - ratio) / Filter::interval;
        }
        ratio += ratioDelta;
        const float raw = player.next(initial * ratio * tuning, sustain * ratio * tuning);
        const float tone = filter.process(raw, cutoff.next(), a * wah[0] + b * wah[1], frame, lut);
        const float gain = amp.next();
        if (amp.held() && gain == 0) player.stop();
        frame = (frame + 1) % tickFrames;
        float gate = 1;
        if (choke) {
            gate = choke / 128.f;
            if (!--choke) player.stop();
        }
        return gate * tone * level * gain * limit(1 + a * tremolo[0] + b * tremolo[1], 0, 2);
    }
};

struct Channel {
    PartEdit edit;
    Performance performance;
    float expression = 1;
    unsigned bank = 0, program = 0;
    float volume = 1, wheel = 0;
    bool sustain = false;
    int pan = 64;
    float reverb = 0, chorus = 0;
};

struct Synth {
    GSStream gs;
    std::array<std::array<DrumEdit, 128>, 2> maps{};
    double tuning = 1;
    float masterVolume = 1;
    int masterShift = 0, masterPan = 0;
    ModTables lut;
    ControlROM control;
    WaveROM waves;
    StereoEffects effects;
    OutputStage output;
    // Fixed transport/synthesis latency from the dry v1.21 A/B fixture.
    // Delay both channels together, independently of the host buffer size.
    std::array<Stereo, 176> latency{};
    unsigned latencyIndex = 0;
    PanLaw panLaw;
    uint32_t randomState = 1;
    // mk1 plays 24 partials and mkII 28. Slots past the limit stay idle.
    std::array<Voice, 28> voices{};
    size_t polyphony = 24;
    std::array<Channel, 16> channels{};
    std::array<unsigned, 16> reserve{};
    uint64_t sequence = 0;
    Stereo fade;
    unsigned status = 0, first = 0;
    bool pending = false;

    void reset() {
        gs = {};
        maps = {};
        masterShift = masterPan = 0;
        tuning = masterVolume = 1;
        voices = {};
        channels = {};
        randomState = 1;
        effects.reset(control);
        output = {};
        latency = {};
        latencyIndex = 0;
        for (unsigned i = 0; i < channels.size(); ++i) {
            // GS part order: 10, 1 through 9, 11 through 16.
            const unsigned part = priority(i);
            reserve[part] = control.patch(0x18 + part);
            const unsigned base = 0x48 + 112 * part;
            channels[i].edit.rx = i;
            channels[i].edit.rhythm = i == 9;
            channels[i].volume = control.patch(base + 8) / 127.f;
            channels[i].pan = control.patch(base + 9);
            channels[i].chorus = control.patch(base + 14) / 127.f;
            channels[i].reverb = control.patch(base + 15) / 127.f;
        }
        unsigned total = 0;
        for (auto n : reserve) total += n;
        if (total > polyphony) reserve.fill(0);
        fade = {};
        sequence = status = 0;
        pending = false;
    }

    // Plan both partials before overwriting a slot. A note must never steal
    // its own first layer or consume a different part's reserved minimum.
    bool allocate(unsigned ch, const std::array<Voice, 2> &incoming, unsigned count) {
        if (!count) return false;
        std::array<unsigned, 16> used{};
        for (const auto &v : voices) if (v.player.active()) ++used[v.channel];
        size_t slots[2] = {polyphony, polyphony};
        for (unsigned layer = 0; layer < count; ++layer) {
            size_t &slot = slots[layer];
            for (size_t i = 0; i < polyphony; ++i) {
                if (layer && i == slots[0]) continue;
                const Voice &v = voices[i];
                if (!v.player.active()) { slot = i; break; }
                if (used[v.channel] <= reserve[priority(v.channel)]) continue;
                if (slot == polyphony || priority(v.channel) > priority(voices[slot].channel) ||
                    (v.channel == voices[slot].channel && v.age < voices[slot].age)) slot = i;
            }
            // All other parts are protected. Reuse the oldest slot of our own part.
            if (slot == polyphony) {
                for (size_t i = 0; i < polyphony; ++i) {
                    if ((layer && i == slots[0]) || voices[i].channel != ch) continue;
                    if (slot == polyphony || voices[i].age < voices[slot].age) slot = i;
                }
            }
            if (slot == polyphony) return false;
            if (voices[slot].player.active()) --used[voices[slot].channel];
        }
        for (unsigned i = 0; i < count; ++i) {
            auto &slot = voices[slots[i]];
            if (slot.player.active()) {
                // Smooth the discontinuity without running an extra oscillator.
                fade.left += slot.last.left;
                fade.right += slot.last.right;
            }
            slot = incoming[i];
            slot.age = ++sequence;
        }
        return true;
    }

    bool trigger(unsigned ch, unsigned note, unsigned velocity) {
        VoicePlan plan{};
        Channel &part = channels[ch];
        const auto &edit = part.edit;
        if (note < edit.low || note > edit.high) return false;
        velocity = limit(velocity * edit.velocityDepth / 64.f + 2 * (int(edit.velocityOffset) - 64), 1, 127);
        const int key = int(note) + edit.shift + masterShift;
        float level = 1;
        Drum drum{};
        if (edit.rhythm) {
            if (!control.percussion(part.program, note, plan, drum)) return false;
            maps[edit.rhythm-1][note].apply(drum, plan.key);
            if (!(drum.flags & 16)) return false;
            if (drum.group) {
                for (auto &v : voices)
                    if (v.channel == ch && v.group == drum.group && !v.choke) v.choke = 128;
            }
            level *= drum.level / 127.0f;
        } else if (!control.melodic(part.bank, part.program, key, plan)) {
            return false;
        }
        randomState = 1664525u * randomState + 1013904223u;
        const int randomPan = randomState >> 25;
        std::array<Voice, 2> incoming{};
        unsigned count = 0;
        const int drumPitch = edit.rhythm ? maps[edit.rhythm-1][note].pitch : 0;
        for (unsigned i = 0; i < 2; ++i) {
            if (!(plan.mask & (1u << i))) continue;
            const Sample &s = plan.layers[i].sample;
            auto p = plan.layers[i].parameters;
            auto common = plan.common;
            edit.modify(common, p);
            Voice v{};
            if (!waves.play(s, v.player)) continue;
            v.player.smoothBypass = (p[39] & 3) == 3;
            // 32 kHz source, 64 kHz host. Pitch units provisionally 0.1 cent.
            // Key follow affects playback pitch, never the multisample split.
            const double trackedKey = 60 + (int(plan.key) - 60) * lut.pitchTracking(p[13]);
            auto step = [&](int pitch) {
                const double keys = trackedKey - int(s.key) + drumPitch + (p[10] - 64);
                const double fine = (p[11] - 64) * 0.01 + (pitch - 1024) / 1000.0;
                return 0.5 * std::exp2((keys + fine + edit.tuning[plan.key % 12] * 0.01) / 12.0);
            };
            v.initial = step(s.initialPitch);
            // Preserve sample tuning across the loop. Treat the second field as relative (v1.21 C4).
            v.sustain = step(int(s.initialPitch) + int(s.sustainPitch) - 1024);
            if (!edit.rhythm) v.glide.start(part.performance, note, lut);
            v.pitchEnvelope.startPitch(p, plan.key, velocity, lut);
            v.ratio = std::exp2((part.performance.cents + v.glide.cents + v.pitchEnvelope.value) / 1200.f);
            v.channel = ch;
            v.note = note;
            v.randomPan = randomPan;
            v.panOffset = (p[9] & 127) - 64;
            if (edit.rhythm) {
                v.group = drum.group;
                v.acceptsOff = drum.flags & 1;
                v.panOffset += drum.pan ? (drum.pan & 127) - 64 : randomPan - 64;
                v.reverb = (drum.reverb & 127) / 127.f;
                v.chorus = (drum.chorus & 127) / 127.f;
            }
            v.position(panLaw, part.pan, masterPan);
            v.hallSend = part.reverb;
            v.chorusSend = part.chorus;
            // Approximate the stronger attenuation of quiet low-pass layers.
            // High-pass noise layers retain their original gain.
            const float partialGain = lut.gain(p[69]);
            v.level = level * lut.gain(s.level) * lut.gain(plan.common[12]) *
                      partialGain * ((p[39] & 3) ? 1.f : partialGain) *
                      lut.gain(control.velocity(p[64], velocity));
            v.amp.start(p, true, plan.key, velocity, lut);
            v.cutoff.start(p, false, plan.key, velocity, lut);
            v.original = plan.layers[i].parameters;
            v.baseRate = plan.common[15];
            v.key = plan.key;
            v.velocity = velocity;
            v.filterVelocity = control.velocity(p[36], velocity) / 127.f;
            v.filter.start(p, plan.key, v.filterVelocity, lut);
            v.lfo[0].start(common.data() + 14, lut, note + ch * 128);
            v.lfo[1].start(p.data() + 4, lut, note + i * 128 + 2048);
            for (unsigned j = 0; j < 2; ++j) {
                auto depth = [](unsigned x) { return (x & 128) ? -1.f : 1.f; };
                const unsigned pitch = p[14+j] & 127, tvf = p[42+j] & 127;
                v.vibrato[j] = depth(p[14+j]) * (lut.valid ? lut.pitch[pitch] * 0.1f : pitch);
                v.wah[j] = depth(p[42+j]) * (lut.valid ? lut.filter[tvf] / 256.f : tvf / 8.f);
                v.tremolo[j] = depth(p[72+j]) * (p[72+j] & 127) / 127.f;
            }
            incoming[count++] = v;
        }
        if (!allocate(ch, incoming, count)) return false;
        part.performance.previous = note;
        part.performance.source = -1;
        return true;
    }

    void controlChange(unsigned ch, unsigned number, unsigned value) {
        auto &part = channels[ch];
        auto &perf = part.performance;
        const auto oldTone = part.edit.tone;
        switch (number) {
            case 5: if (part.edit.receivePortamento) perf.time = value; break;
            case 65: if (part.edit.receivePortamento) perf.portamento = value >= 64; break;
            case 84: if (part.edit.receivePortamento) perf.source = value; break;
            case 98: case 99: case 100: case 101:
                if (number < 100 ? part.edit.receiveNRPN : part.edit.receiveRPN)
                    perf.select(number, value);
                break;
            case 6: case 38:
                if (perf.nrpn ? part.edit.receiveNRPN : part.edit.receiveRPN)
                    perf.dataEntry(number == 6, value, part.edit,
                                   part.edit.rhythm ? maps[part.edit.rhythm-1].data() : nullptr);
                break;
            case 121:
                perf.bend = 0;
                perf.update();
                perf.msb = perf.lsb = 127;
                perf.portamento = false;
                perf.source = perf.previous = -1;
                part.expression = 1;
                part.wheel = 0;
                part.sustain = false;
                break;
            case 0: part.bank = value; break;
            case 1: part.wheel = value / 127.f; break;
            case 7: part.volume = value / 127.f; break;
            case 10: part.pan = value; break;
            case 11: part.expression = value / 127.f; break;
            case 64: part.sustain = value >= 64; break;
            case 91: part.reverb = value / 127.f; break;
            case 93: part.chorus = value / 127.f; break;
        }
        for (auto &v : voices) {
            if (v.channel != ch) continue;
            if (oldTone != part.edit.tone && v.player.active()) v.refreshTone(part.edit, lut);
            if (number == 10) v.position(panLaw, part.pan, masterPan, true);
            if (number == 91 || number == 93) v.sendFrames = 128;
            if (number == 121 || (number == 65 && part.edit.receivePortamento && !perf.portamento))
                v.glide = {};
            if (number == 120) v.player.stop();
            if (number == 123) v.keyUp = true;
            if (v.keyUp && !part.sustain) v.release();
        }
    }

    // Address map: Roland GS model 42H, patch common and patch part.
    void applyGS() {
        if (!gs.complete()) return;
        const unsigned page = gs.data[5], start = gs.data[6];
        const auto *values = gs.data.data() + 7;
        const unsigned count = gs.used - 8;
        if (gs.data[4] == 0x41) {
            const unsigned map = page >> 4, field = page & 15;
            if (map > 1 || field < 1 || field > 8) return;
            if (field >= 7)
                for (unsigned i = 0; i < count; ++i) if (values[i] > 1) return;
            for (unsigned i = 0; i < count; ++i)
                maps[map][start+i].fields[field-1] = values[i];
            return;
        }
        if (gs.data[4] != 0x40) return;
        if (page == 0 && start == 0x7f && count == 1) {
            if (values[0] == 0) reset();
            return;
        }
        if (page == 0) {
            if (start + count > 7 || (start < 4 && (start || count < 4))) return;
            unsigned tune = 0;
            for (unsigned i = 0; i < count; ++i) {
                const unsigned addr = start+i, x = values[i];
                if (addr < 4) {
                    if (x > 15) return;
                    tune = 16*tune + x;
                }
                if (addr == 5 && (x < 40 || x > 88)) return;
                if (addr == 6 && !x) return;
            }
            if (!start) {
                if (tune < 24 || tune > 2024) return;
                tuning = std::exp2((int(tune) - 1024) / 12000.0);
            }
            for (unsigned i = 0; i < count; ++i) {
                if (start+i == 4) masterVolume = values[i] / 127.f;
                if (start+i == 5) masterShift = values[i] - 64;
                if (start+i == 6) {
                    masterPan = values[i] - 64;
                    for (auto &v : voices)
                        v.position(panLaw, channels[v.channel].pan, masterPan, true);
                }
            }
            return;
        }
        if (page == 1 && start >= 0x10 && start + count <= 0x20) {
            auto next = reserve;
            std::copy_n(values, count, next.begin() + (start - 0x10));
            unsigned total = 0;
            for (auto n : next) total += n;
            if (total <= polyphony) reserve = next;
            return;
        }
        if (page == 1 && start >= 0x30 && start + count <= 0x40) {
            for (unsigned i = 0; i < count; ++i) {
                const unsigned n = start+i;
                if ((n <= 0x32 || n == 0x38 || n == 0x39) && values[i] > 7) return;
            }
            effects.write(control, start-0x30, values, count);
            return;
        }
        if (page < 0x10 || page > 0x1f) return;
        const unsigned index = page & 15;
        const unsigned ch = index == 0 ? 9 : index <= 9 ? index-1 : index;
        auto &part = channels[ch];
        auto &edit = part.edit;
        const auto oldTone = edit.tone;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned n = start+i, x = values[i];
            if ((n == 2 && x > 16) || (n == 0x15 && x > 2) ||
                (n == 0x16 && (x < 40 || x > 88)) ||
                ((n == 3 || n == 5 || n == 6 || n == 8 || n == 9 || n == 10 || n == 16) && x > 1)) return;
        }
        for (unsigned i = 0; i < count; ++i) {
            const unsigned n = start+i;
            const int x = values[i];
            switch (n) {
                case 0: part.bank = x; break;
                case 1: part.program = x; break;
                case 2:
                    if (edit.rx != unsigned(x)) controlChange(ch, 120, 0);
                    edit.rx = x;
                    break;
                case 3: edit.receiveBend = x; break;
                case 9: edit.receiveRPN = x; break;
                case 10: edit.receiveNRPN = x; break;
                case 16: edit.receivePortamento = x; break;
                case 5: edit.programs = x; break;
                case 6: edit.controllers = x; break;
                case 8:
                    if (!x) controlChange(ch, 120, 0);
                    edit.notes = x;
                    break;
                case 0x15: edit.rhythm = x; break;
                case 0x16: edit.shift = x - 64; break;
                case 0x19: controlChange(ch, 7, x); break;
                case 0x1a: edit.velocityDepth = x; break;
                case 0x1b: edit.velocityOffset = x; break;
                case 0x1c: controlChange(ch, 10, x); break;
                case 0x1d: edit.low = x; break;
                case 0x1e: edit.high = x; break;
                case 0x21: controlChange(ch, 93, x); break;
                case 0x22: controlChange(ch, 91, x); break;
                default:
                    if (n >= 0x30 && n <= 0x37) edit.tone[n-0x30] = x - 64;
                    if (n >= 0x40 && n <= 0x4b) edit.tuning[n-0x40] = x - 64;
            }
        }
        if (edit.tone != oldTone) {
            for (auto &v : voices)
                if (v.channel == ch && v.player.active()) v.refreshTone(edit, lut);
        }
    }

    void receive(unsigned byte) {
        if (byte >= 0xf8) {
            if (byte == 0xff) reset();
            return;
        }
        if (byte & 128) {
            status = byte < 0xf0 ? byte : 0;
            pending = false;
            if (gs.active && byte == 0xf7) applyGS();
            gs.active = false;
            if (byte == 0xf0) gs.begin();
            return;
        }
        if (gs.active) { gs.push(byte); return; }
        if (!status) return;
        const unsigned rx = status & 15, op = status >> 4;
        if (op != 12 && op != 13 && !pending) {
            pending = true;
            first = byte;
            return;
        }
        pending = false;
        for (unsigned ch = 0; ch < channels.size(); ++ch) {
            auto &part = channels[ch];
            if (part.edit.rx != rx) continue;
            if (op == 14 && part.edit.receiveBend) {
                part.performance.bend = int(first | (byte << 7)) - 8192;
                part.performance.update();
            }
            if (op == 12 && part.edit.programs) part.program = byte;
            if (op == 11 && part.edit.controllers) controlChange(ch, first, byte);
            if (!part.edit.notes) continue;
            if (op == 9 && byte) {
                trigger(ch, first, byte);
            } else if (op == 8 || op == 9) {
                for (auto &v : voices)
                    if (v.channel == ch && v.note == first && v.acceptsOff) {
                        v.keyUp = true;
                        if (!part.sustain) v.release();
                    }
            }
        }
    }

    Stereo next() {
        // Slot recycling changes summation order. Keep guard bits until
        // after the full mix so rounding at a DAC boundary stays stable.
        double dryLeft = fade.left, dryRight = fade.right;
        fade.left = std::fabs(fade.left) < 1e-12f ? 0 : fade.left * 0.94f;
        fade.right = std::fabs(fade.right) < 1e-12f ? 0 : fade.right * 0.94f;
        double reverb = 0, chorus = 0;
        for (auto &v : voices) {
            if (!v.player.active()) continue;
            const auto &part = channels[v.channel];
            v.updateMix(part.reverb, part.chorus);
            const float sample = v.render(lut, part.wheel, tuning, part.performance.cents) * part.volume * part.expression;
            v.last = {sample * v.pan.left, sample * v.pan.right};
            dryLeft += v.last.left;
            dryRight += v.last.right;
            reverb += sample * v.reverb * v.hallSend;
            chorus += sample * v.chorus * v.chorusSend;
        }
        const Stereo wet = effects.process(chorus, reverb);
        const Stereo result = latency[latencyIndex];
        latency[latencyIndex] = output.process({
            static_cast<float>((dryLeft + wet.left) * masterVolume),
            static_cast<float>((dryRight + wet.right) * masterVolume)});
        latencyIndex = (latencyIndex + 1) % latency.size();
        return result;
    }
};

std::unique_ptr<Synth> synth;
} // namespace

bool X68Native_Load(const uint8_t *cpu, size_t cpuSize, const uint8_t *control, size_t size, const uint8_t *a,
                    const uint8_t *b, const uint8_t *c, size_t bytes) {
    auto next = std::make_unique<Synth>();
    next->lut.load(cpu, cpuSize);
    next->panLaw.load(cpu, cpuSize);
    if (!next->control.load(control, size) ||
        !next->waves.load(a, b, c, bytes, next->control.model())) return false;
    next->polyphony = next->control.model() == Model::mk2 ? 28 : 24;
    if (!next->trigger(0, 60, 100)) return false;
    next->reset();
    synth = std::move(next);
    return true;
}

void X68Native_Unload() { synth.reset(); }
void X68Native_Reset() { if (synth) synth->reset(); }

bool X68Native_Send(const uint8_t *bytes, size_t count) {
    if (!synth || !bytes) return false;
    for (size_t i = 0; i < count; ++i) synth->receive(bytes[i]);
    return true;
}

bool X68Native_Render(float *left, float *right, size_t frames) {
    if (!synth || !left || !right) return false;
    for (size_t i = 0; i < frames; ++i) {
        const auto sample = synth->next();
        left[i] = sample.left;
        right[i] = sample.right;
    }
    return true;
}
