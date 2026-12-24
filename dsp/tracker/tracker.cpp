#include "tracker.h"
#include <algorithm>
#include <cmath>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;
constexpr double center = 100;
constexpr double jitter_floor = 0.00065;
using Complex = std::complex<double>;

// A real sinusoid contributes both frequency signs to each 10 ms sum.
// Remove the predicted negative-frequency image before measuring amplitude.
Complex image_ratio(double offset) {
    Complex positive{}, negative{};
    for (int i = 0; i < Tracker::rate / 100; ++i) {
        positive += std::polar(1.0, tau * offset * i / Tracker::rate);
        negative += std::polar(1.0, -tau * (2 * center + offset) * i / Tracker::rate);
    }
    return negative / std::conj(positive);
}
}

// Project disjoint, equally spaced amplitude observations onto a line
// and a quadratic. No extra sample history is needed.
void Tracker::Envelope::add(double value) {
    total += value;
    first += bins * value;
    second += bins * bins * value;
    energy += value * value;
    ++bins;
}

double Tracker::Envelope::trend_power() const {
    // Orthogonal, centred polynomials on 0..bins-1, bins >= 3.
    const double mid = (bins - 1) * 0.5;
    const double variance = (bins * bins - 1) / 12.0;
    const double line = first - mid * total;
    const double curve = second - 2 * mid * first + (mid * mid - variance) * total;
    return (line * line + 15 * curve * curve / (bins * bins - 4)) / (bins * bins * variance);
}

bool Tracker::Envelope::moving(double jitter) const {
    // Each half-second mean contains 50 cycles.
    return trend_power() > 24 * jitter / (50 * bins) + 1e-8 * mean() * mean();
}

bool Tracker::Envelope::flat() const {
    return bins == 6 && mean() > 0 && trend_power() <= 1e-8 * mean() * mean() &&
           energy / bins <= (1 + 1e-7) * mean() * mean();
}

void Tracker::Crest::sample(double residual) {
    if (!points || residual < low) low = residual;
    if (!points || residual > high) high = residual;
    ++points;
}

void Tracker::Crest::finish() {
    if (points) levels.add((high + low) * 0.5);
    points = 0;
}

void Tracker::PeakCheck::sample(double x) {
    if (resolved || ticks >= 60 || !amplitude) return;
    // Fold both polarities. Remove predicted variation within each sector
    // and reference the residual to its midpoint amplitude.
    const double level = std::abs(prediction.real());
    const double error = std::copysign(1., prediction.real()) * x - level;
    if (level > 0.90 * amplitude) broad.sample(error + 0.95 * amplitude);
    if (level > 0.985 * amplitude) narrow.sample(error + 0.9925 * amplitude);
    prediction *= rotation;
}

void Tracker::PeakCheck::update(Phasor fit, int cycles, double offset, double correction) {
    if (resolved || ticks >= 60) return;
    if (amplitude && ++ticks % 10 == 0) {
        broad.finish();
        narrow.finish();
    }
    // The demodulated sample is centred at 79.5/160 of a cycle. Compensate
    // the rectangular average and advance the fitted phase to the next sample.
    const double f = offset + correction;
    const double gain = f == 0 ? 1 : std::sin(tau * f / (2 * center)) /
                                      (cycle * std::sin(tau * f / (2 * rate)));
    amplitude = std::abs(fit) / (cycles * gain);
    rotation = std::polar(1., tau * (center + f) / rate);
    const double advance = f * (cycles - (cycle - 1) * 0.5 / cycle) - correction * (cycles - 1) * 0.5;
    prediction = std::polar(amplitude, std::arg(fit) + tau * advance / center);
}

// Do not wait for a full five-second window to fill with new noise.
// Learn the unmatched/tone power ratio over the same reports used to
// qualify the peak. White noise of relative power R gives approximately
// R/cycle relative envelope jitter power. Require at least 1/16 of that
// and the clean-signal floor so a new off-band line alone is insufficient.
bool Tracker::PeakCheck::changed(double unmatched, double short_jitter) {
    if (!resolved) {
        residual += (unmatched - residual) / (reports + 1);
        return false;
    }
    return unmatched > 2 * residual &&
           short_jitter > std::max(jitter_floor * jitter_floor, unmatched / (16 * cycle));
}

bool Tracker::PeakCheck::competing(const Envelope& window, double newest, double jitter, double sustained) {
    if (window.moving(jitter)) return true;
    // A much noisier interval cannot borrow the certainty of a prior tone.
    // Keep a floor for clean signals and allow twice the measured RMS jitter.
    // A single off-band cycle may jump out and straight back. Only the
    // sustained noise check can discount one cycle. The spectrum,
    // trend, raw spread, power protection and initial checks keep all data.
    if (resolved)
        return sustained > relative_ceiling * window.mean() * window.mean();
    if (reports++ % 5) return false;
    // Start with all five seconds. Append only disjoint half-seconds.
    if (!span.bins) {
        span = window;
        noise = jitter * span.bins;
    } else {
        span.add(newest);
        noise += jitter;
    }
    if (span.moving(noise / span.bins)) return true;
    // Near a beat maximum the relative change grows as time squared.
    // Averaging reduces jitter by sqrt(time), hence the fifth power.
    const double time = span.bins / 10.0;
    const double limit = jitter_floor * span.mean() * time * time;
    resolved = noise / span.bins <= limit * limit * time ||
               (broad.levels.flat() && narrow.levels.flat());
    if (resolved)
        relative_ceiling = std::max(jitter_floor * jitter_floor, 4 * noise / (span.bins * span.mean() * span.mean()));
    return !resolved && span.bins >= 50;  // At 25 s, reject without granting a lock.
}

void Tracker::clear() {
    samples = head = count = stable = 0;
    peaks = {};
    sum = {};
    energy = 0;
}

bool Tracker::push(std::uint64_t first, const Block& input, Estimate& out) {
    bool report = first != next;
    next = first + input.size();
    if (report) {
        clear();
        out = Estimate{first};
        out.reason = "gap";
    }
    for (float x : input) {
        if (!std::isfinite(x) || std::abs(x) >= 1) {
            clear();
            out = Estimate{next};
            out.reason = "invalid_sample";
            return true;
        }
    }

    // One complex baseband sample per nominal cycle. Raw power below
    // guards against energy outside the demodulator passband.
    for (float x : input) {
        peaks.sample(x);
        sum += double(x) * std::polar(1.0, -tau * (samples % cycle) / cycle);
        energy += double(x) * x;
        ++samples;
        ++first;
        if (samples % cycle) continue;
        history[head] = sum * (2.0 / cycle);
        head = (head + 1) % capacity;
        count = std::min(count + 1, capacity);
        sum = {};
        if (samples == rate / 10) {
            out = Estimate{first};
            analyze(out);
            samples = 0;
            energy = 0;
            report = true;
        }
    }
    return report;
}

void Tracker::analyze(Estimate& out) {
    auto at = [&](int i) { return history[(head + capacity - count + i) % capacity]; };
    Complex short_sum{};
    for (int i = count - 10; i < count; ++i) short_sum += at(i);
    if (energy < 1e-12 || std::norm(short_sum / 10.0) < 0.25 * 2 * energy / samples) {
        out.reason = energy < 1e-12 ? "silence" : "weak_tone";
        clear();
        return;
    }
    if (count < 100) return;

    // Periodic Hann, 90..110 Hz including both guard bands.
    std::array<double, capacity> window{};
    double power = 0;
    for (int i = 0; i < count; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(tau * i / count);
        power += std::norm(at(i));
    }
    constexpr double step = 0.125;
    std::array<double, 161> spectrum{};
    double background = 0;
    int guards = 0;
    for (int k = 0; k <= 160; ++k) {
        const double offset = (k - 80) * step;
        const auto rotation = std::polar(1.0, -tau * offset / center);
        Complex phase{1}, bin{};
        for (int i = 0; i < count; ++i) {
            bin += at(i) * phase * window[i];
            phase *= rotation;
        }
        spectrum[k] = std::norm(bin);
        if (std::abs(offset) >= 7) {
            background += spectrum[k];
            ++guards;
        }
    }
    const auto peak = std::max_element(spectrum.begin(), spectrum.end());
    // Group existing bins by nearest 2 Hz center. Quantize relative power
    // in ~6 dB steps without another transform or exposing complex samples.
    if (*peak > 0) {
        for (int j = 0; j <= 160; j += 16) {
            auto first = spectrum.begin() + std::max(0, j - 8);
            auto last = spectrum.begin() + std::min(161, j + 8);
            const double top = *std::max_element(first, last);
            auto& level = out.bands[j / 16];
            level = 9;
            for (double threshold = *peak; level && top < threshold; threshold *= 0.25)
                --level;
        }
    }
    const int k = static_cast<int>(peak - spectrum.begin());
    out.prominence_db = 10 * std::log10((*peak + 1e-24) / (background / guards + 1e-24));

    // Recover the offset from the phase advance between equal halves.
    const double coarse = (k - 80) * step;
    Complex left{}, right{}, phase{1};
    const auto rotation = std::polar(1.0, -tau * coarse / center);
    for (int i = 0; i < count; ++i) {
        (i < count / 2 ? left : right) += at(i) * phase;
        phase *= rotation;
    }
    const double offset = coarse + std::arg(right * std::conj(left)) * 2 * center / (tau * count);
    Complex fitted{}, recent{};
    Complex slope{};
    for (int i = 0; i < count; ++i) {
        const auto value = at(i) * std::polar(1.0, -tau * offset * i / center);
        fitted += value;
        slope += value * (i - (count - 1) * 0.5);
        if (i >= count - 10) recent += value;
    }
    out.confidence = std::min(1.0, std::norm(fitted) / (power * count));
    // Least-squares phase slope about the window midpoint. Near the
    // fitted carrier, the imaginary residual is linear in frequency error.
    const double variance = (count * count - 1) / 12.0;
    const double correction = out.confidence >= 0.85
        ? std::imag(slope / fitted) * center / (tau * variance) : 0;
    out.raw_hz = center + offset + correction;
    out.hz = std::round(out.raw_hz * 1000) / 1000;

    peaks.update(fitted, count, offset, correction);
    // Unresolved tones can still fit one frequency near a beat maximum.
    // Compare variation between half-second means with cycle-to-cycle noise.
    bool beating = false, falling = false;
    if (count >= 500) {
        const auto ratio = image_ratio(out.raw_hz - center);
        std::array<double, 10> envelope{};
        double preceding = 0, prior_delta = 0, reversal = 0;
        double fast = 0, spike = 0, fundamental = 0;
        double last = 0, differences = 0, mean = 0;
        for (int i = 0; i < 500; ++i) {
            const auto z = at(count - 500 + i);
            const double amplitude = std::abs(z - ratio * std::conj(z));
            // The worker needs at most three 8 ms blocks to detect a
            // vanished source. Keep the earlier 70 ms of this report apart.
            if (i >= 490) {
                fundamental += std::norm(z) / 10;
                if (i < 497) preceding += amplitude / 7;
            }
            envelope[i / 50] += amplitude / 50;
            mean += amplitude / 500;
            if (i) {
                const double delta = amplitude - last;
                differences += delta * delta;
                if (i >= 491) {
                    fast += delta * delta;
                    spike = std::max(spike, delta * delta + (i > 491 ? prior_delta * prior_delta : 0));
                }
                // Replacing a,b by their sum removes -2ab of energy.
                reversal = std::max(reversal, -2 * prior_delta * delta);
                // At either edge only one side of the jump is visible.
                // A terminal source drop still invalidates the estimate below.
                if (i == 1 || i == 499) reversal = std::max(reversal, delta * delta);
                prior_delta = delta;
            }
            last = amplitude;
        }
        double spread = 0;
        for (double a : envelope) spread += (a - mean) * (a - mean) / 10;
        const double jitter = differences / (2 * 499);
        Envelope trend;
        for (double value : envelope) trend.add(value);
        // A sharp terminal drop also spoils a flat envelope. Reject it
        // as instability, never as a lock. The worker independently requires
        // missing external power before it can try a silent withdrawal.
        falling = peaks.resolved && preceding > 0.9 * mean && preceding < 1.1 * mean &&
                  last * last < 0.5 * mean * mean;
        // The short power gate above guarantees a nonzero fundamental.
        // Omit the strongest adjacent pair only from this 100 ms check.
        // A single contaminated cycle affects two of the nine differences.
        const double unmatched = std::max(0., 2 * energy / (samples * fundamental) - 1);
        const double short_jitter = (fast - spike) / (2 * 7 * mean * mean);
        beating = peaks.changed(unmatched, short_jitter) ||
                  spread > differences / (8 * 499) + 1e-8 * mean * mean ||
                  peaks.competing(trend, envelope.back(), jitter, (differences - reversal) / (2 * 499));
    }

    // Distinct local maxima plus a residual check for unresolved pairs.
    double second = 0;
    for (int j = 1; j < 160; ++j)
        if (j != k && spectrum[j] > spectrum[j-1] && spectrum[j] >= spectrum[j+1])
            second = std::max(second, spectrum[j]);
    // Require a full five seconds before assessing the inclusive band.
    if (count >= 500 && (out.hz < 95 || out.hz > 105)) out.reason = "out_of_band";
    else if (out.prominence_db < 10) out.reason = "low_prominence";
    else if ((beating && !falling) || second > 0.25118864 * *peak || out.confidence < 0.85) out.reason = "ambiguous";
    else if (falling || beating || (stable && std::abs(previous - out.hz) > 0.1) ||
             std::abs(recent / 10.0 - fitted / double(count)) > 0.45 * std::abs(fitted) / count)
        out.reason = "unstable";
    else {
        previous = out.hz;
        // First accepted estimate covers 1 s. Each subsequent one adds 100 ms.
        stable = std::min(stable + 1, 41);
        out.valid = stable == 41;
        out.peak_pending = out.valid && !peaks.resolved;
        out.reason = out.valid ? "ok" : "stabilizing";
        return;
    }
    clear();
}
}  // namespace roomtone
