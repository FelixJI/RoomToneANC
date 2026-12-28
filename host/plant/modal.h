#pragma once
#include "path.h"

namespace simulation {
// Complex envelope in the frame of the nominal probe, at 16 kHz. The
// direct and decaying paths share the same gain at that frequency.
class ModalPath {
    IQ transfer, pole, state{};
    double fraction;
    std::deque<IQ> line;
public:
    ModalPath(double hz, int delay, double time_ms, double mix, double detune_hz,
              double phase = .8)
        : transfer(std::polar(1., phase - tau * hz * delay / rate)),
          pole(time_ms > 0 ? std::polar(std::exp(-1000. / (rate * time_ms)),
                                        tau * detune_hz / rate) : IQ{}),
          fraction(mix), line(delay) {}

    IQ step(IQ u) {
        line.push_back(u);
        const IQ delayed = line.front();
        line.pop_front();
        state = pole * state + (1. - pole) * delayed;
        return transfer * ((1. - fraction) * delayed + fraction * state);
    }
};
} // namespace simulation
