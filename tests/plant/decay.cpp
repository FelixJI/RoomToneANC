#include "../../host/plant/decay.h"
#include "../../host/plant/modal.h"
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>

namespace {
using namespace simulation;
using namespace runtime;
using Samples = std::vector<float>;

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

Samples observe(double hz, int delay, unsigned seed, double ms, double phase, bool two = false,
                double background = .003) {
    ModalPath first(hz, delay, ms, ms ? .45 : 0, -.71, phase);
    ModalPath other(hz, delay, 185, .8, 1.4, phase);
    std::mt19937 random(seed);
    const IQ ambient = std::polar(background, -phase);
    Samples adc(verification_end * block);
    double noise = 0;
    for (unsigned n = 0; n < adc.size(); ++n) {
        const IQ u = n < probes * block ? level * polarity[n/(phase_blocks*block)] : IQ{};
        IQ echo = first.step(u);
        if (two) echo = .65 * echo + .35 * other.step(u);
        noise = .4 * noise + .01 * (double(random()) / 4294967296. - .5);
        const double x = std::real((echo + ambient) * carrier(hz, n)) + noise;
        adc[n] = float(std::round(x * 32768) / 32768);
    }
    return adc;
}

bool supported(DecayFit fit) { return std::string_view(fit.reason) == "supported"; }

void check(double hz, int delay, unsigned seed, double phase) {
    const auto analyze = [=](const Samples& x) { return analyze_decay(x, hz, delay); };
    require(!supported(analyze(observe(hz, delay, seed, 0, phase))), "false tail");
    auto adc = observe(hz, delay, seed, 63, phase);
    const auto estimate = analyze(adc);
    require(supported(estimate) && std::abs(estimate.time_ms - 63) < 6 &&
            std::abs(estimate.detune_hz + .71) < .22, "single pole");
    require(estimate.train_db > 6 && estimate.check_db > 6, "no independent improvement");

    // Only disturb the time-aligned holdout. Selection and training error
    // must be identical, even though the final conclusion must change.
    for (unsigned n = delay + 2*phase_blocks*block; n < adc.size(); ++n)
        adc[n] += float(.003 * carrier(hz, n).real());
    const auto disturbed = analyze(adc);
    require(!supported(disturbed) && estimate.time_ms == disturbed.time_ms &&
            estimate.detune_hz == disturbed.detune_hz && estimate.train_db == disturbed.train_db &&
            estimate.gain == disturbed.gain && estimate.tail == disturbed.tail,
            "holdout leakage");
    require(!supported(analyze(observe(hz, delay, seed, 28, phase, true))), "two strong modes");
    require(!supported(analyze(observe(hz, delay, seed, 63, phase, false, .06))), "low SNR");
    require(!supported(analyze(observe(hz, delay, seed, 900, phase))), "outside search");
}
} // namespace

int main() {
    for (double hz : {90., 99.123, 110.})
        for (int delay : {0, 1557, 1600})
            for (int i : {0, 1, 2}) check(hz, delay, 8004 + i, 2.7 * (i - 1));
    Samples empty(verification_end * block);
    require(!supported(analyze_decay(empty, 93, 37)), "zero path");
    empty[0] = std::numeric_limits<float>::quiet_NaN();
    require(std::string_view(analyze_decay(empty, 93, 37).reason) == "incomplete", "nonfinite");
    empty.pop_back();
    require(std::string_view(analyze_decay(empty, 93, 37).reason) == "incomplete", "truncated");
    std::cout << "PASS decay observation and holdout\n";
}
