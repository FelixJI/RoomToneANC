#pragma once
#include "band.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace roomtone::detail {
inline constexpr int grid = 800;
inline constexpr double step = 100. / grid;
inline constexpr int half_band = (band_high_hz - band_low_hz) / 2;
inline constexpr int middle = int((half_band + 5) / step);
inline constexpr int first_guard = int((half_band + 2) / step);
using Powers = std::array<double, 2 * middle + 1>;

// The caller supplies periodic-Hann-weighted complex samples in time order.
template<class Windowed>
void spectrum_power(int count, Windowed at, Powers& spectrum) {
    using Complex = std::complex<double>;
    constexpr double full_turn = 6.283185307179586;
    constexpr int width = 32;
    constexpr int groups = grid / width;
    static_assert(grid == width * groups);

    // Retain the original order for the background and for any possible
    // winner or competing peak. Even a last-bit tie can change the phase fit.
    auto direct = [&](int k) {
        const auto rotation = std::polar(1., full_turn * (k * step) / 100.);
        Complex phase{1}, cosine{}, sine{};
        for (int i = 0; i < count; ++i) {
            const auto value = at(i);
            cosine += value * phase.real();
            sine += value * phase.imag();
            phase *= rotation;
        }
        const Complex quadrature{-sine.imag(), sine.real()};
        spectrum[middle-k] = std::norm(cosine + quadrature);
        spectrum[middle+k] = std::norm(cosine - quadrature);
    };
    // Combining 191 bins costs more than it saves in the first short windows.
    if (count <= 120) {
        for (int k = 0; k <= middle; ++k) direct(k);
        return;
    }

    // Zero-padded 800-point DFT. For n = 32*m + r, bins k congruent
    // modulo 25 share exp(-2*pi*i*m*k/25). Keep one group at a time.
    constexpr int first = middle - first_guard + 1;
    for (int start = first; start < first + groups; ++start) {
        const int residue = (start - middle) % groups;
        const auto advance = std::polar(1., -full_turn * residue / groups);
        std::array<Complex, width> partial{};
        Complex phase{1};
        for (int i = 0; i < count; ++i) {
            partial[i % width] += at(i) * phase;
            if ((i + 1) % width == 0) phase *= advance;
        }
        for (int j = start; j < middle + first_guard; j += groups) {
            const auto rotation = std::polar(1., -full_turn * (j - middle) / grid);
            Complex value{}, turn{1};
            for (auto part : partial) {
                value += part * turn;
                turn *= rotation;
            }
            spectrum[j] = std::norm(value);
        }
    }

    for (int k = first_guard; k <= middle; ++k) direct(k);
    // Only a local maximum can become a competitor. Include nearly tied
    // shoulders and both neighbours for the strict comparisons in analyze.
    // The screening floor is below the 0.25118864 decision threshold.
    const double top = *std::max_element(spectrum.begin(), spectrum.end());
    std::array<bool, first_guard> revisit{};
    // A maximum at the first background bin also needs its inner neighbour.
    static_assert(first_guard < middle);
    for (int k = -first_guard; k <= first_guard; ++k) {
        const int j = middle + k;
        if (spectrum[j] < .25 * top ||
            spectrum[j] + 1e-12 * top < std::max(spectrum[j-1], spectrum[j+1])) continue;
        for (int neighbour = k - 1; neighbour <= k + 1; ++neighbour)
            if (std::abs(neighbour) < first_guard) revisit[std::abs(neighbour)] = true;
    }
    for (int k = 0; k < first_guard; ++k)
        if (revisit[k]) direct(k);
}
}  // namespace roomtone::detail
