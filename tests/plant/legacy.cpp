#include "../../dsp/control/control.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>

namespace {
using roomtone::IQ;
constexpr double tau = 6.283185307179586, hz = 99.1;
constexpr int rate = 16000, block = 128, blocks = 310;
constexpr double spacing = 4.0 / (blocks * block / double(rate));

IQ window(int trial, int first, double phase) {
    roomtone::Projection fit;
    // Both the ambient pair and the reference run continuously across trials.
    const int start = (trial * blocks + first) * block;
    for (int n = start; n < start + 40 * block; ++n) {
        const double t = n / double(rate);
        const double x = .005 * (std::cos(tau * (hz - spacing / 2) * t + phase) +
                                 std::cos(tau * (hz + spacing / 2) * t + phase + tau * .7425));
        fit.add(x, std::polar(1.0, tau * hz * t));
    }
    return fit.value();
}

// Reproduce the old fixed schedule with no contribution from the speaker.
bool legacy_accepts(double phase) {
    IQ response[3]{};
    for (int i = 0; i < 3; ++i) {
        const IQ before = window(i, 40, phase);
        const IQ plus = window(i, 110, phase);
        const IQ minus = window(i, 185, phase);
        const IQ after = window(i, 270, phase);
        response[i] = (plus - minus) / 2.0;
        const double signal = std::abs(response[i]);
        const double background = std::max({1e-7, std::abs(before), std::abs(after),
                                            std::abs((plus + minus) / 2.0)});
        if (!(signal >= 1e-6 && 20 * std::log10(signal / background) >= 10)) return false;
        for (int j = 0; j < i; ++j) {
            const IQ ratio = response[i] / response[j];
            if (!(std::abs(20 * std::log10(std::abs(ratio))) <= 2 &&
                  std::abs(std::arg(ratio)) <= tau * 20 / 360)) return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    constexpr int phases = 16;
    int accepted = 0;
    for (int p = 0; p < phases; ++p)
        if (legacy_accepts(tau * p / phases)) ++accepted;
    std::printf("Legacy false accepts at zero speaker gain: %d/%d phases (3 trials each)\n",
                accepted, phases);
    assert(accepted == phases);
    return accepted == phases ? 0 : 1;
}
