#include "../SC55/SC55Bridge.h"
#include "Effects.hpp"
#include "OutputStage.hpp"
#include "Performance.hpp"
#include "WaveROM.hpp"
#include <memory>

namespace {
using namespace x68sc;

// The control program shares one processor between MIDI, new notes and the
// voices, which it updates in turn. With many voices a round takes longer than
// one period of the timer, and every update then covers several periods. The
// durations are averages, in samples at 32 kHz.
struct Timing {
    double tick = 256.4f, firstTick = 256.4f;
    unsigned firstRead = 0;
    float byte = 5.1f;                 // Receiving one byte
    float noteOn = 9.3f, noteOff = 1.5f; // Taking up a note message
    float note = 8.2f, partial = 30, filter = 12; // Preparing a note
    float keyOn = 14.2f, keyOnPartial = 7;      // From there to the key-on
    float mute = 3;                    // From a decision to a cut-off
    float mono = 113, legato = 497;    // Extra delay of a note that replaces a key of a mono part
    float reset = 1548;                // Setting up all parts
    float voice = 25.4f, round = 22;   // Updating a voice, and all other work
    float latency = 5;                 // From the timer to the first voice
    float command = 12, pair = 6;      // From reading the ramps to new commands

    Timing() = default;
    explicit Timing(const Tables &tables) {
        const double rate = tables.rate(), processor = tables.latency();
        tick = firstTick = 256.4f * float(rate / 32000);
        for (float *x : {&byte, &noteOn, &noteOff, &note, &partial, &filter, &keyOn, &keyOnPartial, &mute, &mono, &legato, &reset, &voice, &round,
                         &latency, &command, &pair})
            *x *= float(rate * processor / 32000);
        if (tables.isMk1()) {
            // Pitch transitions after the reference host's four-second
            // startup give the timer period and its phase at the first block.
            tick = 256.4096;
            firstTick = 58;
            // Ticks counted before the key-on must not cut the initial ramps short.
            firstRead = unsigned(round + voice);
        }
    }
};
constexpr double hostRate = 64000;

struct Voice {
    ChipVoice chip;
    Partial control;
    Sample sample{};
    unsigned part = 0, note = 0, group = 0, pressureKey = 0;
    uint16_t instrument = 0;
    uint8_t layer = 0;
    unsigned muteIn = 0, startIn = 0;
    unsigned commandsIn = 0; // New ramp commands are waiting
    unsigned settleIn = 0;   // Let the initial ramps run before the first read
    unsigned tickLead = 0;   // Timer window before key-on, in chip samples
    unsigned ticks = 0;      // Periods of the timer since the last update
    bool used = false;       // Owned by a note
    bool waiting = false;    // Allocated, but not prepared yet
    float wait = 0;          // Extra delay before the start
    bool fading = false;     // The volume ends the sound, not the envelope
    bool finished = false;   // A sample without a loop has ended
    bool keyUp = false, sostenuto = false, acceptsOff = true, repeated = false;
    uint64_t age = 0;       // Order of the key-on, or of the release of the slot

    bool silent() const { return waiting || startIn; }
    bool sounding() const { return used && !silent(); }

    // Start the wave generator with the registers prepared by the control program.
    void begin(const WaveROM &waves) {
        chip.running = waves.start(sample, chip, control.fade == 0);
        if (!chip.running) { used = false; return; }
        chip.cutoff.command(uint16_t((control.initialCutoff & 0xff00) | 0xba));
        chip.cutoff.step(0);
        chip.cutoff.set(control.initialCutoff >> 1);
        latch();
        issue();
    }
    void latch() {
        chip.damping = control.damping / 64.f;
        chip.filterMode = uint8_t(control.filterMode);
        chip.panLeft = int8_t(control.panLeft) / 128.f;
        chip.panRight = int8_t(control.panRight) / 128.f;
        chip.reverb = control.reverb / 128.f;
        chip.chorus = control.chorus / 128.f;
        chip.pitch = control.triggered ? control.increment : 0;
    }
    void issue() {
        chip.volume.command(uint16_t(control.gainCommand));
        chip.envelope.command(uint16_t(control.envelopeCommand));
        if (!control.bypass) chip.cutoff.command(uint16_t(control.cutoffCommand));
        commandsIn = 0;
    }
    static void freeze(Ramp &ramp, unsigned command, unsigned value) {
        if (command == Partial::hold) ramp.set(value >> 1);
        ramp.command(Partial::hold);
    }
    template<class Random>
    void update(const Tables &tables, Random &&next, const Partial *const *partner, unsigned delay) {
        freeze(chip.volume, control.gainCommand, control.gain);
        freeze(chip.envelope, control.envelopeCommand, control.envelope);
        freeze(chip.cutoff, control.cutoffCommand, control.cutoff);
        control.tick(tables, ticks, next, chip.volume.read(), chip.envelope.read(), chip.cutoff.read(), partner);
        commandsIn = delay;
        ticks = 0;
        if (finished || !control.alive()) {
            chip.envelope.command(0x00b6); // Let the remainder die away
            stop();
        }
    }
    void stop() { used = false; commandsIn = 0; }
};

struct Channel {
    PartEdit edit;
    Performance performance;
    PartState state;
    unsigned bankSelect = 0;           // Waits for a program change
    unsigned bank = 0, program = 0, assign = 1;
    bool hold = false, sostenuto = false, soft = false, poly = true;
    bool quietest = false;           // Which note a new one replaces, see steal()
    std::array<uint8_t, 128> pressure{};
    std::array<uint8_t, 128> held{}; // Velocity of the keys that are down
    std::array<uint8_t, 128> stack{};
    unsigned stacked = 0;            // Mono mode: keys in the order they were pressed
};

struct Synth {
    GSStream gs;
    std::array<std::array<DrumEdit, 128>, 2> maps{};
    std::array<unsigned, 2> kits{};
    bool generalMIDI = false;
    int tuning = 0, masterShift = 0, masterPan = 64;
    unsigned masterVolume = 127;
    Tables tables;
    ControlROM control;
    WaveROM waves;
    Kernel kernel;
    Effects effects;
    OutputStage output;
    uint32_t randomState = 1;
    // mk1 plays 24 partials and mkII 28. Slots past the limit stay idle.
    std::array<Voice, 28> voices{};
    size_t polyphony = 24;
    std::array<Channel, 16> channels{};
    std::array<unsigned, 16> reserve{};
    uint64_t sequence = 0, front = 0; // Free slots: the lowest age is used first
    unsigned status = 0, first = 0;
    bool pending = false;
    unsigned clock = 0, frame = 0;
    uint32_t scheduling = 1;
    float busy = 0;            // Until the processor takes up its next task
    float interrupted = 0;     // Rest of a voice update that made way for MIDI
    bool updating = false;
    size_t turn = 0;           // Next voice to update
    std::array<uint8_t, 8192> queue{};
    size_t queueRead = 0, queueReceived = 0, queueWrite = 0;
    Timing timing;
    Resampler resampler;
    double tickIn = 0;
    Stereo held;
    float reverbSend = 0, chorusSend = 0;

    unsigned random() {
        randomState = 1664525u * randomState + 1013904223u;
        return randomState >> 16;
    }

    // Power-on
    void reset() {
        voices = {};
        randomState = 1;
        scheduling = 1;
        effects.reset(control);
        output = {};
        clock = frame = 0;
        busy = interrupted = 0;
        updating = false;
        turn = 0;
        tickIn = timing.firstTick;
        resampler.reset();
        held = {};
        reverbSend = chorusSend = 0;
        sequence = front = uint64_t(1) << 32;
        initialize(false);
    }
    // A GM or GS reset stops all notes, while the effects ring on.
    void resetMessage() {
        for (auto &v : voices) if (v.used) kill(v);
        effects.restore(control);
        initialize(true);
        busy += timing.reset;
    }
    // NRPNs are ignored from power-on until a reset message.
    void initialize(bool message) {
        gs = {};
        maps = {};
        kits = {};
        generalMIDI = false;
        masterShift = tuning = 0;
        masterPan = 64;
        masterVolume = 127;
        channels = {};
        for (unsigned i = 0; i < channels.size(); ++i) {
            // GS part order: 10, 1 through 9, 11 through 16.
            const unsigned part = priority(i);
            auto &c = channels[i];
            reserve[part] = control.patch(0x18 + part);
            const unsigned base = 0x48 + 112 * part;
            c.edit.rx = i;
            c.edit.receiveNRPN = message;
            c.edit.rhythm = i == 9;
            c.assign = i != 9;
            c.state.volume = control.patch(base + 8);
            c.state.pan = control.patch(base + 9);
            c.state.chorus = control.patch(base + 14);
            c.state.reverb = control.patch(base + 15);
            for (unsigned s = 0; s < ControllerMatrix::sources; ++s)
                for (unsigned f = 0; f < ControllerMatrix::fields; ++f)
                    c.performance.matrix.amount[s][f] = control.patch(base + 0x28 + 12 * s + f + (f > 2));
        }
        unsigned total = 0;
        for (auto n : reserve) total += n;
        if (total > polyphony) reserve.fill(0);
        status = 0;
        pending = false;
    }

    // Voice allocation

    void kill(Voice &v, bool reuse = false) {
        // A partial that has not started yet leaves the old sound fading.
        if (!v.silent()) v.muteIn = unsigned(timing.mute);
        v.startIn = 0;
        v.waiting = false;
        v.stop();
        v.age = reuse ? --front : ++sequence;
    }
    void killNote(uint64_t age, bool reuse) {
        for (auto &v : voices) if (v.used && v.age == age) kill(v, reuse);
    }

    // Take voices from the parts that exceed their reserve, starting with the
    // lowest rank, or else from the part itself. False if that is not enough;
    // the new note is dropped then.
    bool makeRoom(unsigned ch, unsigned count) {
        std::array<int, 16> used{};
        int missing = int(count);
        for (size_t i = 0; i < polyphony; ++i) {
            if (voices[i].used) ++used[priority(voices[i].part)];
            else --missing;
        }
        const bool oldest = channels[ch].edit.rhythm;
        const auto take = [&](unsigned rank) {
            do {
                const int n = steal(rank, oldest);
                if (!n) break;
                missing -= n;
                used[rank] -= n;
            } while (missing > 0 && used[rank] > int(reserve[rank]));
        };
        for (unsigned rank = 16; missing > 0 && rank--;)
            if (used[rank] > int(reserve[rank])) take(rank);
        const unsigned own = priority(ch);
        if (missing > 0 && missing <= used[own]) take(own);
        return missing <= 0;
    }

    // The oldest note of the part, or the quietest for some instruments. That
    // rule prefers released notes and keeps the lowest key as long as it can.
    int steal(unsigned rank, bool oldest) {
        const Voice *best = nullptr;
        unsigned lowest = 128, bestClass = 0, bestLevel = 0;
        for (const auto &v : voices)
            if (v.used && priority(v.part) == rank) lowest = std::min(lowest, v.note);
        for (const auto &v : voices) {
            if (!v.used || priority(v.part) != rank) continue;
            const auto &part = channels[v.part];
            if (oldest || part.edit.rhythm || !part.quietest) {
                if (!best || v.age < best->age) best = &v;
                continue;
            }
            // A note that waits for its preparation counts as silent, and one
            // that is about to start cannot be taken.
            const unsigned kind = v.note == lowest ? 2 : v.keyUp ? 0 : 1;
            const unsigned level = v.waiting ? 0 : v.startIn ? 255 : std::min(254u, v.control.envelope >> 8);
            if (level == 255) continue;
            if (!best || kind < bestClass ||
                (kind == bestClass && (level < bestLevel || (level == bestLevel && v.age < best->age)))) {
                best = &v;
                bestClass = kind;
                bestLevel = level;
            }
        }
        if (!best) return 0;
        const uint64_t age = best->age;
        int count = 0;
        for (auto &v : voices) if (v.used && v.age == age) { kill(v); ++count; }
        return count;
    }

    Voice *freeSlot() {
        Voice *best = nullptr;
        for (size_t i = 0; i < polyphony; ++i)
            if (!voices[i].used && (!best || voices[i].age < best->age)) best = &voices[i];
        return best;
    }

    // Notes

    static int transpose(int key, int amount) { return clamp(key + amount, 0, 127); }

    // Velocity of a layer: a window that fades in or out between two values.
    unsigned layerVelocity(const Parameters &p, unsigned velocity, unsigned &offset) const {
        unsigned low = p[65], high = p[67];
        const bool swapped = high < low;
        if (swapped) std::swap(low, high);
        if (velocity < low || velocity > high) return 0;
        const unsigned width = high - low;
        int x = int(std::min(255u, width ? ((velocity - low) << 8) / width : 255u) >> 1);
        if (swapped) x = int(p[65]) - x;
        const int c = int(control.velocity(p[64] & 15, unsigned(x) & 127));
        const int base = int((p[66] + offset) & 255);
        offset = unsigned(base);
        const int range = int(p[68]) - base;
        const int part = (std::abs(range) * c + 0x7f) * 2 >> 8;
        return unsigned(std::max(1, base + (range < 0 ? -part : part)));
    }

    struct Pitch {
        int key, fraction; // The fraction counts 1/1000 semitones.
        int value() const { return key * 1000 + fraction; }
    };

    // Key follow scales the distance to the center, but not a transposition.
    Pitch trackedPitch(int note, int shifted, unsigned follow, int scale) const {
        const int amount = int(follow) - 64, distance = note - 60;
        const auto track = [&](int x) { // Integer part and 16-bit fraction
            return 2ull * unsigned(std::abs(x)) * tables.tracking(unsigned(std::abs(amount)));
        };
        const auto keys = track(distance);
        const unsigned rest = keys & 0xffff;
        Pitch p{int(keys >> 16), int(rest * 999 / 65000)};
        if (rest >= 65000) p = {p.key + 1, 0};
        if ((amount < 0) != (distance < 0)) {
            if (rest >= 65000) p.key = -p.key;
            else p = {-p.key - 1, 1000 - p.fraction};
        }
        p.key = clamp(p.key + 60 + shifted - note, 0, 127);
        if (scale && follow) {
            const auto cents = track(scale);
            const unsigned part = cents & 0xffff;
            const int y = int(cents >> 16) * 10 + (part >= 65000 ? 10 : int(part / 6500));
            p.fraction += (amount < 0) != (scale < 0) ? -y : y;
            if (p.fraction < 0) p = {p.key - 1, p.fraction + 1000};
            else if (p.fraction >= 1000) p = {p.key + 1, p.fraction - 1000};
        }
        return p;
    }

    PartState partState(const Channel &part, unsigned key) const {
        PartState s = part.state;
        for (unsigned i = 0; i < 8; ++i) s.tone[i] = part.edit.tone[i];
        s.masterVolume = masterVolume;
        s.masterPan = masterPan;
        s.pitch = tuning + part.performance.tuning();
        s.portamentoTime = part.performance.time;
        s.controls = part.performance.matrix.sum(part.pressure[key]);
        return s;
    }

    bool trigger(unsigned ch, unsigned note, unsigned velocity, float wait = 0,
                 const std::array<const Partial *, 2> *held = nullptr) {
        VoicePlan plan{};
        Channel &part = channels[ch];
        const auto &edit = part.edit;
        auto &perf = part.performance;
        if (note < edit.low || note > edit.high) return false;
            velocity = unsigned(clamp(int(velocity * edit.velocityDepth / 64) + 2 * (int(edit.velocityOffset) - 64), 1, 127));
        const int shift = edit.shift + int(perf.coarse) - 64;
        // The curves of a tone follow the plain key, and the pitch the shifted one.
        int curveKey = int(note), center = int(note);
        int shifted = transpose(transpose(int(note), shift), masterShift);
        int source = -1;
        Drum drum{};
        const bool extra = !edit.rhythm && note >= 125;
        if (edit.rhythm) {
            if (!control.percussion(kits[edit.rhythm - 1], note, plan, drum)) return false;
            const auto &change = maps[edit.rhythm - 1][note];
            change.apply(drum, plan.key);
            if (!(drum.flags & 16)) return false;
            curveKey = clamp(int(plan.key) + change.pitch, 0, 127);
            center = shifted = transpose(curveKey, shift);
            if (drum.group)
                for (auto &v : voices)
                    if (v.used && v.part == ch && v.group == drum.group) kill(v);
        } else {
            if (!control.melodic(part.bank, part.program, note, plan)) return false;
            if (!extra) part.quietest = plan.common[13] & 1;
            if (extra) curveKey = center = shifted = plan.key;
            else if (perf.source >= 0) source = perf.source;
            else if (perf.portamento) source = perf.previous;
        }

        // Prepare both partials before anything is stolen.
        struct Layered { const Layer *layer; unsigned level, filter; Pitch pitch; int source; } next[2];
        unsigned count = 0, offset = 0;
        if (edit.rhythm && kits[edit.rhythm - 1] == 127) offset = control.drumVelocity(note);
        for (unsigned i = 0; i < 2; ++i) {
            if (!(plan.mask & (1u << i))) continue;
            auto &layer = plan.layers[i];
            const auto &p = layer.parameters;
            const unsigned level = layerVelocity(p, velocity, offset);
            if (!level) continue;
            const auto pitchOf = [&](int from, int to) {
                return trackedPitch(from, transpose(to, int(p[10]) - 64), p[13],
                                    edit.tuning[unsigned(curveKey) % 12]);
            };
            const Pitch pitch = pitchOf(center, shifted);
            int from = -1;
            if (source >= 0) {
                const int s = transpose(transpose(source, shift), masterShift);
                from = pitchOf(source, s).key;
            }
            const int split = std::max(pitch.key, from) + 64 - int(p[1]);
            if (!control.select(layer, unsigned(clamp(split, 0, 127)))) continue;
            uint32_t a, b, c;
            if (!waves.locate(layer.sample, a, b, c)) continue;
            const unsigned soft = part.soft ? velocity * 0x5b / 0x7f : velocity;
            next[count++] = {&layer, level, control.velocity(p[36] & 15, soft & 127), pitch, from};
        }
        if (!count) return false;

        // Repeating a key replaces the note in single mode, and leaves at most
        // one older copy in limited mode.
        if (part.assign < 2) {
            // Search from the oldest note. The search ends at the note that is
            // stopped, so newer copies are not marked by the same key-on.
            for (uint64_t after = 0;;) {
                uint64_t age = UINT64_MAX;
                for (const auto &v : voices)
                    if (v.used && v.part == ch && v.note == note && !v.sostenuto && v.age > after)
                        age = std::min(age, v.age);
                if (age == UINT64_MAX) break;
                bool stop = !part.assign;
                for (auto &v : voices) {
                    if (!v.used || v.age != age) continue;
                    stop |= v.repeated;
                    v.repeated = true;
                }
                if (stop) {
                    killNote(age, !part.assign);
                    break;
                }
                after = age;
            }
        }
        if (!makeRoom(ch, count)) return false;

        const uint64_t age = ++sequence;
        const Partial *older[2]{};
        for (unsigned i = 0; i < count; ++i) {
            const Layer &layer = *next[i].layer;
            Voice &v = *freeSlot();
            const uint8_t index = uint8_t(next[i].layer - plan.layers.data());
            const Partial *partner[2] = {older[0], nullptr};
            for (const auto &x : voices) {
                // Some tones keep the LFO of the notes that already sound.
                if (!x.sounding() || x.part != ch || x.instrument != plan.instrument) continue;
                if (!partner[0] && (plan.common[14] & 16)) partner[0] = &x.control;
                if (!partner[1] && x.layer == index && (layer.parameters[4] & 16)) partner[1] = &x.control;
            }
            Partial c;
            c.p = layer.parameters;
            c.common = plan.common;
            c.key = unsigned(curveKey);
            c.noteVelocity = velocity;
            c.levelVelocity = next[i].level;
            c.filterVelocity = next[i].filter;
            c.trackedKey = unsigned(next[i].pitch.key);
            c.pitch = next[i].pitch.value();
            c.source = next[i].source;
            const Sample &s = layer.sample;
            c.root = int(s.key) * 1000 - (int(s.initialPitch) - 1024);
            c.loopRoot = c.root - (int(s.sustainPitch) - 1024);
            c.sampleLevel = s.level;
            c.part = partState(part, note);
            if (edit.rhythm) c.drum = {true, drum.level, drum.reverb, drum.chorus, drum.pan};
            c.start(tables, control, [this] { return random(); }, partner);
            if (held) {
                if (const Partial *old = (*held)[index]) {
                    c.source = perf.source;
                    c.glideFrom(tables, *old);
                }
                c.fadeIn();
            }

            // The previous sound of the slot fades until the new one starts.
            if (v.silent() || !v.muteIn) v.muteIn = v.chip.running ? unsigned(timing.mute) : 0;
            v.control = c;
            v.sample = s;
            v.part = ch;
            v.note = note;
            v.group = edit.rhythm ? drum.group : 0;
            v.instrument = plan.instrument;
            v.layer = index;
            v.startIn = 0;
            v.wait = wait;
            v.fading = false;
            v.waiting = v.used = true;
            v.finished = false;
            v.commandsIn = v.ticks = 0;
            v.settleIn = 0;
            v.keyUp = v.sostenuto = v.repeated = false;
            v.acceptsOff = !edit.rhythm || (drum.flags & 1);
            v.age = age;
            if (!older[0]) older[0] = &v.control;
        }
        perf.previous = int(note);
        perf.source = -1;
        return true;
    }

    void noteOn(unsigned ch, unsigned note, unsigned velocity) {
        auto &part = channels[ch];
        if (!part.poly && !part.edit.rhythm) {
            drop(part, note);
            const bool legato = part.stacked;
            part.stack[part.stacked++] = uint8_t(note);
            part.held[note] = uint8_t(velocity);
            return replace(ch, note, velocity, legato);
        }
        trigger(ch, note, velocity);
    }
    // A mono part restarts its voices. A glide from a key that is still down
    // fades the old note out and the new one in.
    void replace(unsigned ch, unsigned note, unsigned velocity, bool legato) {
        const auto &perf = channels[ch].performance;
        const bool glides = legato && (perf.portamento || perf.source >= 0);
        bool sounds = false;
        Partial copies[2];
        std::array<const Partial *, 2> held{};
        for (auto &v : voices) {
            if (!v.used || v.part != ch) continue;
            sounds = true;
            if (v.sounding()) held[v.layer & 1] = &(copies[v.layer & 1] = v.control);
            kill(v);
            v.fading = glides;
        }
        trigger(ch, note, velocity, !sounds ? 0 : glides ? timing.legato : timing.mono,
                glides && sounds ? &held : nullptr);
    }
    static void drop(Channel &part, unsigned note) {
        const auto end = part.stack.begin() + part.stacked;
        part.stacked = unsigned(std::remove(part.stack.begin(), end, uint8_t(note)) - part.stack.begin());
    }
    void noteOff(unsigned ch, unsigned note) {
        auto &part = channels[ch];
        const bool top = part.stacked && part.stack[part.stacked - 1] == note;
        drop(part, note);
        if (!part.poly && top && part.stacked) {
            // Mono mode returns to the key that is still down.
            const unsigned back = part.stack[part.stacked - 1];
            replace(ch, back, part.held[back], true);
            return;
        }
        // Of two notes on the same key, the older one ends first.
        const auto ends = [&](const Voice &v) {
            return v.used && v.part == ch && v.note == note && v.acceptsOff && !v.keyUp;
        };
        uint64_t oldest = UINT64_MAX;
        for (const auto &v : voices) if (ends(v)) oldest = std::min(oldest, v.age);
        for (auto &v : voices) if (ends(v) && v.age == oldest) v.keyUp = true;
        updateHeld(ch);
    }
    void allOff(unsigned ch) {
        for (auto &v : voices) if (v.used && v.part == ch) kill(v);
    }
    void updateHeld(unsigned ch) {
        for (auto &v : voices)
            if (v.used && v.part == ch && v.keyUp && !v.sostenuto && !channels[ch].hold)
                v.control.released = true;
    }

    // The bank only counts when a program follows. A drum set belongs to the map,
    // which goes back to the sounds of the set.
    void programChange(unsigned ch, unsigned bank, unsigned program) {
        auto &part = channels[ch];
        if (!part.edit.rhythm) {
            part.bank = control.melodicBank(bank, program);
            part.program = program;
            return;
        }
        // The mkII ignores the bank of a drum part and sets that do not exist.
        const unsigned kit = control.drumSet(program);
        if (control.model() == Model::mk2 ? kit == ControlROM::none : bank != 0) return;
        kits[part.edit.rhythm - 1] = kit;
        maps[part.edit.rhythm - 1] = {};
    }

    void controlChange(unsigned ch, unsigned number, unsigned value) {
        auto &part = channels[ch];
        auto &perf = part.performance;
        auto &matrix = perf.matrix;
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
                matrix.added = {};
                part.pressure = {};
                perf.msb = perf.lsb = 127;
                perf.portamento = false;
                perf.source = perf.previous = -1;
                part.state.expression = 127;
                part.hold = part.sostenuto = part.soft = false;
                for (auto &v : voices) if (v.part == ch) v.sostenuto = false;
                break;
            case 0: if (!generalMIDI) part.bankSelect = value; break;
            case 1: matrix.set(ControllerMatrix::modulation, int(value)); break;
            case 7: part.state.volume = value; break;
            case 10: part.state.pan = std::max(1, int(value)); break; // Only GS can select random
            case 11: part.state.expression = value; break;
            case 64: part.hold = value >= 64; break;
            case 66:
                if (part.sostenuto == (value >= 64)) break;
                part.sostenuto = value >= 64;
                // Only holds the keys that are down when the pedal is pressed.
                for (auto &v : voices)
                    if (v.used && v.part == ch) v.sostenuto = part.sostenuto && !v.keyUp;
                break;
            case 67: part.soft = value >= 64; break;
            case 91: part.state.reverb = value; break;
            case 93: part.state.chorus = value; break;
            case 120: allOff(ch); break;
            case 123: case 124: case 125: case 126: case 127:
                part.stacked = 0;
                for (auto &v : voices) if (v.part == ch) v.keyUp = true;
                if (number >= 126) part.poly = number == 127;
                break;
        }
        if (number == part.edit.controller[0]) matrix.set(ControllerMatrix::first, int(value));
        if (number == part.edit.controller[1]) matrix.set(ControllerMatrix::second, int(value));
        if (number == 121 || (number == 65 && part.edit.receivePortamento && !perf.portamento))
            for (auto &v : voices) if (v.part == ch) v.control.glide = 0;
        updateHeld(ch);
    }

    // Address map: Roland GS model 42H, patch common and patch part.
    void applyGS() {
        // GM System On
        if (gs.used == 4 && gs.data[0] == 0x7e && gs.data[1] == 0x7f && gs.data[2] == 9 && gs.data[3] == 1) {
            resetMessage();
            if (control.model() == Model::mk2) {
                // GM mode of the mkII: no bank select and no NRPN
                generalMIDI = true;
                for (auto &part : channels) part.edit.receiveNRPN = false;
            }
            return;
        }
        if (!gs.complete()) return;
        const unsigned page = gs.data[5], start = gs.data[6];
        const auto *values = gs.data.data() + 7;
        const unsigned count = unsigned(gs.used) - 8;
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
            if (values[0] == 0) resetMessage();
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
                tuning = int(tune) - 1024;
            }
            for (unsigned i = 0; i < count; ++i) {
                if (start+i == 4) masterVolume = values[i];
                if (start+i == 5) masterShift = values[i] - 64;
                if (start+i == 6) masterPan = values[i];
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
        if (page >= 0x20 && page <= 0x2f) {
            const unsigned index = page & 15, ch = index == 0 ? 9 : index <= 9 ? index-1 : index;
            for (unsigned i = 0; i < count; ++i) {
                const unsigned s = (start + i) >> 4, f = (start + i) & 15;
                if (s >= ControllerMatrix::sources || f >= ControllerMatrix::fields) continue;
                // The map lists channel before key pressure, like the patch.
                unsigned x = values[i];
                if (!f) x = std::max(40u, std::min(88u, x));
                channels[ch].performance.matrix.amount[s][f] = uint8_t(x);
            }
            return;
        }
        if (page < 0x10 || page > 0x1f) return;
        const unsigned index = page & 15;
        const unsigned ch = index == 0 ? 9 : index <= 9 ? index-1 : index;
        auto &part = channels[ch];
        auto &edit = part.edit;
        // Bank and program are one value.
        if (start == 1 || (!start && count == 1)) return;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned n = start+i, x = values[i];
            if ((n == 2 && x > 16) || (n == 0x15 && x > 2) ||
                (n == 0x16 && (x < 40 || x > 88)) ||
                ((n == 3 || n == 5 || n == 6 || n == 8 || n == 9 || n == 10 || n == 16 || n == 0x13) && x > 1) ||
                (n == 0x14 && x > 2)) return;
        }
        for (unsigned i = 0; i < count; ++i) {
            const unsigned n = start+i;
            const int x = values[i];
            switch (n) {
                case 0:
                    part.bankSelect = unsigned(x);
                    programChange(ch, part.bankSelect, values[++i]);
                    break;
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
                case 0x13: controlChange(ch, x ? 127 : 126, 0); break;
                case 0x14: part.assign = unsigned(x); break;
                case 0x15:
                    // The part starts again with the capital tone.
                    part.bank = part.program = 0;
                    edit.rhythm = unsigned(x);
                    break;
                case 0x1f: case 0x20: edit.controller[n - 0x1f] = unsigned(x); break;
                case 0x16: edit.shift = x - 64; break;
                case 0x19: controlChange(ch, 7, x); break;
                case 0x1a: edit.velocityDepth = x; break;
                case 0x1b: edit.velocityOffset = x; break;
                case 0x1c:
                    controlChange(ch, 10, x); // Also moves an assignable controller
                    part.state.pan = x;       // 0 is the random position
                    break;
                case 0x1d: edit.low = x; break;
                case 0x1e: edit.high = x; break;
                case 0x21: controlChange(ch, 93, x); break;
                case 0x22: controlChange(ch, 91, x); break;
                default:
                    if (n >= 0x30 && n <= 0x37) edit.tone[n-0x30] = std::max(-50, std::min(50, x - 64));
                    if (n >= 0x40 && n <= 0x4b) edit.tuning[n-0x40] = x - 64;
            }
        }
    }

    void receive(unsigned byte) {
        if (byte >= 0xf8) return; // Real-time messages, System Reset included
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
                part.performance.matrix.set(ControllerMatrix::bend, int(first | (byte << 7)) - 8192);
            }
            if (op == 13) part.performance.matrix.set(ControllerMatrix::channelPressure, int(byte));
            if (op == 10) part.pressure[first] = uint8_t(byte);
            if (op == 12 && part.edit.programs) programChange(ch, part.bankSelect, byte);
            if (op == 11 && part.edit.controllers) controlChange(ch, first, byte);
            if (!part.edit.notes) continue;
            if (op == 9 && byte) {
                noteOn(ch, first, byte);
                busy += timing.noteOn;
            } else if (op == 8 || op == 9) {
                noteOff(ch, first);
                busy += timing.noteOff;
            }
        }
    }

    bool send(const uint8_t *bytes, size_t count) {
        const size_t waiting = (queueWrite + queue.size() - queueRead) % queue.size();
        if (count > queue.size() - 1 - waiting) return false;
        for (size_t i = 0; i < count; ++i) {
            queue[queueWrite] = bytes[i];
            queueWrite = (queueWrite + 1) % queue.size();
        }
        return true;
    }

    // Find work for the processor: first MIDI, then one voice or pair. Updating
    // the voices makes way for MIDI and the notes that it starts.
    void work() {
        updating = false;
        const size_t mask = queue.size() - 1;
        while (busy <= 0) {
            if (queueReceived != queueWrite) {
                queueReceived = (queueReceived + 1) & mask;
                busy += timing.byte;
            } else if (queueRead != queueReceived) {
                receive(queue[queueRead]);
                queueRead = (queueRead + 1) & mask;
            } else if (!prepareNote()) {
                updating = true;
                if (interrupted > 0) {
                    busy += interrupted;
                    interrupted = 0;
                } else if (!updateVoice()) {
                    busy = 0;
                    return;
                }
            }
        }
    }

    // Prepare the waiting note that has the first voice. All pending notes have
    // been allocated by now, so some may have lost their voices to later ones.
    // Notes of a chord thus start in the order of their voices, not of their
    // messages. That order varies with what was played before, and decides which
    // side leads when two parts play together.
    bool prepareNote() {
        const auto first = std::find_if(voices.begin(), voices.end(), [](const Voice &v) { return v.used && v.waiting; });
        if (first == voices.end()) return false;
        const uint64_t age = first->age;
        float work = timing.note, delay = timing.keyOn;
        unsigned count = 0;
        for (const auto &v : voices) {
            if (!v.used || v.age != age) continue;
            ++count;
            const float partial = timing.partial + (v.control.bypass ? 0 : timing.filter);
            work += partial;
            delay += partial + timing.keyOnPartial;
        }
        for (auto &v : voices) {
            if (!v.used || v.age != age) continue;
            v.waiting = false;
            v.startIn = unsigned(delay - timing.keyOnPartial + v.wait);
            // With a single partial there is no partner setup to overlap
            // the initial filter ramp. Keep the pair on one update schedule.
            const bool filtered = count == 1 && tables.isMk1() && !v.control.bypass;
            v.settleIn = timing.firstRead + (filtered ? unsigned(timing.filter + timing.latency) : 0);
            v.tickLead = control.model() == Model::mk1 ? unsigned(timing.partial + timing.keyOn) : 0;
            // An instantaneous pitch attack has already reached its target
            // during setup. Count a timer event during filter setup toward
            // the following pitch segment, even before the chip starts.
            if (filtered && v.control.pitchPhase.done() && v.control.toPitch != v.control.fromPitch)
                v.tickLead += unsigned(timing.filter);
            // In the reference, the first update after the key-on varies from
            // note to note with the state of its processor, which is not
            // modelled. Draw it at random where it is audible. The odds are
            // fitted to repeated notes, independently of the voice RNG.
            if (filtered) {
                scheduling = scheduling * 1664525u + 1013904223u;
                const unsigned slot = scheduling >> 28;
                if (v.control.pitchPhase.done() && v.control.toPitch != v.control.fromPitch &&
                    v.control.fromCutoff == v.control.toCutoff) {
                    if (!slot) v.settleIn = 208; // A pitch segment starts late
                } else if (v.control.filterPhase.done() && v.control.fromCutoff != v.control.toCutoff && slot < 2) {
                    v.settleIn -= unsigned(timing.latency);
                }
            }
        }
        busy += work;
        return true;
    }

    // Update the next voice that is due, together with its partner.
    bool updateVoice() {
        for (size_t n = 0; n < polyphony; ++n) {
            const size_t i = turn;
            turn = (turn + 1) % polyphony;
            Voice &v = voices[i];
            if (!turn && v.ticks && !v.settleIn) busy += timing.round;
            if (!v.sounding() || !v.ticks || v.settleIn) continue;
            Voice *pair[2]{};
            unsigned count = 0;
            for (auto &x : voices)
                if (x.sounding() && x.age == v.age && count < 2) pair[count++] = &x;
            if (count == 2 && pair[1]->layer < pair[0]->layer) std::swap(pair[0], pair[1]);
            const auto next = [this] { return random(); };
            const unsigned delay = unsigned(timing.command + (count - 1) * timing.pair);
            const PartState state = partState(channels[v.part], v.note);
            for (unsigned k = 0; k < count; ++k) {
                // The second partial of a note follows the vibrato of the first.
                const Partial *partner[2] = {k ? &pair[0]->control : nullptr, nullptr};
                pair[k]->control.part = state;
                pair[k]->update(tables, next, partner, delay);
            }
            for (unsigned k = 0; k < count; ++k)
                if (!pair[k]->used) pair[k]->age = ++sequence;
            busy += timing.voice * count;
            return true;
        }
        return false;
    }

    // One sample of the sound chip.
    Stereo sample() {
        if ((tickIn -= 1) <= 0) {
            tickIn += timing.tick;
            // Approximate the mk1 envelope start by the last partial's
            // preparation and key-on time. A tick inside this window is
            // pending until begin(). Earlier setup and mono delays don't count.
            for (auto &v : voices) {
                if (v.used && !v.waiting && v.startIn <= v.tickLead) ++v.ticks;
            }
            effects.tick(control);
            if (busy <= 0) busy += timing.latency;
        }
        if (updating && busy > 0 && queueReceived != queueWrite) {
            interrupted = busy;
            busy = 0;
        }
        if (busy > 0) busy -= 1;
        if (busy <= 0) work();
        double left = 0, right = 0, reverb = 0, chorus = 0;
        for (size_t i = 0; i < polyphony; ++i) {
            Voice &v = voices[i];
            if (v.muteIn && !--v.muteIn) {
                if (v.fading) v.chip.volume.command(0x00b4);
                else v.chip.envelope.command(0x00b6);
            }
            if (!v.startIn && v.settleIn) --v.settleIn;
            if (v.startIn && !--v.startIn) {
                v.muteIn = 0;
                v.begin(waves);
            }
            if (!v.chip.running) continue;
            if (v.commandsIn && !--v.commandsIn) { v.latch(); v.issue(); }
            const bool before = v.chip.passed;
            const auto x = v.chip.next(clock, kernel);
            if (v.chip.passed && !before && v.sounding()) {
                if (v.sample.loop == Loop::once) {
                    v.chip.envelope.command(0x00b6);
                    v.commandsIn = 0;
                    v.finished = true;
                } else {
                    v.control.enterLoop(tables);
                    v.chip.pitch = v.control.increment;
                }
            }
            if (!v.used && (v.chip.envelope.value < 1 || v.chip.volume.value < 1)) v.chip.running = false;
            left += x.left;
            right += x.right;
            reverb += x.reverb;
            chorus += x.chorus;
        }
        ++clock;
        // The effects receive the sends one sample later.
        const Stereo wet = effects.process(chorusSend, reverbSend, clock);
        chorusSend = float(chorus);
        reverbSend = float(reverb);
        return {float(left + wet.left), float(right + wet.right)};
    }

    // The converter holds each sample of the chip for two frames.
    Stereo next() {
        const bool second = frame++ & 1;
        if (!second) held = sample();
        return control.model() == Model::mk1 ? output.processMk1(held, second) : output.process(held);
    }
    Stereo render() {
        return resampler.active() ? resampler.next([this] { return next(); }) : next();
    }
};

std::unique_ptr<Synth> synth;
} // namespace

bool X68Native_Load(const uint8_t *cpu, size_t cpuSize, const uint8_t *control, size_t size, const uint8_t *a,
                    const uint8_t *b, const uint8_t *c, size_t bytes) {
    auto next = std::make_unique<Synth>();
    if (!next->tables.load(cpu, cpuSize) || !next->control.load(control, size) ||
        !next->waves.load(a, b, c, bytes, next->control.model())) return false;
    next->timing = Timing(next->tables);
    next->resampler = Resampler(2 * next->tables.rate() / hostRate);
    next->polyphony = next->control.model() == Model::mk2 ? 28 : 24;
    if (!next->trigger(0, 60, 100)) return false;
    next->reset();
    synth = std::move(next);
    return true;
}

void X68Native_Unload() { synth.reset(); }
void X68Native_Reset() {
    if (!synth) return;
    synth->queueRead = synth->queueReceived = synth->queueWrite = 0;
    synth->reset();
}

bool X68Native_Send(const uint8_t *bytes, size_t count) {
    if (!synth || !bytes) return false;
    return synth->send(bytes, count);
}

bool X68Native_Render(float *left, float *right, size_t frames) {
    if (!synth || !left || !right) return false;
    for (size_t i = 0; i < frames; ++i) {
        const auto sample = synth->render();
        left[i] = sample.left;
        right[i] = sample.right;
    }
    return true;
}
