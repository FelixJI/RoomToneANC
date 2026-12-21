#pragma once
#include "../../dsp/control/control.h"
#include <deque>

namespace simulation {
using roomtone::IQ;
constexpr double tau = 6.283185307179586;
constexpr int rate = roomtone::Tracker::rate;

inline IQ oscillator(double hz, int n) {
    return std::polar(1.0, tau * hz * n / rate);
}

// Delay the complete analytic waveform, independently of the controller's history.
class Path {
public:
    Path(IQ gain, int delay) : transfer(gain), line(delay) {}
    double sample(IQ output) {
        line.push_back(output);
        const double y = std::real(transfer * line.front());
        line.pop_front();
        return y;
    }
    IQ transfer;

private:
    std::deque<IQ> line;
};

inline roomtone::Calibration calibrate(Path path, roomtone::Context context, double hz, int delay) {
    constexpr double level = 0.04;
    auto measure = [&](double amplitude) {
        roomtone::Projection fit;
        for (int n = -delay; n < rate; ++n) {
            const IQ carrier = oscillator(hz, n);
            const double x = path.sample(amplitude * carrier) + 0.002 * carrier.real();
            if (n >= 0) fit.add(x, carrier);
        }
        return fit.value();
    };
    const IQ plus = measure(level);
    const IQ minus = measure(-level);
    return roomtone::identify(context, hz, delay, level, plus, minus);
}
}  // namespace simulation
