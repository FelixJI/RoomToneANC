#include "../../host/plant/modal.h"

#include <cmath>
#include <complex>
#include <iostream>

namespace {
using Complex = std::complex<double>;

bool check(const char* name, int delay, double time_ms, double mix,
           double detune_hz, int duration) {
    constexpr double rate = 16000.0;
    constexpr double hz = 127.25;
    const double turns = 2.0 * std::acos(-1.0);
    const Complex input{0.62, -0.31};
    const Complex steady = std::polar(1.0, 0.8 - turns * hz * delay / rate) * input;
    simulation::ModalPath path(hz, delay, time_ms, mix, detune_hz);

    // A rectangular pulse is the difference of two delayed step responses.
    const auto step_response = [&](int count) -> Complex {
        if (count <= 0) return {};
        if (mix == 0.0) return 1.0;
        const double t = count / rate;
        return 1.0 - mix * std::polar(std::exp(-1000.0 * t / time_ms),
                                      turns * detune_hz * t);
    };
    for (int n = 0; n < delay + duration + 2048; ++n) {
        const int count = n - delay + 1;
        const Complex expected =
            steady * (step_response(count) - step_response(count - duration));
        const Complex actual = path.step(n < duration ? input : Complex{});
        if (!(std::abs(actual - expected) <= 1e-10)) {
            std::cerr << name << " sample " << n << " expected " << expected
                      << " got " << actual << '\n';
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    if (!check("delay", 37, 0.0, 0.0, 0.0, 1) ||
        !check("pure", 0, 20.0, 1.0, 0.0, 16384) ||
        !check("mixed", 53, 25.0, 0.37, 6.0, 16384) ||
        !check("short", 19, 13.0, 1.0, -4.75, 59)) {
        return 1;
    }
    std::cout << "PASS\n";
    return 0;
}
