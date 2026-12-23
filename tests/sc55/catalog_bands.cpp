// Same 16 ms Hann windows as compare_response.py. Sum channel powers
// independently for panned drums and retain the first 64 ms separately.
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <fstream>
#include <vector>

namespace {
constexpr int size = 1024;
using Complex = std::complex<double>;
struct Spectrum {
    std::array<Complex, size> roots;
    std::array<int, size> reverse{};
    Spectrum() {
        for (int i = 0; i < size; ++i) {
            roots[i] = std::polar(1., 2 * std::acos(-1.) * i / size);
            for (int j = i, bit = size / 2; bit; bit >>= 1, j >>= 1)
                if (j & 1) reverse[i] |= bit;
        }
    }
    void add(const float *data, double &low, double &high) const {
        std::array<Complex, size> x;
        for (int i = 0; i < size; ++i)
            x[reverse[i]] = data[i*2] * (1 - roots[i].real());
        for (int half = 1; half < size; half *= 2) {
            for (int i = 0; i < size; i += 2*half) {
                for (int j = 0; j < half; ++j) {
                    const auto v = roots[j * (size / (2*half))] * x[i+j+half];
                    x[i+j+half] = x[i+j] - v;
                    x[i+j] += v;
                }
            }
        }
        for (int i = 1; i < 192; ++i)
            (i < 64 ? low : high) += std::norm(x[i]);
    }
};

double ratio(double high, double low) {
    return 10 * std::log10(std::max(high, 1e-16) / std::max(low, 1e-16));
}
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::ifstream input(argv[1], std::ios::binary);
    Spectrum fft;
    std::vector<float> samples(128000);
    while (input.read(reinterpret_cast<char *>(samples.data()), samples.size()*sizeof(float))) {
        float peak = 0;
        for (unsigned i = 6400; i < 83200; ++i)
            peak = std::max(peak, std::abs(samples[i]));
        if (peak < 0.0001f) {
            std::puts("silent");
            continue;
        }
        unsigned start = 6400;
        while (std::max(std::abs(samples[start]), std::abs(samples[start+1])) < peak*0.01f)
            start += 2;
        double low = 0, high = 0, attack = 0;
        int windows = 0;
        for (; windows < 36 && start + 2*size <= 83200; ++windows, start += 2*size) {
            for (int ch = 0; ch < 2; ++ch)
                fft.add(samples.data()+start+ch, low, high);
            if (windows == 3) attack = ratio(high, low);
        }
        if (low + high < 1e-12 || windows < 4) std::puts("silent");
        else std::printf("%.6f %.6f\n", ratio(high, low), attack);
    }
    return input.eof() && !input.gcount() ? 0 : 3;
}
