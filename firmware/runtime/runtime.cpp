#include "runtime.h"
#include <algorithm>
#include <cstring>
#include <new>

namespace runtime {
IQ carrier(double hz, Sample n) {
    return std::polar(1.0, 6.283185307179586 * hz * double(n) / audio::rate);
}

void Worker::Prefix::observe(const Ticket& t, const audio::Block& x, IQ z, double fitted, Result& out) {
    // The first block after expiry can veto a discontinuity. It can
    // never supply frequency evidence for the pre-deadline interval.
    if (blocks) {
        out.continues = std::norm(z - previous) <= 0.01 * std::norm(previous);
        turn += z * std::conj(previous);
    }
    previous = z;
    ++blocks;
    power += out.power;
    residual += std::max(0.0, out.power - fitted);
    if (!t.closing || blocks > warmup_blocks) return;

    constexpr double tau = 6.283185307179586;
    // Empirical margin. Allow four times the RMS phase error
    // proxy at each end, divided by the observed
    // time span. A short or noisy estimate cannot spend the whole
    // frequency tolerance just on its center value.
    const double span = std::max(1u, blocks - 1) * block / double(audio::rate);
    const double margin = 8 * std::sqrt(residual / (power * block)) / (tau * span);
    if (residual > power * 0.1 || margin >= roomtone::Control::tolerance_hz) return;
    out.margin_hz = margin;
    if (blocks > 1) {
        if (turn != IQ{}) out.prefix_hz = t.hz + std::arg(turn) * audio::rate / (tau * block);
        return;
    }
    // One complete block spans less than a period. Fit the
    // identity x[i-d]+x[i+d] = 2 cos(w*d) x[i] near a quarter period.
    constexpr unsigned d = audio::rate / (4 * 100);
    double cross = 0, energy = 0;
    for (unsigned i = d; i < block - d; ++i) {
        cross += double(x[i]) * (double(x[i-d]) + x[i+d]);
        energy += 2 * double(x[i]) * x[i];
    }
    if (energy > 0 && std::abs(cross) <= energy)
        out.prefix_hz = std::acos(cross / energy) * audio::rate / (tau * d);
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
