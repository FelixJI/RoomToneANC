#pragma once

#include "decay.h"
#include <string_view>

namespace simulation {
// Host study only. This model sees the original probe observations and
// command history, never ModalPath or its parameters.
class FittedEcho final : public roomtone::Control::EchoStudy {
    roomtone::IQ state{}, pole{}, feed{}, steady{}, transient{};

public:
    static bool supported(const DecayFit& fit) {
        return std::string_view(fit.reason) == "supported";
    }

    // first is the first sample passed to the enabled controller. The
    // local clock starts after verification. Probe tickets start at zero.
    void start(const DecayFit& fit, roomtone::IQ measured, double probe_hz,
               double carrier_hz, int delay, runtime::Sample first) {
        using namespace runtime;
        const IQ a = std::exp(-1000. / (audio::rate * fit.time_ms)) * carrier(fit.detune_hz, 1);
        pole = a * carrier(probe_hz - carrier_hz, 1);
        feed = 1. - a;
        steady = fit.gain / measured;
        transient = fit.tail / measured;

        // Advance the known four probe steps through the fitted pole,
        // including all the silent samples up to (but not including) first.
        const IQ segment = std::pow(a, int(phase_blocks * block));
        IQ history{};
        for (IQ direction : polarity) {
            const IQ u = level * direction;
            history = u + segment * (history - u);
        }
        history *= std::pow(a, int(first - probes * block - delay));
        const IQ frame = carrier(carrier_hz, verification_end * block)
                       * carrier(probe_hz - carrier_hz, first - 1);
        state = measured * frame * history;
    }

    roomtone::IQ shape(roomtone::IQ delayed) override {
        // Control::enable already rotates the measured gain for the fixed
        // delay. Only the recursive state needs another change of frame.
        state = pole * state + feed * delayed;
        return steady * delayed + transient * (state - delayed);
    }
};
} // namespace simulation
