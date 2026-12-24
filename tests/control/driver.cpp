#include "../../host/plant/path.h"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>

namespace {
using namespace simulation;
using roomtone::Control;
using roomtone::Tracker;
constexpr int event = 14 * rate;
constexpr int duration = 22 * rate;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// Seek directly to the scored interval using the declared seed. The main
// simulation must have consumed one draw per sample, including warm-up.
void check_stimulus(const std::string& name, unsigned seed, double hz) {
    std::ifstream saved(name + ".bin", std::ios::binary);
    saved.exceptions(std::ios::badbit | std::ios::failbit);
    std::mt19937 reference(seed);
    reference.discard(duration - 4 * rate);
    for (int n = duration - 4 * rate; n < duration; ++n) {
        float pair[2];
        saved.read(reinterpret_cast<char*>(pair), sizeof(pair));
        const double tone = 0.12 * std::cos(tau * hz * n / rate + 0.7);
        const double noise = 0.012 * (double(reference()) / 4294967296.0 - 0.5);
        if (!(std::abs(pair[0] - tone - noise) <= 1e-8))
            throw std::runtime_error(name + " wrong stimulus at " + std::to_string(n));
    }
}

void run(std::ofstream& trace, std::ofstream& summary, const std::string& name,
         unsigned seed, double hz, double gain, double angle, int delay) {
    const bool steady = name.find("steady") == 0;
    const bool stale = name == "stale_path" || name == "stale_cal";
    const bool swap = name == "swap_path" || name == "swap_cal";
    const bool fault = !steady && !stale && name != "limit" && name != "reject" && name != "listen";
    const IQ base = std::polar(gain, angle * tau / 360);
    Path plant(base, delay);
    Control control;
    const roomtone::Context initial{delay == 37 ? 1u : 2u, 1};
    auto current = initial;
    control.select(current);
    roomtone::Calibration model{};
    std::mt19937 noise(seed);
    std::ofstream pairs;
    if (steady) {
        pairs.open(name + ".bin", std::ios::binary);
        pairs.exceptions(std::ios::badbit | std::ios::failbit);
    }
    int last_nonzero = -1, trip = -1;
    double peak = 0, max_step = 0, error = 0;
    bool attempted = false;
    for (int first = 0; first < duration; first += 128) {
        const IQ u = control.command();
        check(std::abs(u) <= Control::limit + 1e-12, name + " output");
        peak = std::max(peak, std::abs(u));
        if (std::abs(u) > 0) {
            last_nonzero = first + 127;
            check(control.estimate().confirmed() && control.enabled() && trip < 0, name + " unauthorized");
        }
        if (first == event) {
            if (name == "phase") plant.transfer = -base;
            if (name == "notch") plant.transfer = base * 0.01;
            if (fault && !swap) check(std::abs(u) > 0.08, name + " inactive before injection");
        }
        Tracker::Block mic;
        for (int i = 0; i < 128; ++i) {
            const int n = first + i;
            const bool stopped = (name == "stop" || name == "self") && n >= event && n < event + 2 * rate;
            const double background = (double(noise()) / 4294967296.0 - 0.5) * 0.012;
            const double off = stopped ? (name == "self" ? 0 : background)
                : 0.12 * std::cos(tau * hz * n / rate + 0.7) + background;
            const double echo = plant.sample(u * oscillator(model.hz, n));
            mic[i] = static_cast<float>(off + echo);
            if (steady && n >= duration - 4 * rate) {
                check(control.enabled() && std::abs(u) > 0, name + " missing steady window");
                const float pair[] = {static_cast<float>(off), mic[i]};
                pairs.write(reinterpret_cast<const char*>(pair), sizeof(pair));
            }
        }
        if (first == event && name == "clip") mic[0] = 1;
        if (first == event && name == "invalid") mic[0] = std::numeric_limits<float>::quiet_NaN();
        const int gap = name == "gap" && first >= event ? 128 : 0;
        const bool report = control.ingest(first + gap, mic);
        if (swap && first + 128 == event) {
            check(std::abs(u) > 0.08, name + " inactive before swap");
            if (name == "swap_path") {
                current.path_id = 2;
                plant = Path(std::polar(1.2, 135 * tau / 360), 1557);
            } else ++current.calibration_id;
            control.select(current);
        } else if (!report) continue;
        const auto& estimate = control.estimate();
        if (!attempted && estimate.peak_pending && name != "listen") {
            // Even a plausible calibration cannot bypass the single-peak check.
            control.enable({initial, estimate.hz, delay, base});
            check(!control.enabled() && !control.fault() && control.command() == IQ{}, name + " early enable");
        } else if (!attempted && estimate.valid && name != "listen") {
            model = calibrate(plant, initial, estimate.hz, delay);
            error = std::abs(model.h - base * oscillator(estimate.hz, -delay));
            check(error < 1e-9, name + " identification");
            if (name == "stale_path") ++current.path_id;
            if (name == "stale_cal") ++current.calibration_id;
            control.select(current);
            control.enable(model);
            attempted = true;
        }
        const IQ next = control.command();
        if (control.fault()) {
            if (trip < 0) trip = first + 128;
            control.enable(model);  // Even a fresh enable must not clear a latch.
            check(!control.enabled() && control.command() == IQ{}, name + " latch");
        } else {
            const double step = std::abs(next - u);
            check(step <= Control::slew + 1e-12, name + " slew");
            max_step = std::max(max_step, step);
        }
        trace << name << ',' << first + 128 << ',' << estimate.hz << ',' << estimate.reason
              << ',' << control.enabled() << ',' << (control.fault() ? control.fault() : "none");
        for (IQ z : {u, next, model.h, control.external(), control.residual()}) {
            check(std::isfinite(std::abs(z)), name + " nonfinite");
            trace << ',' << z.real() << ',' << z.imag();
        }
        trace << '\n';
    }
    if (steady) {
        pairs.close();
        check_stimulus(name, seed, hz);
    }
    const std::string reason = control.fault() ? control.fault() : "none";
    summary << name << ',' << seed << ',' << hz << ',' << gain << ',' << angle << ',' << delay
            << ',' << model.hz << ',' << error << ',' << peak << ',' << max_step << ','
            << (fault ? event : -1) << ',' << last_nonzero << ',' << trip << ',' << reason << ','
            << initial.path_id << ',' << initial.calibration_id << ',' << current.path_id << ','
            << current.calibration_id << std::endl;
    if (swap || stale) {
        check(reason == "stale_model" && (swap ? trip == event && last_nonzero == event - 1 : peak == 0),
              name + " accepted stale model");
    } else if (fault) {
        const bool hard = name == "clip" || name == "invalid" || name == "gap";
        check(trip > event && trip <= event + (hard ? 128 : 2 * rate) && last_nonzero == trip - 1,
              name + " late stop");
        if (hard) check(reason == (name == "gap" ? "gap" : name == "clip" ? "clipping" : "nonfinite"),
                        name + " wrong fault");
    } else if (name == "reject") check(reason == "invalid_path" && peak == 0, name);
    else if (name == "listen") check(control.estimate().valid && peak == 0, name);
    else {
        check(control.enabled() && reason == "none", name + " unexpected stop");
        if (name == "limit") check(peak > 0.249 && max_step > 0.0099, name);
    }
}
}

int main() try {
    std::ofstream trace("windows.csv"), summary("cases.csv");
    trace.exceptions(std::ios::badbit | std::ios::failbit);
    summary.exceptions(std::ios::badbit | std::ios::failbit);
    trace << std::setprecision(17)
          << "case,end,hz,tracker,active,fault,u_i,u_q,next_i,next_q,h_i,h_q,d_i,d_q,e_i,e_q\n";
    summary << std::setprecision(17)
            << "case,seed,hz,gain,degrees,delay,locked_hz,h_error,peak,max_step,event,last_nonzero,trip,reason,"
               "path_id,calibration_id,end_path_id,end_calibration_id\n";
    unsigned seed = 5100;
    for (int delay : {37, 1557}) {
        for (int q = 0; q < 4; ++q) {
            const auto id = std::to_string(seed);
            const double gain = 0.8 + 0.2 * q;
            const int angle = 45 + 90 * q;
            run(trace, summary, "steady" + id, seed, q % 2 ? 99.6 : 101.2, gain, angle, delay);
            // Match the original noise, phase and delay at each new frequency.
            for (int hz : {90, 93, 110})
                run(trace, summary, "steady" + std::to_string(hz) + "_" + id, seed, hz, gain, angle, delay);
            ++seed;
        }
    }
    for (std::string name : {"stop", "self", "phase", "notch", "clip", "invalid", "gap",
                             "reject", "limit", "listen"}) {
        const double gain = name == "reject" ? 0.02 : name == "limit" ? 0.3 : 1;
        run(trace, summary, name, seed++, 99.6, gain, 45, 1557);
    }
    run(trace, summary, "swap_path", 5200, 99.6, 0.8, 45, 37);
    run(trace, summary, "swap_cal", 5200, 99.6, 1.2, 135, 1557);
    run(trace, summary, "stale_path", 5200, 99.6, 0.8, 45, 37);
    run(trace, summary, "stale_cal", 5200, 99.6, 1.2, 135, 1557);
    trace.close();
    summary.close();
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
