// Deliberately separate from the Worker run. The assumed steady response
// here is known, even for paths that real calibration would have rejected.
#include "modal.h"
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
using namespace simulation;
using roomtone::Control;
using roomtone::Tracker;
constexpr int block = std::tuple_size<Tracker::Block>::value;
constexpr int scoring = 20 * rate, event = 30 * rate, end = 36 * rate;

struct Predictor : Control::EchoStudy {
    IQ state{}, pole{};
    double input{};
    void reset(double ms, double rotation) {
        const double a = std::exp(-1000. / (ms * rate));
        pole = std::polar(a, -tau * rotation / rate);
        input = 1. - a;
    }
    IQ shape(IQ delayed) override {
        // Controller history is already delayed. Track in its locked
        // carrier frame, which can differ from the nominal probe.
        state = pole * state + input * delayed;
        return state;
    }
};

struct Trial {
    int mhz, delay, actual_ms, assumed_ms, gain_percent, delay_error, drift_mhz, rival;
};

struct Outcome {
    const char* reason = "running";
    int first = -1, stop = -1, scored{};
    double peak{}, off{}, on{}, tail{}, later{};
};

Outcome run(Trial trial) {
    const double hz = trial.mhz / 1000.;
    ModalPath plant(hz, trial.delay, trial.actual_ms, trial.actual_ms ? 1. : 0., 0.);
    const roomtone::Context context{1, 1};
    // Hold the steady transfer at the probe frequency fixed when changing
    // the assumed envelope delay. This isolates the timing error.
    const IQ gain = std::polar(trial.gain_percent / 100., .8 - tau * hz * trial.delay / rate);
    const roomtone::Calibration model{context, hz, trial.delay + trial.delay_error, gain};
    Predictor predictor;
    Control control;
    control.select(context);
    std::mt19937 noise(615);
    Outcome out;
    double base = hz, angle = .7;
    bool requested = false;
    for (int first = 0; first < end; first += block) {
        const IQ u = control.command();
        if (u != IQ{}) {
            if (out.first < 0) out.first = first;
            out.peak = std::max(out.peak, std::abs(u));
            if (first >= scoring && first < event) out.scored += block;
        }
        Tracker::Block mic;
        for (int i = 0; i < block; ++i) {
            const int n = first + i;
            double x = .12 * std::cos(angle);
            const double ramp = std::clamp((double(n)/rate - 16.) / 6., 0., 1.);
            angle += tau * (hz + trial.drift_mhz * .001 * ramp) / rate;
            if (n >= event) {
                if (trial.rival) x += .12 * oscillator(hz + 1, n).real();
                else x = 0;
            }
            x += .012 * (double(noise()) / 4294967296. - .5);
            const IQ echo = plant.step(u * oscillator(base - hz, n));
            mic[i] = float(x + std::real(echo * oscillator(hz, n)));
            if (n >= scoring && n < event) {
                out.off += x * x;
                out.on += double(mic[i]) * mic[i];
            }
        }
        const bool report = control.ingest(first, mic);
        if (!requested && report && control.estimate().confirmed() && !control.fault()) {
            requested = true;
            base = control.estimate().hz;
            if (trial.assumed_ms) {
                predictor.reset(trial.assumed_ms, base - hz);
                control.study = &predictor;
            }
            control.enable(model, true);
        }
        if (!control.fault()) continue;
        out.reason = control.fault();
        out.stop = first + block;
        if (control.enabled() || control.command() != IQ{}) throw std::runtime_error("stop");
        // Keep rendering the plant only, with the latched digital zero.
        // Exclude delayed commands. Measure the next full second of
        // simulated echo alone and the envelope 100 ms after drain.
        double energy = 0;
        for (int i = -trial.delay; i < rate; ++i) {
            const IQ z = plant.step(control.command());
            if (i < 0) continue;
            const double y = std::real(z * oscillator(hz, out.stop + trial.delay + i));
            energy += y * y;
            if (i == rate/10) out.later = std::abs(z);
        }
        out.tail = std::sqrt(energy / rate);
        break;
    }
    if (out.first < 0 && !control.fault()) out.reason = "not_started";
    return out;
}
} // namespace

int main() {
    std::cout << std::setprecision(17);
    Trial t{};
    while (std::cin >> t.mhz >> t.delay >> t.actual_ms >> t.assumed_ms >> t.gain_percent
                    >> t.delay_error >> t.drift_mhz >> t.rival) {
        if (!roomtone::in_band(t.mhz / 1000.) || t.delay < 0 || t.delay > Control::max_delay ||
            t.actual_ms < 0 || t.actual_ms > 500 || t.assumed_ms < 0 || t.assumed_ms > 500 ||
            t.gain_percent < 90 || t.gain_percent > 110 ||
            t.delay_error < -t.delay || t.delay_error > Control::max_delay - t.delay ||
            t.drift_mhz < -50 || t.drift_mhz > 50 || (t.rival != 0 && t.rival != 1)) return 1;
        const auto r = run(t);
        std::cout << t.mhz << ' ' << t.delay << ' ' << t.actual_ms << ' ' << t.assumed_ms << ' '
                  << t.gain_percent << ' ' << t.delay_error << ' ' << t.drift_mhz << ' ' << t.rival
                  << ' ' << r.reason << ' ' << r.first << ' ' << r.stop << ' ' << r.peak
                  << ' ' << r.scored << ' ';
        if (r.scored == event - scoring && (r.stop < 0 || r.stop > event))
            std::cout << 10 * std::log10(r.off / r.on);
        else std::cout << '-';
        if (r.stop >= 0) std::cout << ' ' << r.tail << ' ' << r.later;
        else std::cout << " - -";
        std::cout << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
