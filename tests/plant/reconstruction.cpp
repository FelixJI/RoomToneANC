#include "../../host/plant/reconstruction.h"
#include <cstdlib>
#include <iostream>

namespace {
using namespace runtime;
using namespace simulation;

void check(int delay, double shift, double offset, int rest) {
    // Independent reference in the *global probe* frame. Carry the entire
    // probe history and line forward sample by sample before comparison.
    constexpr double probe = 97.321;
    constexpr int origin = verification_end * block;
    const int start = origin + rest;
    const double locked = probe + shift;
    const auto turn = [](double cycles) { return std::polar(1., 2.*std::acos(-1.)*cycles/audio::rate); };
    const IQ measured{.58, -.91}, gain{.77, -.88}, tail{.13, -.44};
    const DecayFit fit{"supported", 350., offset, 12., 10., gain, tail};
    FittedEcho predictor;
    predictor.start(fit, measured, probe, locked, delay, start);
    const auto command = [](int i) -> IQ {
        if (i < 0 || i >= 6 * int(block)) return {};
        return .1 * polarity[(i/block)%4];
    };
    const IQ a = std::exp(IQ{-1./.35, 2.*std::acos(-1.)*offset} / double(audio::rate));
    IQ state{};
    for (int n = 0; n < start + 20 * int(block); ++n) {
        const int sent = n - delay;
        IQ drive{};
        if (sent >= 0 && sent < int(probes*block))
            drive = level * polarity[sent/(phase_blocks*block)];
        if (sent >= start)
            drive = command(sent-start)*turn(locked*(sent-origin))*std::conj(turn(probe*sent));
        state += (1.-a)*(drive-state);
        if (n < start) continue;
        const IQ truth = ((gain-tail)*drive + tail*state) * turn(probe*n);
        const IQ delayed = measured * turn(-shift*delay) * command(sent-start);
        const IQ predicted = predictor.shape(delayed)*turn(locked*(n-origin));
        if (!(std::abs(truth-predicted) < 1.e-10)) {
            std::cerr << "Prediction mismatch at " << n << " delay " << delay
                      << " offset " << offset << " shift " << shift << '\n';
            std::exit(1);
        }
    }
}
} // namespace

int main() {
    for (int delay : {0, 127, 128, 129, 1599, 1600})
        for (double shift : {-.049, 0., .049})
            for (double offset : {-1.4, 1.7})
                for (int rest : {0, 647 * int(runtime::block)})
                    check(delay, shift, offset, rest);
    std::cout << "PASS echo history, complex transient and carrier offsets\n";
}
