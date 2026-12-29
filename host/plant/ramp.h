#pragma once

#include "probe.h"
#include <vector>

namespace simulation {
struct RampDecision {
    const char* reason = "inactive";
    double fraction{};

    // Private replay evidence. Only complex command transitions, never
    // microphone samples. Offsets count samples since the enable ticket.
    struct Segment { unsigned offset; roomtone::IQ prediction; };
    std::vector<Segment> drive;
    double hz{}, gain{}, excitation{};
};

// Host-only, single-use wrapper. Observe the existing command ramp, without
// changing the calibrated gain, the error microphone or the control law.
class RampEcho final : public roomtone::Control::EchoStudy {
    using IQ = roomtone::IQ;
    static constexpr unsigned window = 10 * runtime::block; // 80 ms
    static constexpr unsigned history = 50, during = 25;
    static_assert(during * window == 2 * audio::rate);

    struct Level { double amplitude, variance; };
    std::array<Level, history> prior{};
    unsigned complete{}, observed{};
    double energy{}, mean{}, variance{}, xx{}, xy{}, yy{}, sum_x{};
    double tt{}, tx{}, ty{}, sum_t{};
    roomtone::Projection source{}, effect{};
    IQ clock{}, step{};
    audio::Block input{};
    unsigned cursor{};
    bool collecting{};
    EchoStudy& frozen;
    RampDecision& decision;

    void listen(const runtime::Ticket& t, const audio::Block& mic) {
        IQ c = runtime::carrier(t.hz, t.first);
        const IQ delta = runtime::carrier(t.hz, 1);
        for (double v : mic) {
            source.add(v, c);
            energy += v*v;
            c *= delta;
        }
        if (source.samples() != int(window)) return;
        const IQ tone = source.value();
        const double background = std::max(0., energy/window - source.fitted_power(tone));
        prior[complete % history] = {std::abs(tone), 2*background/window};
        ++complete;
        source = {};
        energy = 0;
    }

    void begin() {
        source = {}; // discard a partial listening window
        if (complete < history) {
            decision.reason = "short_history";
            return;
        }
        double white = 0;
        for (auto v : prior) {
            mean += v.amplitude/history;
            white += v.variance/history;
        }
        for (auto v : prior)
            variance += (v.amplitude-mean)*(v.amplitude-mean)/(history-1);
        // As in Control, 2P/N estimates quadrature noise for white samples.
        // Large amplitude scatter makes the stable-source assumption suspect.
        if (!(mean > 0 && variance <= 4*white)) {
            decision.reason = "unstable";
            return;
        }
        decision.reason = "incomplete";
        collecting = true;
    }

    void observe() {
        const IQ d = source.value(), p = effect.value();
        // First-order amplitude response to an in-phase gain error.
        const double x = std::real(std::conj(d)*p) / std::max(1.e-8, std::abs(d));
        const double y = std::abs(d) - mean;
        const double t = observed + .5; // midpoint since enable, in 80 ms windows
        tt += t*t;
        tx += t*x;
        ty += t*y;
        sum_t += t;
        sum_x += x;
        xx += x*x;
        xy += x*y;
        yy += y*y;
        source = effect = {};
        if (++observed != during) return;

        collecting = false;
        if (!(xx > 1.e-6)) {
            decision.reason = "weak_drive";
            return;
        }
        decision.excitation = xx;
        const double beta = xy/xx;
        const double residual = (yy - beta*xy)/(during-1);
        // Every residual shares the same pre-enable mean. This is a
        // screening heuristic, not an independence or significance test.
        const double noise = std::max({variance, residual, 1.e-12*mean*mean});
        const double bound = noise * (1 + sum_x*sum_x/(history*xx));
        if (!(std::abs(beta) <= .008)) decision.reason = "out_of_range";
        else if (!(beta*xy > 2.5*2.5*bound)) decision.reason = "inconclusive";
        else {
            // Project time off the drive: z = t - a*x. A residual slope
            // (or no independent time direction) can only veto this fit.
            // Include the same uncertainty from the shared listening mean.
            const double a = tx/xx;
            const double zz = tt - a*tx;
            const double zy = ty - a*xy;
            const double sz = sum_t - a*sum_x;
            if (!(zz > 1.e-12*tt) || zy*zy > 2.5*2.5*noise*(zz + sz*sz/history))
                decision.reason = "trend";
            else {
                decision.reason = "adjusted";
                decision.fraction = .5*beta;
            }
        }
    }

public:
    RampEcho(EchoStudy& model, RampDecision& result) : frozen(model), decision(result) {}

    // Called before Worker processes this block. No control sample enters
    // the estimate before its matching delayed prediction arrives in shape().
    void prepare(const runtime::Ticket& t, const audio::Block& mic) {
        if (t.mode == runtime::Mode::Listening) return listen(t, mic);
        if (t.enable) {
            decision.hz = t.hz;
            begin();
        }
        if (!collecting) return;
        input = mic;
        cursor = 0;
        clock = runtime::carrier(t.hz, t.first - verification_end * runtime::block);
        step = runtime::carrier(t.hz, 1);
    }

    IQ shape(IQ delayed) override {
        const IQ raw = frozen.shape(delayed);
        if (!collecting) return raw + decision.fraction*delayed;
        auto& segments = decision.drive;
        if (delayed != (segments.empty() ? IQ{} : segments.back().prediction))
            segments.push_back({observed*window + unsigned(source.samples()), delayed});
        source.add(input[cursor++] - std::real(raw*clock), clock);
        effect.add(std::real(delayed*clock), clock);
        clock *= step;
        if (source.samples() == int(window)) observe();
        return raw; // even the last sample used for the fit is unchanged
    }
};
} // namespace simulation
