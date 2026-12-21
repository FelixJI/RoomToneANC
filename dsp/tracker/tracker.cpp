#include "tracker.h"
#include <algorithm>
#include <cmath>

namespace roomtone {
namespace {
constexpr double tau = 6.283185307179586;
constexpr double center = 100;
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

void Tracker::clear() {
    samples = head = count = stable = 0;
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

    // Unresolved tones can still fit one frequency near a beat maximum.
    // Compare variation between half-second means with cycle-to-cycle noise.
    bool beating = false;
    if (count >= 500) {
        const auto ratio = image_ratio(out.raw_hz - center);
        std::array<double, 10> envelope{};
        double last = 0, differences = 0, mean = 0;
        for (int i = 0; i < 500; ++i) {
            const auto z = at(count - 500 + i);
            const double amplitude = std::abs(z - ratio * std::conj(z));
            envelope[i / 50] += amplitude / 50;
            mean += amplitude / 500;
            if (i) differences += (amplitude - last) * (amplitude - last);
            last = amplitude;
        }
        double spread = 0;
        for (double a : envelope) spread += (a - mean) * (a - mean) / 10;
        beating = spread > differences / (8 * 499) + 1e-8 * mean * mean;
    }

    // Distinct local maxima plus a residual check for unresolved pairs.
    double second = 0;
    for (int j = 1; j < 160; ++j)
        if (j != k && spectrum[j] > spectrum[j-1] && spectrum[j] >= spectrum[j+1])
            second = std::max(second, spectrum[j]);
    // Require a full five seconds before assessing the inclusive band.
    if (count >= 500 && (out.hz < 95 || out.hz > 105)) out.reason = "out_of_band";
    else if (out.prominence_db < 10) out.reason = "low_prominence";
    else if (beating || second > 0.25118864 * *peak || out.confidence < 0.85) out.reason = "ambiguous";
    else if ((stable && std::abs(previous - out.hz) > 0.1) ||
             std::abs(recent / 10.0 - fitted / double(count)) > 0.45 * std::abs(fitted) / count)
        out.reason = "unstable";
    else {
        previous = out.hz;
        // First accepted estimate covers 1 s. Each subsequent one adds 100 ms.
        stable = std::min(stable + 1, 41);
        out.valid = stable == 41;
        out.reason = out.valid ? "ok" : "stabilizing";
        return;
    }
    clear();
}
}  // namespace roomtone
