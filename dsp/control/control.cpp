#include "control.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;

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
    // Allow rounding of both binary64 inputs at the inclusive 50 mHz edge.
    constexpr double rounding = 105 * std::numeric_limits<double>::epsilon();
    return calibrated_hz >= 95 && calibrated_hz <= 105 && tracked_hz >= 95 && tracked_hz <= 105 &&
           std::abs(calibrated_hz - tracked_hz) <= tolerance_hz + rounding;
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
            source_window.add(source, carrier);
        }
        block_power += source * source / block;
        reconstructed[i] = static_cast<float>(source);
    }
    head = (head + 1) % capacity;
    if (!tracker.push(first, reconstructed, lock)) return false;
    if (!active) return true;

    e = error_window.value();
    d = source_window.value();
    error_window = source_window = {};
    if (!lock.confirmed()) {
        stop("lost_lock");
        return true;
    }
    if (!matches(path.hz, lock.hz) || !matches(carrier_hz, lock.hz)) {
        stop("frequency");
        return true;
    }
    if (!updates) reference = d;
    loud = std::norm(e) > 1.995262315 * std::norm(reference) ? loud + 1 : 0;
    if (loud >= 2) stop("amplification");
    else if (std::abs(d) < 1e-5 || std::abs(d) < 0.25 * std::abs(reference)) stop("source_lost");
    else if (std::abs(d - reference) > 0.45 * std::abs(reference)) stop("mismatch");
    else {
        const double ramp = next < ramp_end ? 1.0 - double(ramp_end - next) / (2 * Tracker::rate) : 1.0;
        const IQ proposal = 0.999 * u - ramp * 0.05 * std::conj(path.h) * e / (std::norm(path.h) + 1e-6);
        const double ceiling = limit * std::min(ramp, std::min(++updates, 20) / 20.0);
        u += bound(bound(proposal, ceiling) - u, slew);
    }
    return true;
}
}  // namespace roomtone
