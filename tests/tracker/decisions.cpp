// Exercise the public tracker on synthetic inputs only.
#include "../../dsp/tracker/tracker.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using namespace roomtone;
constexpr double tau = 6.283185307179586;

template<class Signal>
Estimate replay(int seconds, Signal at) {
    Tracker tracker;
    Tracker::Block block;
    Estimate last{};
    for (int n = 0; n < seconds * Tracker::rate; n += int(block.size())) {
        for (int j = 0; j < int(block.size()); ++j) block[j] = float(at(n + j));
        tracker.push(n, block, last);
    }
    if (last.end_sample != unsigned(seconds * Tracker::rate)) std::abort();
    return last;
}

void require(bool ok, const char* test, int phase) {
    if (!ok) {
        std::fprintf(stderr, "%s failed at phase %d\n", test, phase);
        std::exit(1);
    }
}
}  // namespace

int main() {
    // At 1 s, the periodic Hann window puts exactly 1/4 of the power
    // at the next integer bin. The bar on the right starts at +1 Hz.
    for (int hz : {90, 100}) {
        for (int shift = 0; shift < 16; ++shift) {
            auto tone = replay(1, [=](int n) {
                const double angle = tau * hz * (n + shift) / 16000;
                return std::round(32768 * .12 * std::cos(angle)) / 32768;
            });
            const int j = (hz - 90) / 2;
            require(tone.bands[j] == 9 && tone.bands[j+1] == 8,
                    hz == 90 ? "90 Hz bars" : "100 Hz bars", shift);
        }
    }

    // Taper only the second tone to cross the competing-peak threshold
    // without first failing the 0.85 confidence gate. sum(w*w)/sum(w) = 3/4.
    for (int side : {-1, 1}) {
        const double amplitude = 4. / 3 * std::sqrt(.25118864) * (1 + side * 1e-5);
        auto result = replay(1, [=](int n) {
            const int cycle = n / 160;
            const double w = .5 - .5 * std::cos(tau * cycle / 100);
            const double angle = tau * (n % 160) / 160;
            return .25 * (std::cos(angle) + amplitude * w * std::cos(angle + tau * cycle / 10));
        });
        require(result.confidence > .85 && result.prominence_db > 10 &&
                std::string_view(result.reason) == (side < 0 ? "stabilizing" : "ambiguous"),
                "competing peak", side);
    }

    // An exact half-grid tie with alternating levels straddles a 1 mHz
    // rounding boundary. It stays a single, confirmed tone after settling.
    for (int shift : {0, 1, 4, 17}) {
        auto result = replay(15, [=](int n) {
            const int i = n / 160, j = n % 160 + shift;
            auto square = [](int x) { return x % 160 < 80 ? .25 : -.25; };
            double level = 1 + (i % 2 ? 1. : -1.) / 256 + (i >= 1050 && i < 1350 ? 1. / 1024 : 0.);
            return level * (square(j + i/2) + square(j + (i+1)/2)) / 2;
        });
        require(result.confirmed() && std::abs(result.raw_hz - 100.3125) < 1e-7 &&
                (result.hz == 100.312 || result.hz == 100.313), "half grid", shift);
    }
}
