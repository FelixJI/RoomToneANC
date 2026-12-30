#include "tracker.h"
#include <algorithm>
#include <cmath>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;
constexpr double center = 100;
constexpr int half_band = (band_high_hz - band_low_hz) / 2;
static_assert(center - half_band == band_low_hz && center + half_band == band_high_hz);
constexpr double jitter_floor = 0.00065;
constexpr double trend_margin = 24;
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

Tracker::Envelope::Trend Tracker::Envelope::trend() const {
    // Orthogonal, centred polynomials on 0..bins-1, bins >= 3.
    const double mid = (bins - 1) * 0.5;
    const double variance = (bins * bins - 1) / 12.0;
    const double line = first - mid * total;
    const double curve = second - 2 * mid * first + (mid * mid - variance) * total;
    const double quadratic = 15 * curve * curve / (bins * bins - 4);
    const double norm = bins * bins * variance;
    return {(line * line + quadratic) / norm, curve < 0 ? quadratic / norm : 0.};
}

bool Tracker::Envelope::moving(double jitter) const {
    // Each half-second mean contains 50 cycles.
    return trend().power > trend_margin * jitter / (50 * bins) + 1e-8 * mean() * mean();
}

// A fan tone can inflate cycle differences yet average out in half-second
// bins. Also compare the trend to the scatter on its own time scale.
bool Tracker::Envelope::steady_half_seconds(const Envelope& pairs) const {
    // At least ten disjoint bins. The fit removes a constant, line and
    // quadratic. Divide the residual sum of squares by (bins - 3), then
    // by bins as in moving(). Clamp cancellation in a nearly flat fit.
    const double level = mean() * mean();
    const Trend fit = trend();
    const double residual = std::max(0., energy / bins - level - fit.power);
    // Near a beat maximum the envelope bends down even when the slope
    // is zero. Also withhold clearance for this component alone above
    // twice the residual scale and the existing relative floor.
    const double curve_variance = residual / (bins - 3);
    const bool steady = fit.power <= trend_margin * residual / (bins - 3) + 1e-8 * level &&
                        fit.concave_power <= std::max(4 * curve_variance, 1e-8 * level);
    if (!steady) return false;

    // An equal 0.0025 Hz pair near its beat maximum bends by about
    // 56 ppm RMS in five seconds. Below the original 100 ppm floor,
    // require both 40 ppm and eight residual scales to keep a shallow
    // gain change or PCM quantization from needlessly delaying a tone.
    if (fit.concave_power > std::max(64 * curve_variance, 1.6e-9 * level)) return false;

    // A companion can alternate between bins and mask a slow downward
    // bend. Adjacent averages cancel that alternation but share a bin.
    // For independent bin errors of variance v, the residual mean square
    // after the three-term fit has expectation v*(m-3)^2/(2*m^2).
    const double m = pairs.bins;  // 9..49
    const double paired_level = pairs.mean() * pairs.mean();
    const Trend paired = pairs.trend();
    const double scatter = std::max(0., pairs.energy / m - paired_level - paired.power);
    const double variance = 2 * m * m * scatter / ((m - 3) * (m - 3));
    // Require a substantial drop in estimated variance before adding a
    // veto. Checking the slope again can delay a genuine single tone.
    if (2 * variance > residual * bins / (bins - 3)) return true;
    return paired.concave_power <= std::max(4 * variance / m, 1e-8 * paired_level);
}

bool Tracker::Envelope::flat() const {
    return bins == 6 && mean() > 0 && trend().power <= 1e-8 * mean() * mean() &&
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

// Use both halves of a nominal cycle. A short, noisy tail can affect
// only the two amplitude differences excluded by the spike guard below.
// Absolute second differences keep a smooth, off-centre tone small.
// Do not form differences across a half-window or report boundary.
void Tracker::Roughness::sample(float x, int index) {
    constexpr int half = cycle / 2;
    if (!index) sum = peak = mean = 0;
    const float dx = x - last;
    if (index % half >= 2) sum += std::abs(dx - slope);
    last = x;
    slope = dx;
    if ((index + 1) % half) return;
    const float value = sum / (half - 2);
    sum = 0;
    constexpr int halves = rate / 10 / half;
    mean += value / halves;
    if ((index + 1) % cycle) first = value;
    else peak = std::max(peak, std::min(first, value));
}

// Do not wait for a full five-second window to fill with new noise.
// Learn the unmatched/tone power ratio over the same reports used to
// qualify the peak. White noise of relative power R gives approximately
// R/cycle relative envelope jitter power. Require at least 1/16 of that
// and the clean-signal floor for the unmatched-power test.
bool Tracker::PeakCheck::changed(double unmatched, double short_jitter,
                                 const Roughness& recent, double level) {
    if (!resolved) {
        // The half-second decision clock pauses while rebuilding a
        // revoked peak. Every 100 ms still contributes to the baseline.
        ++residual_reports;
        residual += (unmatched - residual) / residual_reports;
        rough_base += (recent.mean - rough_base) / residual_reports;
        return false;
    }
    // Require both 5 ms halves to exceed the baseline and an
    // amplitude floor. This test can veto, never grant clearance.
    if (recent.peak > std::max(0.20 * level, 2 * rough_base)) return true;
    return unmatched > 2 * residual &&
           short_jitter > std::max(jitter_floor * jitter_floor, unmatched / (16 * cycle));
}

// Compare a continuous ramp with a ramp that settles before a step.
// Test only the ten new edges per report, with 1.5 s of history and
// 0.5 s after each edge. The 150 ms veto below need not wait for this.
bool Tracker::PeakCheck::has_step(const std::array<double, capacity>& amplitudes,
                                  double anchor, double jitter) {
    constexpr int bins = 20, split = 15, stride = 10;  // 100 ms bins
    constexpr int last = 500 - bins * stride;
    for (int begin = last - stride + 1; begin <= last; ++begin) {
        const int edge = begin + split * stride;
        double before = 0, after = 0;
        for (int i = 0; i < 20; ++i) {
            before += amplitudes[edge-1-i];
            after += amplitudes[edge+i];
        }
        if (std::abs(after - before) < .006 * 20 * anchor) continue;

        std::array<double, bins> y{};
        double mean = 0;
        for (int j = 0; j < bins; ++j) {
            for (int i = 0; i < stride; ++i)
                y[j] += amplitudes[begin + j*stride + i] / stride;
            mean += y[j] / bins;
        }
        for (double& value : y) value -= mean;

        // After centring, two independent levels explain this much
        // squared error. The mean of the last bins follows from the first.
        double initial = 0;
        for (int i = 0; i < split; ++i) initial += y[i] / split;
        const double levels = initial*initial*bins*split/(bins-split);
        double smooth = 0, prior = 0;
        double left = 0, right = 0, head = 0, tail = 0;
        for (int n = 1; n < bins; ++n) {
            // Summing prefixes gives the dot product with (n,...,1,0,...).
            // Its reversal models a flat lead-in followed by a ramp.
            head += y[n-1];
            tail += y[bins-n];
            left += head;
            right += tail;
            const double sum = n*(n+1)/2.;
            const double squares = sum*(2*n+1)/3.;
            const double energy = std::max(left*left, right*right);
            smooth = std::max(smooth, energy / (squares - sum*sum/bins));
            if (n < split) {
                // Let the ramp settle anywhere before the candidate step.
                const double dot = left - initial*sum;
                prior = std::max(prior, dot*dot / (squares - sum*sum/split));
            }
        }
        // Strong evidence over just 100 ms needs less corroboration
        // from the longer fit. A continuous 5% ramp in 2 s changes
        // by 0.25% in 100 ms, half the first threshold.
        const double local = std::abs(y[split] - y[split-1]);
        const double gain = levels + prior - smooth;
        const double threshold = std::max(jitter, 8.e-6 * anchor*anchor);
        if ((local > .005 * anchor && gain > threshold) ||
            (local > .0075 * anchor && gain > .75 * threshold)) return true;
    }
    return false;
}

// Keep the two 50 ms halves independent of the overlapping 300 ms differences.
static double half_report(const double* levels) {
    double total = 0;
    for (int i = 0; i < 5; ++i) total += levels[i] / 5;
    return total;
}

// A quiet two-second 0.5% ramp changes by 0.075% in 300 ms, right at the
// ordinary change threshold. Look for one contiguous run of small slopes
// followed by a level tail. A step can only tilt one disjoint report.
static bool settled_ramp(const double* levels, double anchor, double leading, double trailing,
                         double slack) {
    const double direction = std::copysign(1., trailing - leading);
    int first = -1, last = -1;
    double previous = 0;
    for (int j = 0; j < 50; ++j) {
        const double front = half_report(levels + 10*j);
        const double back = half_report(levels + 10*j + 5);
        const double step = (back - front) * direction;
        const double level = (front + back) * .5;
        const double delta = (level - previous) * direction;
        previous = level;
        if (j && (delta < -slack || delta > .00035 * anchor)) return false;
        if (step < -slack || step > .00020 * anchor) return false;
        if (step > .000075 * anchor) {
            if (first < 0) first = j;
            else if (last != j - 1) return false;
            last = j;
        } else if (last >= 0 && j > last + 1) {
            // Leave one possibly partial report between the ramp and the plateau.
            if (std::abs(front - trailing) > slack || std::abs(back - trailing) > slack)
                return false;
        }
    }
    // Require a full second of motion, or two independent slopes cut
    // off at the old edge. Always keep 200 ms apart for the final level.
    return first >= 0 && last <= 46 && last - first + 1 >= (first == 0 ? 2 : 10) &&
           std::abs(previous - trailing) <= slack / 2;
}

// Check the shape, not just the size, of a level change after confirmation.
// All samples still refer to the first confirmed peak throughout the event.
bool Tracker::PeakCheck::allows_change(const std::array<double, 10>& envelope,
                                       const std::array<double, capacity>& amplitudes,
                                       double spread, double jitter, double shift, bool needs_hold) {
    const double anchor = span.mean();
    double prior = envelope.front();
    for (double level : envelope) {
        if (std::abs(level - anchor) > .06 * anchor ||
            std::abs(level - prior) > .018 * anchor) return false;
        prior = level;
    }
    // A step can straddle a report. Compare every adjacent pair of
    // 150 ms means at 10 ms spacing. At 2.5% per second the expected
    // change is 0.375%, leaving room for noise below the 1% veto.
    constexpr int span_cycles = 15;
    double jump = 0;
    for (int i = 0; i < 500; ++i) {
        jump += amplitudes[i];
        if (i >= span_cycles) jump -= 2 * amplitudes[i-span_cycles];
        if (i >= 2*span_cycles) jump += amplitudes[i-2*span_cycles];
        if (i+1 >= 2*span_cycles && std::abs(jump) > .010 * span_cycles * anchor)
            return false;
    }

    if (has_step(amplitudes, anchor, jitter)) return false;
    const double rms_jitter = std::sqrt(jitter);
    const double change = std::max(.00075 * anchor, 1.6 * rms_jitter);
    std::array<double, 3> earlier{};
    double last_rise = 0;
    int first_up = -1, first_down = -1, last_ramp = -1;
    for (int j = 0; j < 50; ++j) {
        const double front = half_report(amplitudes.data() + 10*j);
        const double back = half_report(amplitudes.data() + 10*j + 5);
        const double level = (front + back) * .5;
        if (std::abs(level - anchor) > .06 * anchor ||
            std::abs(level - envelope[j/5]) > .018 * anchor) return false;

        // A ramp is visible within one report on a quiet background.
        // A single step can affect three overlapping 300 ms differences.
        // Once the leading edge has been visible for four reports, only
        // disjoint intervals can establish sustained motion. Evidence at
        // the old edge must pass a separate trend check below.
        const double rise = j >= 3 ? level - earlier[j%3] : 0.;
        const bool recent = j >= 46;
        const bool supported = j == 3 || recent || rise * last_rise > .5 * change * change;
        const bool local = std::abs(back - front) > std::max(.00075 * anchor, 3 * rms_jitter);
        if (local || (std::abs(rise) > change && supported)) {
            int& first = (local ? back - front : rise) > 0 ? first_up : first_down;
            if (first < 0) first = j;
            if (j - first >= 4 || recent || j < 12) last_ramp = j;
        }
        last_rise = rise;
        earlier[j%3] = level;
    }
    // The old ramp may still affect the five-second trend. Keep every
    // hard veto above and verify each NEW half-report against the same
    // plateau. Never roll the reference or extend the deadline.
    const double slack = .00004 * anchor;
    if (plateau_reports) {
        for (int i : {490, 495})
            if (std::abs(half_report(amplitudes.data() + i) - plateau) > slack)
                return false;
        --plateau_reports;
        return true;
    }
    // After a fallback, motion alone cannot excuse uninterrupted
    // change across the whole window. A three-second ramp can touch
    // seven half-second intervals, hence at most eight differences.
    if (plateau > 0) {
        const double direction = std::copysign(1., envelope.back() - envelope.front());
        bool sustained = true;
        for (int i = 1; i < 10; ++i)
            if ((envelope[i] - envelope[i-1]) * direction <= 2 * slack) sustained = false;
        if (sustained) return false;
    }
    if (std::abs(shift) >= .002 && spread < 1e-6 * anchor * anchor) return true;
    // A ramp can enter or leave the window with less than 300 ms
    // visible. Compare the edge 200 ms with a separate half second.
    double leading = 0, trailing = 0;
    for (int i = 0; i < 20; ++i) {
        leading += amplitudes[i] / 20;
        trailing += amplitudes[499-i] / 20;
    }
    const double edge_change = std::max(.00075 * anchor, rms_jitter);
    if (std::abs(trailing - envelope[8]) > edge_change) return true;
    if (last_ramp < 0 && std::abs(leading - envelope[1]) <= edge_change) {
        if (plateau > 0 || !needs_hold || rms_jitter > slack ||
            !settled_ramp(amplitudes.data(), anchor, leading, trailing, slack)) return false;
        plateau = trailing;
        plateau_reports = 50;
        return true;
    }
    if (last_ramp >= 12) return true;

    // Exclude the ramp itself, including any partially covered bin.
    // Require the remaining 3.5 to 4 seconds to have no new trend.
    Envelope tail;
    for (int j = std::max(2, last_ramp / 5 + 1); j < 10; ++j) tail.add(envelope[j]);
    return !tail.moving(.5 * jitter);
}

bool Tracker::PeakCheck::competing(const Envelope& window, const std::array<double, 10>& envelope,
                                   double jitter, double sustained, bool short_trend, PeakDeadline& deadline) {
    // A much noisier interval cannot borrow the certainty of a prior tone.
    // Keep a floor for clean signals and allow twice the measured RMS jitter.
    // A single off-band cycle may jump out and straight back. Only the
    // sustained noise check can discount one cycle. The spectrum,
    // trend, raw spread, power protection and initial checks keep all data.
    if (resolved && sustained > relative_ceiling * window.mean() * window.mean()) return true;
    if (resolved || refill) {
        // Keep a usable frequency, but discard the previous clearance.
        // Start over with a full five seconds after the last short trend.
        if (short_trend) {
            *this = {};
            refill = 50;
            return false;
        }
        if (resolved) return false;
        --refill;
        if (refill) return false;
    }
    if (reports++ % 5) return false;
    // Start with all five seconds. Append only disjoint half-seconds.
    if (!span.bins) {
        span = window;
        for (unsigned i = 1; i < envelope.size(); ++i)
            pairs.add(.5 * (envelope[i-1] + envelope[i]));
        noise = jitter * span.bins;
    } else {
        span.add(envelope.back());
        pairs.add(.5 * (previous_bin + envelope.back()));
        noise += jitter;
    }
    previous_bin = envelope.back();
    if (span.moving(noise / span.bins)) return true;
    // Near a beat maximum the relative change grows as time squared.
    // Averaging reduces jitter by sqrt(time), hence the fifth power.
    const double time = span.bins / 10.0;
    const double limit = jitter_floor * span.mean() * time * time;
    // Apply the veto before the deadline decision. A trend at 25 s
    // must not leave a latent clearance for the next 100 ms report.
    const bool enough = noise / span.bins <= limit * limit * time ||
                        (broad.levels.flat() && narrow.levels.flat());
    resolved = !short_trend && enough && span.steady_half_seconds(pairs);
    if (resolved)
        relative_ceiling = std::max(jitter_floor * jitter_floor, 4 * noise / (span.bins * span.mean() * span.mean()));
    if (resolved || span.bins < 50) return false;
    // Report only the first failed test, in the same short-circuit order.
    // Earlier rejections (including span.moving at 25 s) never get this tag.
    deadline = short_trend ? PeakDeadline::recent_trend :
               !enough ? PeakDeadline::jitter_and_crest : PeakDeadline::envelope;
    return true;
}

// The coherent fit used to place the crest sectors can predate the
// completed peak check by many seconds. Use the complete, disjoint
// half-second history for the initial level. For a strong sinusoid
// E[|A+n|]^2 is approximately A^2 plus one quadrature variance.
double Tracker::confirmed_level(double frequency) const {
    if (!peaks.span.bins) return 0;
    const double offset = frequency - center;
    const double x = tau * offset / (2 * rate);
    const double gain = x == 0 ? 1 : std::sin(cycle*x) / (cycle*std::sin(x));
    // The two frequency signs have the same numerator in the geometric
    // sum over a nominal cycle. Removing the image also scales the signal.
    const double image = std::sin(x) / std::sin(tau * (frequency + center) / (2 * rate));
    const double mean = peaks.span.mean();
    const double power = std::max(0., mean*mean - peaks.noise / peaks.span.bins);
    return std::sqrt(power) / (gain * (1 - image*image));
}

void Tracker::clear() {
    samples = head = count = stable = 0;
    peaks = {};
    sum = {};
    energy = 0;
}

bool Tracker::push(std::uint64_t first, const Block& input, Estimate& out) {
    return process(first, input, out, 0.);
}

bool Tracker::process(std::uint64_t first, const Block& input, Estimate& out, double carrier_hz) {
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
        roughness.sample(x, samples);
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
            analyze(out, carrier_hz);
            samples = 0;
            energy = 0;
            report = true;
        }
    }
    return report;
}

void Tracker::analyze(Estimate& out, double carrier_hz) {
    auto at = [&](int i) { return history[(head + capacity - count + i) % capacity]; };
    // A 100 ms sum at 100 Hz has nulls at 90 and 110 Hz. Test
    // each adjacent bin independently against the full raw energy.
    Complex mid{}, low{}, high{}, turn{1};
    const auto step_phase = std::polar(1., tau * half_band / center);
    for (int i = count - 10; i < count; ++i) {
        const Complex z = at(i);
        mid += z;
        low += z * turn;
        high += z * std::conj(turn);
        turn *= step_phase;
    }
    const double strongest = std::max({std::norm(mid), std::norm(low), std::norm(high)}) / 100.;
    if (energy < 1e-12 || strongest < 0.25 * 2 * energy / samples) {
        out.reason = energy < 1e-12 ? "silence" : "weak_tone";
        clear();
        return;
    }
    if (count < 100) return;

    // Periodic Hann. Keep five Hz on either side for out-of-band peaks.
    std::array<double, capacity> window{};
    double power = 0;
    for (int i = 0; i < count; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(tau * i / count);
        power += std::norm(at(i));
    }
    constexpr double step = 0.125;
    constexpr int middle = int((half_band + 5) / step);
    constexpr int bins = 2 * middle + 1;
    std::array<double, bins> spectrum{};
    double background = 0;
    int guards = 0;
    // Opposite frequency offsets share their cosine and differ only
    // in the sign of the sine. Baseband data are complex: keep both
    // components of each sum and score both sides independently.
    for (int k = 0; k <= middle; ++k) {
        const double offset = k * step;
        const auto rotation = std::polar(1.0, tau * offset / center);
        Complex phase{1}, cosine{}, sine{};
        for (int i = 0; i < count; ++i) {
            const auto value = at(i) * window[i];
            cosine += value * phase.real();
            sine += value * phase.imag();
            phase *= rotation;
        }
        const Complex quadrature{-sine.imag(), sine.real()};
        spectrum[middle-k] = std::norm(cosine + quadrature);
        spectrum[middle+k] = std::norm(cosine - quadrature);
        if (offset >= half_band + 2) {
            background += spectrum[middle-k] + spectrum[middle+k];
            guards += 2;
        }
    }
    const auto peak = std::max_element(spectrum.begin(), spectrum.end());
    // Group existing bins by nearest 2 Hz center. Quantize relative power
    // in ~6 dB steps without another transform or exposing complex samples.
    if (*peak > 0) {
        constexpr int first_bin = middle - int(half_band / step);
        constexpr int last_bin = middle + int(half_band / step);
        constexpr int stride = int(2 / step);
        static_assert((last_bin - first_bin) / stride + 1 == Spectrum{}.size());
        // Show only the 90..110 Hz bins, never the new guard region.
        for (int j = first_bin; j <= last_bin; j += stride) {
            auto first = spectrum.begin() + std::max(first_bin, j - stride / 2);
            auto last = spectrum.begin() + std::min(last_bin + 1, j + stride / 2);
            const double top = *std::max_element(first, last);
            auto& level = out.bands[(j - first_bin) / stride];
            level = 9;
            for (double threshold = *peak; level && top < threshold; threshold *= 0.25)
                --level;
        }
    }
    const int k = static_cast<int>(peak - spectrum.begin());
    out.prominence_db = 10 * std::log10((*peak + 1e-24) / (background / guards + 1e-24));

    // Recover the offset from the phase advance between equal halves.
    const double coarse = (k - middle) * step;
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
    PeakDeadline deadline{};
    if (count >= 500) {
        const auto ratio = image_ratio(out.raw_hz - center);
        std::array<double, 10> envelope{};
        double preceding = 0, prior_delta = 0, reversal = 0;
        // Reuse the Hann scratch space for detrending the envelope.
        auto& amplitudes = window;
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
            amplitudes[i] = amplitude;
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
        // A short trend always withholds confirmation. Before discarding
        // the frequency as well, check noise on the scale of the 50-cycle
        // means: differencing adjacent cycles can miss correlated jitter.
        // The two half-bin sums have difference variance 50*sigma^2 for
        // white noise. Use every complete bin, not only one alignment.
        const bool short_trend = trend.moving(jitter);
        bool persistent = false;
        if (short_trend) {
            double delta = 0, noise = 0;
            for (int i = 0; i < 500; ++i) {
                delta += amplitudes[i];
                if (i >= 25) delta -= 2 * amplitudes[i-25];
                if (i >= 50) delta += amplitudes[i-50];
                if (i >= 49) noise += delta * delta;
            }
            persistent = trend.moving(noise / (50 * 451));
        }
        // Only a controller already driving a confirmed tone may hold.
        const bool varying = spread > differences / (8 * 499) + 1e-8 * mean * mean;
        const bool hold = carrier_hz > 0 && peaks.resolved && out.confidence >= .97 &&
                          peaks.allows_change(envelope, amplitudes, spread, jitter,
                                              out.hz - carrier_hz, short_trend || varying);
        // On a provisional plateau a fresh departure revokes clearance
        // even if the long window has already dropped the old ramp.
        beating = (peaks.plateau_reports && !hold) ||
                  peaks.changed(unmatched, short_jitter, roughness, mean) ||
                  (!hold && (varying || persistent)) ||
                  peaks.competing(trend, envelope, jitter, (differences - reversal) / (2 * 499),
                                  short_trend && !hold, deadline);
    }

    // Distinct local maxima plus a residual check for unresolved pairs.
    double second = 0;
    for (int j = 1; j < bins - 1; ++j)
        if (j != k && spectrum[j] > spectrum[j-1] && spectrum[j] >= spectrum[j+1])
            second = std::max(second, spectrum[j]);
    // Require a full five seconds before assessing the inclusive band.
    if (count >= 500 && !in_band(out.hz)) out.reason = "out_of_band";
    else if (out.prominence_db < 10) out.reason = "low_prominence";
    else if ((beating && !falling) || second > 0.25118864 * *peak || out.confidence < 0.85) {
        out.reason = "ambiguous";
        out.peak_deadline = deadline;
    } else if (falling || beating || (stable && std::abs(previous - out.hz) > 0.1) ||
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
