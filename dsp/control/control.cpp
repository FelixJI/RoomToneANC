#include "control.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;

bool within_offset(double a, double b) {
    constexpr double rounding = band_high_hz * std::numeric_limits<double>::epsilon();
    return std::abs(a - b) <= Control::tolerance_hz + rounding;
}

IQ bound(IQ z, double max_amp) {
    const double a = std::abs(z);
    return a > max_amp ? z * (max_amp / a) : z;
}
}

void Projection::add(double x, IQ carrier) {
    sum += x * std::conj(carrier);
    image += std::conj(carrier * carrier);
    ++count;
}

IQ Projection::value() const {
    const double det = double(count) * count - std::norm(image);
    if (det <= 1e-9) return {};
    return 2.0 * (double(count) * sum - image * std::conj(sum)) / det;
}

Calibration identify(Context context, double hz, int delay_samples, double probe, IQ positive, IQ negative) {
    return {context, hz, delay_samples, probe > 0 && probe <= Control::limit
        ? (positive - negative) / (2 * probe) : IQ{}};
}

void Control::stop(const char* why) {
    u = {};
    active = false;
    reason = why;
}

void Control::select(Context current) {
    if (active && (selected.path_id != current.path_id ||
                   selected.calibration_id != current.calibration_id)) stop("stale_model");
    selected = current;
}

bool Control::matches(double calibrated_hz, double tracked_hz) {
    return in_band(calibrated_hz) && in_band(tracked_hz) && within_offset(calibrated_hz, tracked_hz);
}

void Control::enable(Calibration model, bool timed_ramp) {
    if (active || reason || !lock.confirmed()) return;
    if (!selected.path_id || !selected.calibration_id ||
        selected.path_id != model.context.path_id ||
        selected.calibration_id != model.context.calibration_id) {
        stop("stale_model");
        return;
    }
    if (!matches(model.hz, lock.hz)) {
        stop("frequency");
        return;
    }
    if (model.delay_samples < 0 || model.delay_samples > max_delay ||
        !std::isfinite(std::abs(model.h)) || std::abs(model.h) < 0.2 || std::abs(model.h) > 4) {
        stop("invalid_path");
        return;
    }
    path = model;
    carrier_hz = lock.hz;
    // H includes the delay at the probe frequency. Rotate only the known
    // delay component to the fixed carrier chosen on re-lock.
    path.h *= std::polar(1.0, -tau * (carrier_hz - model.hz) * model.delay_samples / Tracker::rate);
    if (timed_ramp) ramp_end = next + 2 * Tracker::rate;
    active = true;
}

// A faded microphone can reconstruct a plausible source from the
// delayed command alone. A steady matched loop normally leaves
// ~1/51 residual from leakage. Allow brief crossings through a null.
bool Control::weak_input(double projection_noise) {
    constexpr double weak = .012;
    const IQ ratio = e / d;
    // Smooth the ratio power over a few reports. A single large noise
    // projection must not erase a long sequence of faint observations.
    weak_power += .4 * (std::norm(ratio) - weak_power);
    if (weak_power >= weak*weak) {
        quiet_residual = faint = 0;
        quadrature = real_mean = real_power = 0;
        return false;
    }

    // A weak adjacent tone rotates in the complex plane. A real level
    // ramp through a null stays mostly in phase. Estimate the quadrature
    // power above the projected background, allowing 50% margin. Do not
    // let broadband noise alone reset the weak-carrier clock.
    faint = std::min(16, faint + 1);
    constexpr double floor = .001;
    const double margin = 1.5 * projection_noise / std::norm(d);
    quadrature += (ratio.imag()*ratio.imag() - margin - quadrature) / faint;

    // A faint neighbour can put even an echo-dominated residual slightly
    // in phase. Noise can move individual projections away from the
    // first one. Check whether the in-phase component has settled,
    // forgetting the preceding fade faster than the 16-report guard.
    const int span = std::min(faint, 5);
    real_mean += (ratio.real() - real_mean) / span;
    real_power += (ratio.real()*ratio.real() - margin - real_power) / span;
    const bool settled = real_mean < weak / 3 && real_power - real_mean*real_mean < 4*floor*floor;
    if (faint == 16 && (quadrature > 2 * floor*floor || settled)) return true;

    if (!quiet_residual || std::abs(ratio - weak_ratio) > .003) {
        weak_ratio = ratio;
        quiet_residual = 1;
    } else if (++quiet_residual >= 12) return true;
    return false;
}

// An enable ticket can arrive partway through a report. Start early only
// with a clear match. Otherwise collect complete reports in silence.
// Average magnitudes, not phases that can rotate between reports.
bool Control::accepts_onset(bool partial, double projection_noise) {
    const double peak = tracker.confirmed_level();
    const double tolerance = .005 * peak;  // half of the 1% onset step
    const double difference = std::abs(std::abs(d) - peak);
    const double margin = 4 * std::sqrt(projection_noise);
    if (partial) return difference + margin < tolerance;

    onset_sum += std::abs(d);
    onset_variance += projection_noise;
    ++onset_reports;
    const double error = std::abs(onset_sum / onset_reports - peak);
    const double sigma = std::sqrt(onset_variance) / onset_reports;
    // Never let the average conceal a large jump in the current report.
    if (difference < tolerance + margin && error < tolerance + 4 * sigma) {
        if (sigma <= .002 * peak && error < tolerance) return true;
        if (sigma > .002 * peak && onset_reports < 20) {
            if (ramp_end) ramp_end += Tracker::rate / 10;
            return false;
        }
    }
    stop("lost_lock");
    return false;
}

bool Control::ingest(std::uint64_t first, const Tracker::Block& mic) {
    static_assert(block == std::tuple_size<Tracker::Block>::value);
    if (reason) return false;
    if (first != next) {
        stop("gap");
        return true;
    }
    next += block;
    history[head] = u;
    Tracker::Block reconstructed{};
    block_power = 0;
    for (int i = 0; i < block; ++i) {
        const double x = mic[i];
        if (!std::isfinite(x) || std::abs(x) >= 1) {
            stop(std::isfinite(x) ? "clipping" : "nonfinite");
            return true;
        }
        double source = x;
        if (active) {
            // H includes the carrier rotation. Delay only the applied envelope.
            const int back = (path.delay_samples + block - 1 - i) / block;
            const IQ applied = history[(head + capacity - back) % capacity];
            const IQ carrier = std::polar(1.0, tau * carrier_hz * double(first + i) / Tracker::rate);
            source -= std::real(path.h * applied * carrier);
            error_window.add(x, carrier);
            mic_energy += x * x;
            source_window.add(source, carrier);
        }
        block_power += source * source / block;
        reconstructed[i] = static_cast<float>(source);
    }
    head = (head + 1) % capacity;
    // An enable ticket alone is not a running loop. In particular,
    // the first reference window after a return must qualify afresh.
    const double driving_hz = active && u != IQ{} ? carrier_hz : 0.;
    if (!tracker.process(first, reconstructed, lock, driving_hz)) return false;
    if (!active) return true;

    e = error_window.value();
    d = source_window.value();
    // Projecting white noise of mean square P onto either quadrature
    // of a real sinusoid gives variance ~2P/N over N samples. The actual
    // report spans 96 or 104 ms. Remove the fitted carrier first.
    constexpr int full_report = Tracker::rate / 10 / block * block;
    const bool partial = !updates && error_window.samples() < full_report;
    const double input_power = mic_energy / error_window.samples();
    const double background = std::max(0., input_power - error_window.fitted_power(e));
    const double projection_noise = 2 * background / error_window.samples();
    mic_energy = 0;
    error_window = source_window = {};
    if (!lock.confirmed()) {
        stop("lost_lock");
        return true;
    }
    if (!matches(path.hz, lock.hz) || !matches(carrier_hz, lock.hz)) {
        stop("frequency");
        return true;
    }
    if (!updates && !accepts_onset(partial, projection_noise)) return true;
    // Only the phase can follow the tone. Keep the original amplitude
    // for disappearance, mismatch and gain checks throughout this event.
    constexpr double period = 0.1;
    if (!updates) reference = last_source = d;
    loud = std::norm(e) > 1.995262315 * std::norm(reference) ? loud + 1 : 0;
    if (loud >= 2) stop("amplification");
    else if (std::abs(d) < 1e-5 || std::abs(d) < 0.25 * std::abs(reference)) stop("source_lost");
    else if (std::abs(d - last_source) > 0.45 * std::abs(reference) ||
             std::abs(std::abs(d) - std::abs(reference)) > 0.45 * std::abs(reference)) stop("mismatch");
    else if (weak_input(projection_noise)) stop("mismatch");
    else {
        const double ramp = next < ramp_end ? 1.0 - double(ramp_end - next) / (2 * Tracker::rate) : 1.0;
        // Each pair of adjacent 96/104 ms projections has centres 100 ms
        // apart. Lead the complex envelope by one report, not the oscillator.
        constexpr double max_turn = tau * tolerance_hz * period;
        const double turn = std::arg(d * std::conj(last_source));
        // A long spectral fit can lag a real excursion. Check a second,
        // one-second estimate using the full, unclamped phase increments.
        turns[updates % turns.size()] = turn;
        if (updates >= int(turns.size())) {
            double sum = 0, squares = 0;
            for (double value : turns) {
                sum += value;
                squares += value * value;
            }
            // Never integrate the spectral fit indefinitely: a tiny fixed
            // estimator bias would accumulate into a false phase fault.
            // A short estimate is noisy at an inclusive boundary. Require
            // three consecutive excursions on the same side. The long
            // tracker, sudden changes and loss of lock still veto at once.
            const double raw = carrier_hz + sum / (tau * period * turns.size());
            // Early veto only: one-second endpoints can straddle a
            // permitted edge due to projection noise. Require evidence
            // beyond their observed jitter, capped at 5 mHz. This does
            // not move either limit applied to the long-window lock.
            const double variance = (squares - sum*sum/turns.size()) / turns.size();
            const double uncertainty = std::min(.005, 3*std::sqrt(std::max(0., variance))/tau);
            const int side = raw < carrier_hz ? -1 : 1;
            const double inner = raw - side * std::min(uncertainty, std::abs(raw - carrier_hz));
            const double recent = std::round(1000 * inner) / 1000;
            const bool outside = !matches(path.hz, recent) || !matches(carrier_hz, recent);
            excursion = outside ? (excursion * side > 0 ? excursion + side : side) : 0;
            if (std::abs(excursion) >= 3) {
                stop("frequency");
                return true;
            }
        }
        advance += 0.2 * (std::clamp(turn, -max_turn, max_turn) - advance);
        last_source = d;
        const IQ corrected = 0.999 * u - ramp * 0.05 * std::conj(path.h) * e / (std::norm(path.h) + 1e-6);
        const IQ proposal = corrected * std::polar(1., ramp * advance);
        const double ceiling = limit * std::min(ramp, std::min(++updates, 20) / 20.0);
        u += bound(bound(proposal, ceiling) - u, slew);
    }
    return true;
}
}  // namespace roomtone
