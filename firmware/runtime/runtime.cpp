#include "runtime.h"
#include <algorithm>
#include <cstring>
#include <new>

namespace runtime {
IQ carrier(double hz, Sample n) {
    return std::polar(1.0, 6.283185307179586 * hz * double(n) / audio::rate);
}

void Worker::Prefix::observe(const Ticket& t, const audio::Block& x, IQ z, double fitted, Result& out) {
    const bool jump = blocks && std::norm(z - previous) > 0.01 * std::norm(previous);
    // A gap near a zero crossing can hide in a block's projection.
    // Reject both adjacent low samples and a poor fit with nonzero
    // background. A clean 95 Hz sine cannot have two such low samples.
    const double floor = 0.00005 * std::norm(z);
    bool gap = false;
    for (float v : x) {
        const bool low = double(v) * v < floor;
        if (low && last_low) gap = true;
        last_low = low;
    }
    const bool poor_fit = fitted < 0.99 * out.power;
    out.continues = !jump && !gap;
    if (closed) {
        // Later blocks can only veto, all the way through the silent check.
        previous = z;
        out.continues = out.continues && !poor_fit;
        return;
    }
    if (poor_fit || !out.continues) invalid = true;
    // Normalized phase increments give a second frequency check.
    // The mean can cancel across a reversal. The mean square cannot.
    if (blocks) {
        const double turn = 2 * std::imag(z * std::conj(previous)) / (std::norm(z) + std::norm(previous));
        turns += turn;
        turn_squares += turn * turn;
    }
    previous = z;
    ++blocks;
    power += out.power;
    residual += std::max(0.0, out.power - fitted);

    // Each block independently fits x[i-d]+x[i+d] = 2 cos(w*d) x[i].
    // Keep both moments: opposite detunings can have zero mean error.
    constexpr unsigned d = audio::rate / (4 * 100);
    // The same recurrence holds on sums of equal subwindows. Average
    // 1 ms at a time to reduce high-frequency leakage before fitting.
    constexpr unsigned width = audio::rate / 1000;
    static_assert((block - 2 * d) % width == 0);
    double cross = 0, energy = 0;
    for (unsigned i = d; i < block - d; i += width) {
        double center = 0, sides = 0;
        for (unsigned j = i; j < i + width; ++j) {
            center += x[j];
            sides += double(x[j-d]) + x[j+d];
        }
        cross += center * sides;
        energy += 2 * center * center;
    }
    if (energy > 0 && std::abs(cross) <= energy) {
        const double cosine = cross / energy;
        sum += cosine;
        squares += cosine * cosine;
    } else invalid = true;

    if (!t.closing) return;
    closed = true;
    if (invalid) return;
    constexpr double tau = 6.283185307179586;
    constexpr double phase_scale = audio::rate / (tau * block);
    constexpr double cosine_scale = audio::rate / (tau * d);
    const unsigned steps = std::max(1u, blocks - 1);
    const double error = 8 * std::sqrt(residual / (power * block)) * phase_scale / steps;
    const double mean = sum / blocks;
    if (std::abs(mean) >= 1 || error >= roomtone::Control::tolerance_hz) return;
    if (std::sqrt(turn_squares / steps) * phase_scale > roomtone::Control::tolerance_hz) {
        out.continues = false;
        return;
    }

    // A mean error d and observed variance v give mean-square error
    // d*d + v. Reserve enough of the 50 mHz tolerance for the full
    // variance, without assuming the residual is independent noise.
    const double variance = std::max(0.0, (squares - sum * mean) / steps)
                          * cosine_scale * cosine_scale / (1 - mean * mean);
    constexpr double tolerance = roomtone::Control::tolerance_hz;
    if (variance > tolerance * tolerance) return;
    const double reserve = tolerance - std::sqrt(tolerance * tolerance - variance);
    const double local = std::acos(mean) * cosine_scale;
    const double rotation = blocks == 1 ? local : t.hz + std::asin(turns / steps) * phase_scale;
    // Repeated phase resets can hide consistent within-block detuning.
    // Require the local RMS error and the cross-block estimate with
    // its short-window allowance to meet both frequency comparisons.
    out.prefix_low_hz = std::min(local - reserve, rotation - error);
    out.prefix_high_hz = std::max(local + reserve, rotation + error);
}

Result Worker::process(const Ticket& t, const Input& in) {
    Result out{};
    out.session = t.session;
    out.first = t.first;
    out.output_denied = in.output_denied;
    out.applied_blocks = in.applied_blocks;
    auto fail = [&](const char* why) {
        out.fault = why;
        return out;
    };
    if (!t.session || t.session < session_ || in.session != t.session || in.requested_at != t.first ||
        t.mode == Mode::Locked || t.mode == Mode::Muted)
        return fail("stale");
    if (session_ != t.session) {
        // No shared state with Guard. Reconstruct in place, off the task stack.
        this->~Worker();
        new (this) Worker{};
        session_ = t.session;
        origin_ = t.first;
    }
    if (in.error != audio::Reason::none) return fail("transport");
    if (in.sequence != next_sequence_++ || in.first != in.sequence * block)
        return fail("sequence");
    if (t.release) {
        // Guard released the old session after a normal stop. Drop command,
        // lock history and ramp progress; keep only the compatible calibration.
        control_.~Control();
        new (&control_) roomtone::Control{};
        origin_ = t.first;
        samples_ = loud_ = 0;
        energy_ = baseline_ = 0;
    }
    for (float x : in.mic) {
        if (!std::isfinite(x)) return fail("nonfinite");
        if (std::abs(x) >= 1) return fail("clipping");
        out.power += double(x) * x / block;
    }

    const roomtone::Context context{t.config.path, t.config.revision};
    if (t.mode == Mode::Calibrating) {
        const unsigned i = t.probe_index;
        if (i >= probes) return fail("probe_index");
        const unsigned phase = i / phase_blocks;
        if (!i) model_ = {};
        if (i % phase_blocks < settle) return out;
        for (unsigned j = 0; j < block; ++j)
            fit_.add(in.mic[j], carrier(t.hz, t.first + j));
        if (i % phase_blocks + 1 == settle + (phase_blocks - settle) / 2) {
            front_ = fit_.value();
            fit_ = {};
        }
        if ((i + 1) % phase_blocks) return out;
        const auto back = fit_.value();
        fit_ = {};
        const auto response = (front_ + back) * 0.5;
        const double spread = std::norm(front_ - back);
        if (phase % 2 == 0) {
            first_response_ = response;
            first_spread_ = spread;
            return out;
        }
        auto measurement = roomtone::identify(context, t.hz, t.config.delay, level,
                                              first_response_, response);
        // Undo the probe rotation only on H. Background stays on the common clock.
        measurement.h *= std::conj(polarity[phase - 1]);
        const auto background = (first_response_ + response) * 0.5;
        const double gain = std::abs(measurement.h);
        if (!(gain >= 0.2 && gain <= 4)) return fail("weak_path");
        // A nearby tone rotates within a segment even if its segment means
        // mimic the probe. Require 10 dB separation relative to the response.
        const double tolerance = 0.1 * std::norm(measurement.h * level);
        if (spread > tolerance || first_spread_ > tolerance) return fail("unstable_probe");
        if (i + 1 < probes) {
            first_gain_ = measurement.h;
            first_background_ = background;
            return out;
        }
        // A source step between pairs can leave both differential gains unchanged.
        const auto ratio = measurement.h / first_gain_;
        background_tolerance_ = std::min(tolerance, 0.1 * std::norm(first_gain_ * level));
        if (std::abs(20 * std::log10(std::abs(ratio))) > 2 ||
            std::abs(std::arg(ratio)) > 0.3490658503988659 ||
            std::norm(background - first_background_) > background_tolerance_)
            return fail("unstable_probe");
        measurement.h = (measurement.h + first_gain_) * 0.5;
        if (std::abs(measurement.h) < 0.2) return fail("weak_path");
        candidate_ = measurement;
        second_background_ = background;
        control_.~Control();
        new (&control_) roomtone::Control{};
        origin_ = t.first + block * (1 + post_probe_silence);
        samples_ = 0;
        energy_ = baseline_ = 0;
        return out;
    }

    if (t.first < origin_) {
        if (t.mode != Mode::Listening || t.enable || t.applied != IQ{}) return fail("verify");
        out.estimate.reason = "verify";
        const auto remaining = (origin_ - t.first) / block;
        if (remaining > post_probe_silence - settle) return out;
        for (unsigned j = 0; j < block; ++j)
            fit_.add(in.mic[j], carrier(t.hz, t.first + j));
        if (remaining == 1) {
            const auto quiet = fit_.value();
            fit_ = {};
            if (std::norm(quiet - first_background_) > background_tolerance_ ||
                std::norm(quiet - second_background_) > background_tolerance_)
                return fail("background");
            model_ = candidate_;
            out.calibrated = true;
            out.estimate.reason = "relock";
        }
        return out;
    }
    out.calibrated = model_.hz > 0;
    if (t.enable) {
        control_.select(context);
        control_.enable(model_, true);
        if (!control_.enabled() || baseline_ <= 0) return fail("enable");
        samples_ = loud_ = 0;
        energy_ = 0;
    }
    if ((t.mode == Mode::Controlling) != control_.enabled()) return fail("mode");
    // Rotate from the controller's local tracker clock to the global output clock.
    const IQ rotation = std::conj(carrier(t.hz, origin_));
    if (t.applied != control_.command() * rotation) return fail("history");

    for (float x : in.mic) {
        energy_ += double(x) * x;
        if (++samples_ == audio::rate / 10) {
            if (!control_.enabled()) baseline_ = energy_;
            else {
                loud_ = energy_ > 1.995262315 * baseline_ ? loud_ + 1 : 0;
                if (loud_ >= 2) return fail("amplification");
            }
            samples_ = 0;
            energy_ = 0;
        }
    }
    control_.ingest(t.first - origin_, in.mic);
    if (t.hz > 0 && t.mode != Mode::Controlling) {
        // 128-point pre-screen on the raw mic while output is zero.
        roomtone::Projection fit;
        for (unsigned j = 0; j < block; ++j) fit.add(in.mic[j], carrier(t.hz, t.first + j));
        const IQ z = fit.value();
        const double amplitude = std::abs(z);
        out.present = amplitude >= screen_level;
        if (t.mode == Mode::Recur && out.present)
            prefix_.observe(t, in.mic, z, fit.fitted_power(z), out);
        out.quiet = amplitude < (reference_ > 0 ? quiet_fraction * reference_ : screen_level);
    }
    if (prefix_.blocks && (t.mode != Mode::Recur || !out.present)) prefix_ = {};
    if (t.mode == Mode::Controlling) {
        // Per-block reconstructed external power. The first consecutive low block
        // is the missing sample, not the later tracker report or latch time.
        const IQ reference = control_.initial_source();
        if (t.enable) missing_run_ = 0;
        else if (reference != IQ{} && control_.source_power() < 0.03125 * std::norm(reference)) {
            if (!missing_run_) missing_first_ = t.first;
            ++missing_run_;
        } else missing_run_ = 0;
    }
    if (!control_.fault() && t.mode == Mode::Controlling && missing_run_ >= 3) {
        out.absent = true;
        out.halt = "source_lost";
        out.missing = missing_first_;
        return out;
    }
    if (control_.fault()) {
        const char* why = control_.fault();
        const char* tracker = control_.estimate().reason;
        const bool faded = tracker && (std::strcmp(tracker, "weak_tone") == 0 || std::strcmp(tracker, "silence") == 0 ||
                                   std::strcmp(tracker, "unstable") == 0 ||
                                   std::strcmp(tracker, "low_prominence") == 0);
        // Only a vanished reconstruction is a normal-stop candidate. Mismatch,
        // amplification, ambiguity and hard faults stay protection lockouts.
        if (t.mode == Mode::Controlling && missing_run_ &&
            (std::strcmp(why, "source_lost") == 0 || (std::strcmp(why, "lost_lock") == 0 && faded))) {
            out.absent = true;
            out.halt = why;
            out.missing = missing_first_;
            out.estimate = control_.estimate();
            return out;
        }
        return fail(why);
    }
    if (control_.enabled()) reference_ = std::abs(control_.initial_source());
    out.estimate = control_.estimate();
    out.proposal = control_.command() * rotation;
    return out;
}
}  // namespace runtime
