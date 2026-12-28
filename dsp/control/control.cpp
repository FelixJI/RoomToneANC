#include "control.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;
constexpr double leakage = .001;
constexpr double adaptation = .05;
constexpr double regularization = 1.e-6;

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
    onset.peak = tracker.confirmed_level(lock.raw_hz);
    // H includes the delay at the probe frequency. Rotate only the known
    // delay component to the fixed carrier chosen on re-lock.
    path.h *= std::polar(1.0, -tau * (carrier_hz - model.hz) * model.delay_samples / Tracker::rate);
    if (timed_ramp) ramp_end = next + 2 * Tracker::rate;
    active = true;
}

void Control::Range::add(double x) {
    if (!count || x < low) low = x;
    if (!count || x > high) high = x;
    ++count;
}

bool Control::Range::matches(double half_width, int minimum) const {
    return count >= minimum && std::abs((high-low)/2 - half_width) < .1 * half_width;
}

// Reconstructing a source from our own output can hide a muted mic.
// Look for a change in either quadrature, even if a weak nearby tone
// keeps E/D near its usual value. Fold opposite carrier sectors together.
void Control::WeakInput::observe(double x, IQ carrier) {
    if (model == IQ{}) return;
    const double error = x - std::real(model * carrier);
    model += slope;
    if (std::abs(carrier.real()) >= std::abs(carrier.imag()))
        in_phase.add(carrier.real() > 0 ? error : -error);
    else
        quadrature.add(carrier.imag() < 0 ? error : -error);
}

bool Control::WeakInput::displaced(IQ d, double background) {
    if (model == IQ{}) model = d;
    constexpr int reports = 5;
    if (++intervals < reports) return false;
    intervals = 0;
    // Half a second, about 4000 samples per sector. For N independent
    // uniform samples the typical endpoint gap scales as width / N.
    constexpr int samples = Tracker::rate * reports / 10;
    const double width = std::sqrt(3 * background);
    const bool valid = in_phase.matches(width, 3000) && quadrature.matches(width, 3000);
    const IQ shift{in_phase.center(), quadrature.center()};
    in_phase = quadrature = {};
    // Use one 16-bit quantization step divided by sqrt(N) as an
    // empirical floor. A change in a few rounded extrema is not motion.
    const double resolution = 1. / (32768. * std::sqrt(samples / 2.));
    const bool still = valid && std::abs(shift) <= std::max(resolution, 16 * width / (samples / 2));
    // Confirm a departure from a stable scene in a second interval.
    // An early check during a fade can still see the old path.
    const bool change = pending && !still;
    pending = constant && !still;
    constant = still;
    if (valid) {
        model += shift;
        if (tracking) {
            // An off-grid steady tone has a slowly rotating envelope.
            // The innovation is centered half a window behind the end.
            const IQ correction = .25 * shift;
            slope += correction / double(samples);
            model += .5 * correction;
        }
    } else {
        model = d;
        slope = {};
    }
    tracking = valid;
    return change;
}

// A report can straddle two commands after the configured delay.
// Group microphone samples by the command that actually reached them.
// A partial, held or skipped command cannot qualify as a normal interval.
void Control::PhaseResponse::observe(double x, IQ carrier, IQ predicted, double applied_lead) {
    if (!active) return;
    constexpr int shortest = Tracker::rate / 10 / block * block;
    constexpr int longest = shortest + block;
    if (echo != predicted || angle != applied_lead) {
        if ((fit.samples() == shortest || fit.samples() == longest) && std::abs(echo) > 1.e-5) {
            pairs[next_pair] = {angle, (fit.value() / echo).imag()};
            next_pair = (next_pair + 1) % pairs.size();
            if (count < pairs.size()) ++count;
        } else count = 0;
        fit = {};
        echo = predicted;
        angle = applied_lead;
    }
    if (fit.samples() <= longest) fit.add(x, carrier);
}

bool Control::PhaseResponse::suspect(bool eligible) {
    active = eligible;
    if (!active) {
        fit = {};
        count = 0;
        return false;
    }
    if (count < pairs.size()) return false;
    // For small rotations of a cancelling signal, the quadrature
    // residual relative to its predicted echo follows the rotation.
    // Fit with a free intercept and trend. Low response calls for a
    // separate downward check, never a direct change of calibration.
    // Let a linear trend explain gradual changes in quadrature
    // during a sweep. Use pairs in time order, centered at t = 0.
    double x = 0, y = 0, xy = 0, xx = 0, tx = 0, ty = 0, tt = 0;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const auto p = pairs[(next_pair + i) % pairs.size()];
        const double t = double(i) - .5*(pairs.size()-1);
        x += p.angle;
        y += p.observed;
        xy += p.angle * p.observed;
        xx += p.angle * p.angle;
        tx += t*p.angle;
        ty += t*p.observed;
        tt += t*t;
    }
    xx -= x*x/pairs.size();
    xy -= x*y/pairs.size();
    const double spread = xx - tx*tx/tt;
    // When little else is audible, an off-grid carrier can leave a
    // few microradians of ripple. Do not fit a slope to that alone.
    const double min_rms = std::max(3.e-7, ripple);
    return spread > pairs.size()*min_rms*min_rms && xy < .3*xx && xy - tx*ty/tt < .3*spread;
}

double Control::PhaseResponse::rotation(double turn, double mean, double nominal, double maximum) {
    // Follow the measured deviation from the smoothed turn, with a
    // bounded offset rather than integrating it into oscillator phase.
    // Small carrier offsets leave an image in finite projections.
    // Scale the evidence floor with the smoothed turn, up to 10 microradians.
    ripple = std::min(1.e-5, .05 * std::abs(mean));
    const double target = active ? std::clamp(3 * (turn - mean), -.015, .015) : 0;
    const double change = std::clamp(target - lead, -maximum - nominal, maximum - nominal);
    lead += change;
    return nominal + change;
}

// At a very quiet fixed tone, a weak coherent residue can imitate the
// expected steady error. Look for natural changes of the predicted echo
// without a corresponding microphone response. Compare like-length
// reports a second apart so that 96/104 ms alternation is not motion.
bool Control::QuietResponse::suspect(IQ error, IQ source, double variance,
                                     IQ deviation, bool tracking) {
    const IQ echo = error - source;
    const Pair previous = history[next];
    history[next] = {error, echo};
    next = (next + 1) % history.size();
    const double movement = std::norm(echo - previous.echo);
    const double power = std::norm(source);
    // Estimated one-second projection noise, with a floor for rounding.
    const double sigma = std::max(1.e-7, std::sqrt(variance / power));
    // Require two settled seconds before a departure. Expire the
    // reference after three seconds so a slow ramp cannot keep probing.
    bias += .2 * (deviation.real() - bias);
    if (sigma < 4.e-6 && std::abs(bias) < sigma) {
        if (stable < 20) ++stable;
        if (stable == 20) ready = 30;
    } else stable = 0;
    // Rounded level modulation alone can look stationary for several
    // reports. Require quadrature evidence as well as in-phase drift.
    const bool eligible = ready && tracking && sigma < 4.e-6 && std::abs(bias) > 4 * sigma
                       && std::abs(deviation.real()) < WeakInput::small / 5
                       && std::abs(deviation.imag()) > 2 * sigma;
    if (ready) --ready;
    const bool changed = movement > 4 * sigma * sigma * power;
    const bool flat = std::norm(error - previous.error) < .1 * .1 * movement;
    repeats = eligible && changed && flat ? repeats + 1 : 0;
    return repeats >= 5;
}

// A matched steady loop leaves ~1/51 residual from leakage. If the
// residual dips, or stays small while the scene changes, backing off
// cancellation must expose more of the external tone.
bool Control::WeakInput::failed(IQ error, IQ source, double background,
                                double variance, double gain2) {
    const IQ ratio = error / source;
    const bool moved = displaced(source, background);
    if (remaining && !small_check) {
        if (--remaining) return false;
        // Two adjacent reports span 200 ms, including the maximum
        // path delay (100 ms) and almost a full settled report.
        return ratio.real() - before < reduction / 2;
    }
    power += .4 * (std::norm(ratio) - power);
    constexpr double threshold = .016;
    consecutive = power < threshold * threshold ? consecutive + 1 : 0;
    // Check the path once the projected residual is 10 dB down.
    // Waiting for steady leakage, or dropping the evidence as soon
    // as that leakage rises, can miss a fade during convergence.
    const bool suppressed = power < .1;
    const bool suspect = phase.suspect(!tracking && suppressed);
    const bool major = consecutive == 8 || (moved && suppressed) || suspect;
    // Never postpone a full check while testing the smaller decrease.
    if (!major && remaining) {
        if (--remaining) return false;
        const double rise = ratio.real() - before;
        if (confirming) return std::abs(rise) < .3 * small;
        // A clear rise is a response. A fall can be external motion.
        // Only a weak response followed by a flat report vetoes output.
        if (rise < small / 2 && rise >= -.3 * small) {
            before = ratio.real();
            remaining = 1;
            confirming = true;
        }
        return false;
    }
    // Equilibrium of the leaky correction below, including regularization.
    const double target = 1 / (1 + adaptation / leakage / (1 + regularization / gain2));
    const double noise = std::max(variance, 2 * background / Tracker::rate);
    if (major || quiet.suspect(error, source, noise, ratio - target, tracking) ||
        quantized.suspect(error, source, ratio - target)) {
        small_check = !major;
        confirming = false;
        quiet = {};
        quantized.reset();
        phase = {};
        before = ratio.real();
        consecutive = 0;
        remaining = settle;
    }
    return false;
}

// Fold both polarities around the phase estimated from earlier reports.
// A recent change must not set the template used to test itself.
bool Control::Onset::observing(int updates) const {
    return bounded && reports > (updates ? 1 : 0);
}

void Control::Onset::observe(double x, IQ carrier) {
    const double unit = std::real(axis * carrier);
    if (std::abs(unit) >= .7)
        folded.add(std::copysign(1., unit)*x - std::abs(unit)*peak);
}

void Control::Onset::accumulate(double offset) {
    const double tolerance = .005 * peak;
    rise = std::max(0., rise + offset - tolerance);
    fall = std::max(0., fall - offset - tolerance);
}

Control::Onset::Decision Control::Onset::check(IQ z, bool partial,
                                              double noise, double background) {
    const double tolerance = .005 * peak;  // half of the 1% onset step
    const double difference = std::abs(std::abs(z) - peak);
    const double margin = 4 * std::sqrt(noise);
    if (partial) return difference + margin < tolerance ? Decision::match : Decision::wait;

    // Each accumulator is positive exactly when some suffix of
    // this segment has a mean outside the onset tolerance.
    if (recheck) accumulate(std::abs(z) - peak);
    sum += std::abs(z);
    variance += noise;
    ++reports;
    const double error = sum / reports - peak;
    const double sigma = std::sqrt(variance) / reports;
    if (difference >= tolerance + margin || std::abs(error) >= tolerance + 4*sigma)
        return Decision::reject;

    // For bounded uniform noise of power P the half range is sqrt(3P).
    // Use the midpoint only with consistent support in every full report
    // after the first. A spike or long tails require a separate projection.
    const double center = folded.center();
    if (reports > 1 && bounded) {
        bounded = folded.matches(std::sqrt(3 * background), 400);
        centers += center;
    }
    // Target four sigma. After two seconds per segment allow three
    // so even a noisy second segment has time for more silent evidence.
    const double precision = bounded ? .002 * peak : tolerance / (reports < 20 ? 4 : 3);
    if (sigma > precision) {
        if (reports >= (bounded ? 20 : budget)) return Decision::reject;
        if (bounded) {
            phase += z;
            if (std::abs(phase) <= 1.e-5) return Decision::reject;
            axis = phase / std::abs(phase);
            folded = {};
        }
        return Decision::wait;
    }

    if (bounded && reports > 1) {
        const double average = centers / (reports - 1);
        // The fold attenuates a level change away from the exact crest.
        // Check the newest report separately from the accumulated evidence.
        if (std::abs(center) >= tolerance || std::abs(average) >= .0045 * peak ||
            std::abs(center - average) >= tolerance || std::abs(error) >= tolerance + 2*sigma)
            return Decision::reject;
        folded = {};
        centers = 0;
        return Decision::match;
    }

    if (std::abs(error) >= tolerance || difference >= tolerance + margin/2)
        return Decision::reject;
    if (recheck) {
        if (std::abs(first_error - error) >= tolerance) return Decision::reject;
        if (rise > 0 || fall > 0)
            return reports < budget ? Decision::wait : Decision::reject;
        return Decision::match;
    }
    if (reports == 1) return Decision::match;

    // No reliable range evidence. Require agreement with a fresh segment
    // that shares no samples with the first estimate.
    recheck = true;
    first_error = error;
    budget = 50 - reports;  // At most five seconds total.
    sum = variance = 0;
    reports = 0;
    return Decision::wait;
}

// Test the reconstructed source independently of silent history.
bool Control::Onset::accepts_fold(int updates, IQ z, double background) {
    const bool valid = folded.matches(std::sqrt(3 * background), 400);
    const double current = folded.center();
    folded = {};
    constexpr int ramp = 20;
    if (updates > ramp) {
        const IQ recent = .95 * axis + .05 * z / peak;
        if (std::abs(recent) > 1.e-5) axis = recent / std::abs(recent);
    }
    if (!valid) {
        // After the ramp, fall back to the normal tracker. Never
        // compare pairs from opposite sides of a gap in range evidence.
        continuous = 0;
        return updates > ramp;
    }
    const double pair = continuous ? (current + centers) / 2 : current;
    centers = current;
    // Compare two 200 ms means separated by one report. A continuous
    // ramp also changes over the surrounding 700 ms, a step much less so.
    auto prior = [&](int ago) { return pairs[(updates + 7 - ago) % 7]; };
    const double jump = prior(2) - prior(5);
    const double total = pair - prior(7);
    pairs[updates % 7] = pair;
    if (continuous < 9) ++continuous;
    // Keep the fixed reference through the last pair spanning the ramp.
    if (updates <= ramp + 2 && std::abs(pair) >= .005 * peak) return false;
    return continuous < 9 || std::abs(jump) < .006 * peak ||
           std::abs(jump - .5*total) < .0025 * peak;
}

bool Control::Onset::accepts_active(int updates, IQ z, double noise, double background) {
    if (observing(updates)) return accepts_fold(updates, z, background);
    if (!recheck || updates > 30) return true;
    // In unbounded noise keep the cumulative mean and test recent
    // sustained changes separately through one second past the ramp.
    if (updates == 1) sum = variance = rise = fall = 0;
    const double deviation = std::abs(z) - peak;
    accumulate(deviation);
    if (std::max(rise, fall) > .035 * peak) return false;
    sum += deviation;
    variance += noise;
    const double tolerance = .005 * peak * updates;
    const double margin = updates < 10 ? 3.5 * std::sqrt(variance) : 0.;
    return std::abs(sum) <= std::max(tolerance, margin);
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
    phase_history[head] = weak.phase.lead;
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
            const int slot = (head + capacity - back) % capacity;
            const IQ predicted = path.h * history[slot];
            const IQ carrier = std::polar(1.0, tau * carrier_hz * double(first + i) / Tracker::rate);
            weak.phase.observe(x, carrier, predicted, phase_history[slot]);
#ifdef ROOMTONE_HOST_ECHO_STUDY
            // Change only the reconstruction. Keep the actual microphone
            // input, phase-response check and error projection untouched.
            const IQ echo = study ? study->shape(predicted) : predicted;
            source -= std::real(echo * carrier);
#else
            source -= std::real(predicted * carrier);
#endif
            if (onset.observing(updates))
                onset.observe(source, carrier);
            weak.quantized.observe(x, source, carrier);
            weak.observe(source, carrier);
            error_window.add(x, carrier);
            source_energy += source * source;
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
    const double input_power = source_energy / source_window.samples();
    const double background = std::max(0., input_power - source_window.fitted_power(d));
    const int duration = error_window.samples();
    const double projection_noise = 2 * background / duration;
    source_energy = 0;
    error_window = source_window = {};
    if (!lock.confirmed()) {
        stop("lost_lock");
        return true;
    }
    if (!matches(path.hz, lock.hz) || !matches(carrier_hz, lock.hz)) {
        stop("frequency");
        return true;
    }
    if (!updates) {
        // Broadband white power can understate background near the tone.
        // Also use the variance of 10 ms amplitudes from peak confirmation.
        const double measured = tracker.onset_variance(duration);
        const double noise = measured > 2 * projection_noise ? measured : projection_noise;
        const auto decision = onset.check(d, partial, noise, background);
        if (decision == Onset::Decision::reject) stop("lost_lock");
        if (decision == Onset::Decision::wait && ramp_end && !partial)
            ramp_end += Tracker::rate / 10;
        if (decision != Onset::Decision::match) return true;
    } else if (!onset.accepts_active(
                   updates, d, std::max(projection_noise, tracker.onset_variance(duration)), background)) {
        stop("lost_lock");
        return true;
    }
    // Only the phase can follow the tone. Keep the original amplitude
    // for disappearance, mismatch and gain checks throughout this event.
    constexpr double period = 0.1;
    if (!updates) reference = last_source = d;
    loud = std::norm(e) > 1.995262315 * std::norm(reference) ? loud + 1 : 0;
    if (loud >= 2) stop("amplification");
    else if (std::abs(d) < 1e-5 || std::abs(d) < 0.25 * std::abs(reference)) stop("source_lost");
    else if (std::abs(d - last_source) > 0.45 * std::abs(reference) ||
             std::abs(std::abs(d) - std::abs(reference)) > 0.45 * std::abs(reference)) stop("mismatch");
    else if (weak.failed(e, d, background, tracker.onset_variance(Tracker::rate), std::norm(path.h))) stop("mismatch");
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
        const IQ corrected = (1 - leakage) * u
                           - ramp * adaptation * std::conj(path.h) * e / (std::norm(path.h) + regularization);
        const double rotation = weak.phase.rotation(turn, advance, ramp * advance, max_turn);
        const IQ proposal = corrected * std::polar(1., rotation);
        const double ceiling = limit * std::min(ramp, std::min(++updates, 20) / 20.0);
        // Reduce only a command that was already active. Keep that
        // exact command through the delay, without a compensating boost.
        static_assert(WeakInput::reduction * limit <= slew);
        static_assert(WeakInput::small < WeakInput::reduction);
        if (weak.remaining == WeakInput::settle) u *= 1 - weak.decrease();
        else if (!weak.remaining) {
            const IQ delta = bound(proposal, ceiling) - u;
            if (std::abs(delta) > slew) weak.phase = {};
            u += bound(delta, slew);
        }
    }
    return true;
}
}  // namespace roomtone
