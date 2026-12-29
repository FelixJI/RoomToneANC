#include "../../host/plant/ramp.h"
#include <cstdlib>
#include <iostream>
#include <random>
#include <string_view>

namespace {
using namespace runtime;
using namespace simulation;

struct Frozen final : roomtone::Control::EchoStudy {
    unsigned calls{};
    IQ shape(IQ delayed) override {
        ++calls;
        return IQ{.72, .34} * delayed;
    }
};

enum class Variation { steady, rise, fade, aligned };

void check(double beta, unsigned listening, bool unstable, bool silent, const char* reason,
           Variation variation = Variation::steady) {
    Frozen frozen;
    RampDecision result;
    RampEcho study(frozen, result);
    std::mt19937 random(1711);
    constexpr auto origin = verification_end * block;
    constexpr unsigned duration = 2 * audio::rate;
    const IQ unit = std::polar(1., 1.3);
    const auto turn = [](double f, Sample n) {
        return std::polar(1., 2.*std::acos(-1.)*f*n/audio::rate);
    };
    Ticket t{};
    t.mode = Mode::Listening;
    t.hz = 97.321;
    t.first = origin;
    for (unsigned i = 0; i < listening; ++i) {
        audio::Block mic{};
        // Ignore an old transient and the last incomplete listening window.
        const double level = i < 10 || i >= 510 ? .17 : unstable && (i/10)%2 ? .122 : .12;
        for (unsigned j = 0; j < block; ++j) {
            const double noise = 1.e-6 * (random()/4294967296. - .5);
            mic[j] = float(level*std::real(unit * turn(t.hz, t.first+j)) + noise);
        }
        study.prepare(t, mic);
        t.first += block;
    }
    t.mode = Mode::Controlling;
    t.hz += .043;
    const bool adjusted = std::string_view(reason) == "adjusted";
    for (unsigned k = 0; k < 2*duration; k += block) {
        t.enable = k == 0;
        audio::Block mic{};
        // 25 window midpoints. Only 'aligned' makes the drive exactly
        // proportional to time, so even a steady source is ambiguous.
        const double t_mid = (k/(10*block))%25 + .5;
        const double level = .07 * (t_mid + (variation == Variation::aligned ? 0. : .5)) / 25;
        const double slope = variation == Variation::rise ? .005 : variation == Variation::fade ? -.005 : 0.;
        const double amplitude = .12 * (1 + slope*t_mid/25);
        const IQ delayed = silent ? IQ{} : -level*unit;
        const IQ predicted = IQ{.72, .34} * delayed;
        // A different error after the first fit must never trigger refitting.
        const IQ total = amplitude*unit + predicted + (k < duration ? beta : -beta)*delayed;
        for (unsigned i = 0; i < block; ++i)
            mic[i] = float(std::real(total * turn(t.hz, t.first+i-origin)));
        study.prepare(t, mic);
        for (unsigned i = 0; i < block; ++i) {
            const IQ got = study.shape(delayed);
            const IQ expected = predicted + (k >= duration && adjusted ? .5*beta : 0.)*delayed;
            if (k < duration && got != predicted) std::abort();
            if (std::abs(got-expected) > 1.e-7) std::abort();
        }
        t.first += block;
    }
    const double step = adjusted ? .5*beta : 0.;
    if (frozen.calls != 2*duration || std::string_view(result.reason) != reason ||
        std::abs(result.fraction - step) > 1.e-6 || (!adjusted && result.fraction != 0))
        std::abort();
}
} // namespace

int main() {
    check(.006, 513, false, false, "adjusted");
    check(-.006, 513, false, false, "adjusted");
    // Without the veto, a 0.5% change reverses the apparent error.
    check(.006, 513, false, false, "trend", Variation::rise);
    check(-.006, 513, false, false, "trend", Variation::fade);
    check(.006, 513, false, false, "trend", Variation::aligned);
    check(.009, 513, false, false, "out_of_range");
    check(.006, 499, false, false, "short_history");
    check(.006, 513, true, false, "unstable");
    check(.006, 513, false, true, "weak_drive");
    std::cout << "ramp prediction, clock, fixed step and rejected evidence OK\n";
}
