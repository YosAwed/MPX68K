// Offline A/B fixture. Build twice so neither engine links the other. The
// reference is not in this repository; see REFERENCE in the Makefile.
// The output file is interleaved stereo float32 at 64 kHz, one second per dry patch or two per effects take.
#include "../../X68000 Shared/SC55/SC55Bridge.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef NATIVE
constexpr auto load = X68Native_Load;
constexpr auto sendBytes = X68Native_Send;
constexpr auto render = X68Native_Render;
#else
extern "C" {
bool X68SC55_Load(const uint8_t *, size_t, const uint8_t *, size_t,
                  const uint8_t *, const uint8_t *, const uint8_t *, size_t);
bool X68SC55_Send(const uint8_t *, size_t);
bool X68SC55_Render(float *, float *, size_t);
}
constexpr auto load = X68SC55_Load;
constexpr auto sendBytes = X68SC55_Send;
constexpr auto render = X68SC55_Render;
#endif

static bool audio(int frames, std::ofstream &file, bool save = true) {
    float left[512], right[512], out[1024];
    while (frames > 0) {
        const int n = std::min(frames, 512);
        if (!render(left, right, n)) return false;
        if (save) {
            for (int i = 0; i < n; ++i) {
                if (!std::isfinite(left[i]) || !std::isfinite(right[i])) return false;
                out[2*i] = left[i];
                out[2*i+1] = right[i];
            }
            if (!file.write(reinterpret_cast<const char *>(out), sizeof(float)*2*n)) return false;
        }
        frames -= n;
    }
    return true;
}

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    unsigned number = 60;
    const std::string mode = argc == 4 ? argv[3] : "";
    const bool effects = mode == "dry" || mode == "hall" || mode == "chorus";
    if (argc == 4 && !effects && mode != "catalog") {
        number = 0;
        if (!*argv[3]) return 2;
        for (const char *p = argv[3]; *p; ++p) {
            if (*p < '0' || *p > '9') return 2;
            number = 10 * number + (*p - '0');
            if (number > 127) return 2;
        }
    }
    const uint8_t key = number;
    std::vector<std::vector<uint8_t>> rom;
    for (auto name : {"rom1", "rom2", "waverom1", "waverom2", "waverom3"}) {
        std::ifstream in(std::string(argv[1]) + "/sc55_" + name + ".bin", std::ios::binary | std::ios::ate);
        const auto size = in.tellg();
        if (size <= 0 || size > 0x100000) return 3;
        rom.emplace_back(size);
        in.seekg(0);
        if (!in.read(reinterpret_cast<char *>(rom.back().data()), size)) return 3;
    }
    if (std::ifstream(argv[2])) return 3;
    std::ofstream file(argv[2], std::ios::binary);
    if (!file || rom[2].size() != rom[3].size() || rom[2].size() != rom[4].size() ||
        !load(rom[0].data(), rom[0].size(), rom[1].data(), rom[1].size(),
              rom[2].data(), rom[3].data(), rom[4].data(), rom[2].size())) return 4;
#ifndef NATIVE
    // Match the host: only the firmware engine needs a cold start.
    if (!audio(4*64000, file, false)) return 4;
#endif

    // A common manifest keeps the two binaries independent even if the
    // native engine cannot resolve a particular instrument or key.
    if (mode == "catalog") {
        unsigned channel, bank, program, note, velocity;
        while (std::cin >> std::ws && !std::cin.eof()) {
            if (!(std::cin >> channel >> bank >> program >> note >> velocity) ||
                (channel != 0 && channel != 9) || bank > 127 || program > 127 ||
                note > 127 || velocity == 0 || velocity > 127) return 2;
            const uint8_t cc = 0xb0 + channel;
            const uint8_t setup[] = {0xb0,120,0, 0xb9,120,0, cc,0,uint8_t(bank), cc,32,0,
                uint8_t(0xc0 + channel),uint8_t(program), cc,7,100, cc,11,127, cc,91,0, cc,93,0};
            const uint8_t on[] = {uint8_t(0x90 + channel),uint8_t(note),uint8_t(velocity)};
            const uint8_t off[] = {uint8_t(0x80 + channel),uint8_t(note),0};
            if (!sendBytes(setup, sizeof(setup)) || !audio(3200, file) ||
                !sendBytes(on, sizeof(on)) || !audio(38400, file) ||
                !sendBytes(off, sizeof(off)) || !audio(22400, file)) return 5;
        }
        file.close();
        return file && std::cin.eof() ? 0 : 6;
    }

    // Render each option in a fresh process. Identical controller counts
    // preserve UART timing when subtracting the dry run from each wet run.
    if (effects) {
        for (uint8_t pc : {0, 48}) {
            const uint8_t setup[] = {0xb0,120,0, 0xc0,pc, 0xb0,7,100, 0xb0,11,127,
                0xb0,91,uint8_t(mode == "hall" ? 100 : 0),
                0xb0,93,uint8_t(mode == "chorus" ? 100 : 0)};
            const uint8_t on[] = {0x90,60,100}, off[] = {0x80,60,0};
            if (!sendBytes(setup, sizeof(setup)) || !audio(3200, file) ||
                !sendBytes(on, sizeof(on)) || !audio(25600, file) ||
                !sendBytes(off, sizeof(off)) || !audio(99200, file)) return 5;
        }
        file.close();
        return file ? 0 : 6;
    }

    // Same timestamped byte stream for both builds. Disable sends to isolate
    // each instrument, explicitly setting part volume and expression.
    for (uint8_t pc : {0, 40, 48, 73, 79, 81, 118, 24, 56, 16}) {
        const uint8_t setup[] = {0xb0,120,0, 0xc0,pc, 0xb0,7,100, 0xb0,11,127, 0xb0,91,0, 0xb0,93,0};
        const uint8_t on[] = {0x90,key,100}, off[] = {0x80,key,0};
        if (!sendBytes(setup, sizeof(setup)) || !audio(3200, file) ||
            !sendBytes(on, sizeof(on)) || !audio(38400, file) ||
            !sendBytes(off, sizeof(off)) || !audio(22400, file)) return 5;
    }
    file.close();
    return file ? 0 : 6;
}
