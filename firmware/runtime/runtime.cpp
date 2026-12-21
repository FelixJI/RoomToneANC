#include "runtime.h"
#include <new>

namespace runtime {
IQ carrier(double hz, Sample n) {
    return std::polar(1.0, 6.283185307179586 * hz * double(n) / audio::rate);
}

Result Worker::process(const Ticket& t, const Input& in) {
    Result out{};
    out.session = t.session;
    out.first = t.first;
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
    for (float x : in.mic) {
        if (!std::isfinite(x)) return fail("nonfinite");
        if (std::abs(x) >= 1) return fail("clipping");
        out.power += double(x) * x / block;
    }

    const roomtone::Context context{t.config.path, t.config.revision};
    if (t.mode == Mode::Calibrating) {
        const unsigned i = t.probe_index;
        if (!i) model_ = {};
        if (i % phase_blocks >= settle)
            for (unsigned j = 0; j < block; ++j)
                fit_.add(in.mic[j], carrier(t.hz, t.first + j));
        if ((i + 1) % phase_blocks) return out;
        const auto response = fit_.value();
        fit_ = {};
        if ((i / phase_blocks) % 2 == 0) {
            positive_ = response;
            return out;
        }
        auto measurement = roomtone::identify(context, t.hz, t.config.delay, level, positive_, response);
        const auto background = (positive_ + response) * 0.5;
        const double gain = std::abs(measurement.h);
        if (!(gain >= 0.2 && gain <= 4)) return fail("weak_path");
        if (i + 1 < probes) {
            first_gain_ = measurement.h;
            first_background_ = background;
            return out;
        }
        // A source step between pairs can leave both differential gains unchanged.
        const auto ratio = measurement.h / first_gain_;
        if (std::abs(20 * std::log10(std::abs(ratio))) > 2 ||
            std::abs(std::arg(ratio)) > 0.3490658503988659 ||
            std::abs(background - first_background_) > level * 0.5)
            return fail("unstable_probe");
        measurement.h = (measurement.h + first_gain_) * 0.5;
        if (std::abs(measurement.h) < 0.2) return fail("weak_path");
        model_ = measurement;
        control_.~Control();
        new (&control_) roomtone::Control{};
        origin_ = t.first + block * (1 + post_probe_silence);
        samples_ = 0;
        energy_ = baseline_ = 0;
        out.calibrated = true;
        return out;
    }

    out.calibrated = model_.hz > 0;
    if (t.first < origin_) return out;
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
    if (control_.fault()) return fail(control_.fault());
    out.estimate = control_.estimate();
    out.proposal = control_.command() * rotation;
    return out;
}
}  // namespace runtime
