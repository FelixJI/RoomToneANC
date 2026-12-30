// Direct spectral reference for the offline tracker.
#include "../../dsp/tracker/spectrum.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>

namespace {
using Complex = std::complex<double>;
constexpr double tau = 6.2831853071795864769;

void check(int count, int first, double scale) {
    std::array<Complex, 600> input{}, ring{};
    double sum_abs = 0;
    for (int i = 0; i < count; ++i) {
        const double phase = tau * i / 100;
        // Unequal tones on both sides, plus a sweep to exercise the quieter bins.
        const auto mixed = std::polar(1., 6.317 * phase)
                         + std::polar(.6, .8 - 9.75 * phase)
                         + std::polar(.35, 15 * phase - .4)
                         + std::polar(.2, -12.8 * phase)
                         + std::polar(.15, .005 * i * i);
        const double hann = .5 - .5 * std::cos(tau * i / count);
        input[i] = scale * hann * mixed;
        ring[(first + i) % 600] = input[i];
        sum_abs += std::abs(input[i]);
    }

    auto at = [&](int i) {
        if (i < 0 || i >= count) {
            std::cerr << "count=" << count << " invalid sample index=" << i << '\n';
            std::exit(1);
        }
        return ring[(first + i) % 600];
    };
    std::array<double, 241> power;
    power.fill(std::numeric_limits<double>::quiet_NaN());
    roomtone::detail::spectrum_power(count, at, power);

    // Bound absolute power error even at a spectral null, without a fixed floor.
    const double tolerance = 1e-11 * sum_abs * sum_abs;
    for (int j = 0; j < 241; ++j) {
        Complex sum{};
        for (int i = 0; i < count; ++i)
            sum += input[i] * std::polar(1., -tau * (j - 120) * i / 800);
        const double expected = std::norm(sum);
        if (!std::isfinite(power[j]) || power[j] < 0 ||
            !(std::abs(power[j] - expected) <= tolerance)) {
            std::cerr << std::setprecision(17) << "count=" << count << " first=" << first
                      << " scale=" << scale << " bin=" << j << " expected=" << expected
                      << " actual=" << power[j] << " tolerance=" << tolerance << '\n';
            std::exit(1);
        }
    }
}

// A tone halfway between bins 2 and 3 has two equal maxima. Padding the
// same window with zeros keeps that tie and the input to the phase fit.
void check_padding() {
    for (int shift = 0; shift < 16; ++shift) {
        std::array<Complex, 600> input{};
        for (int i = 0; i < 100; ++i) {
            const double hann = .5 - .5 * std::cos(tau * i / 100);
            input[i] = std::polar(hann, tau * (i + shift) * 2.5 / 800);
        }
        auto at = [&](int i) { return input[i]; };
        std::array<double, 241> short_window{}, padded{};
        roomtone::detail::spectrum_power(100, at, short_window);
        roomtone::detail::spectrum_power(600, at, padded);
        const auto peak = [](const auto& p) {
            return std::max_element(p.begin(), p.end()) - p.begin();
        };
        const auto winner = peak(short_window);
        if ((winner != 122 && winner != 123) || winner != peak(padded)) {
            std::cerr << "half-bin peak changed after padding, shift=" << shift << '\n';
            std::exit(1);
        }
    }
}

// The first background bin can itself be the competing maximum. Near a
// flat shoulder, preserve the original strict comparison with its inner
// neighbour. The tie can fall on either side on different math libraries.
void check_guard() {
    for (int side : {-1, 1}) {
        for (double delta : {-1e-11, -1e-15, 0., 1e-15, 1e-11}) {
            std::array<Complex, 490> input;
            for (int i = 0; i < 490; ++i) {
                const double t = side * tau * (i - 245) / 800;
                const double w = 1 - std::cos(tau * i / 490);
                auto tone = [=](double k) { return std::polar(1., k*t); };
                input[i] = w/8 * (tone(92.32) + w * (
                    (-.08682948174281616 + delta) * (tone(95) - tone(96))
                    + .268967278649588 * (tone(96) - .5013*tone(92))));
            }
            roomtone::detail::Powers actual, reference{};
            roomtone::detail::spectrum_power(490, [&](int i) { return input[i]; }, actual);

            // Use the old paired order, not a mathematical tie-break.
            for (int k = 92; k <= 97; ++k) {
                const auto rotation = std::polar(1., tau * (k * .125) / 100.);
                Complex phase{1}, cosine{}, sine{};
                for (auto z : input) {
                    cosine += z * phase.real();
                    sine += z * phase.imag();
                    phase *= rotation;
                }
                const Complex q{-sine.imag(), sine.real()};
                reference[120 + side*k] = std::norm(side > 0 ? cosine-q : cosine+q);
            }
            const int j = 120 + side*96;
            auto competes = [&](const auto& p) {
                return p[j] > p[j-1] && p[j] >= p[j+1]
                    && p[j] > .25118864 * p[120 + side*92];
            };
            if (competes(actual) != competes(reference)) {
                std::cerr << "guard competition changed, side=" << side
                          << " delta=" << delta << '\n';
                std::exit(1);
            }
        }
    }
}
}  // namespace

int main() {
    check_guard();
    check_padding();
    for (int count = 100; count <= 600; count += 10)
        check(count, 573, 1.);
    check(101, 0, 1.);
    check(599, 599, 1.);
    check(600, 0, 0.);
    check(510, 107, 1e-80);
}
