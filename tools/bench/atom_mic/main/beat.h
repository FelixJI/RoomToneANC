#pragma once
#include "spectrum.h"

namespace hum {
struct Beat {
    unsigned low100{}, high100{}, period100{};
    bool uncertain{};
    bool detected() const { return period100 != 0; }
};

// Two steady tones produce a sinusoid in short-window power at their
// difference frequency. Require both a resolved pair AND this variation.
// Neither observation identifies the source of either tone.
class BeatScan {
    using Band = Spectrum<10>;
    Band band;
    static constexpr unsigned seconds = 6, per_second = 10, size = seconds * per_second;
    static constexpr unsigned block = rate / per_second;
    static_assert(rate == 2000 && block == 200);
    const float coeff = 2.f * std::cos(tau * 100 / rate);
    float prev{}, older{};
    std::array<float, size> envelope{};

    struct Fit {
        float rate{}, mean{}, x{}, y{}, explained{};
        float amplitude2() const { return x*x + y*y; }
    };

    // Fit DC + x*cos + y*sin. Center both regressors because neither
    // the whole record nor the edge intervals need span complete cycles.
    Fit fit(float f, unsigned start, unsigned count) const {
        float sx = 0, sy = 0, sz = 0, xx = 0, yy = 0, xy = 0, xz = 0, yz = 0, zz = 0;
        for (unsigned i = start; i < start + count; ++i) {
            const float phase = tau * f * i / per_second;
            const float x = std::cos(phase), y = std::sin(phase), z = envelope[i];
            sx += x; sy += y; sz += z;
            xx += x*x; yy += y*y; xy += x*y; xz += x*z; yz += y*z; zz += z*z;
        }
        xx -= sx*sx/count; yy -= sy*sy/count; xy -= sx*sy/count;
        xz -= sx*sz/count; yz -= sy*sz/count; zz -= sz*sz/count;
        const float det = xx*yy - xy*xy;
        if (!(zz > 0 && det > 0)) return {};
        const float x = (xz*yy - yz*xy) / det;
        const float y = (yz*xx - xz*xy) / det;
        return {f, (sz - x*sx - y*sy) / count, x, y, (x*xz + y*yz) / zz};
    }

    unsigned period(float separation) const {
        Fit best{};
        for (int offset = -7; offset <= 7; ++offset) {
            const auto trial = fit(separation + .01f * offset, 0, size);
            if (trial.explained > best.explained) best = trial;
        }
        const float level = best.amplitude2();
        if (!(best.explained >= .70f && best.rate >= .37f &&
              std::abs(best.rate - separation) <= .055f && best.mean > 0 &&
              level >= .16f * best.mean * best.mean)) return 0;

        // A single switch, fade or short overlap may fit in aggregate.
        // Bound error per second and require consistent amplitude and
        // phase in the first and last 1.6 s, with a common time origin.
        for (unsigned start = 0; start < size; start += per_second) {
            float error = 0;
            for (unsigned i = start; i < start + per_second; ++i) {
                const float phase = tau * best.rate * i / per_second;
                const float residual = best.mean + best.x*std::cos(phase) +
                                       best.y*std::sin(phase) - envelope[i];
                error += residual * residual;
            }
            if (error > .30f * per_second * level) return 0;
        }
        constexpr unsigned edge = 16;
        for (unsigned start : {0u, size - edge}) {
            const auto local = fit(best.rate, start, edge);
            const float dx = local.x - best.x, dy = local.y - best.y;
            if (local.amplitude2() < .64f * level || dx*dx + dy*dy > .0625f * level)
                return 0;
        }
        return unsigned(std::lround(100.f / best.rate));
    }

    // Ordinary sinusoidal AM has a second sideband opposite the first.
    // Check it even below the threshold used to count prominent peaks.
    static bool mirrored(const Band::Powers& p, Band::Peak a, Band::Peak b) {
        const float mirror = 2*a.frequency - b.frequency;
        const unsigned center = unsigned(std::lround((mirror - Band::hz(0)) * 10));
        // Both peaks are in 90..110 and at most 2.1 Hz apart.
        for (unsigned i = center-1; i <= center+1; ++i)
            if (p[i] >= p[i-1] && p[i] >= p[i+1] && Band::db(p[i]) > b.level - 10)
                return true;
        return false;
    }

    // A dip and recovery may be visible even when two lines merge.
    // Require both directions (~1 dB each) and a ~6 dB range across
    // half-second means. A monotone level change is still comparable.
    bool varies() const {
        float low = 0, high = 0;
        bool rise = false, fall = false;
        constexpr unsigned half = per_second / 2;
        for (unsigned start = 0; start < size; start += half) {
            float sum = 0;
            for (unsigned i = start; i < start+half; ++i) sum += envelope[i];
            low = start ? std::min(low, sum) : sum;
            high = std::max(high, sum);
            if (sum > 1.25f*low) rise = true;
            if (1.25f*sum < high) fall = true;
        }
        return high > 4*low && rise && fall;
    }
public:
    static constexpr unsigned length = seconds * rate;
    void add(float x, unsigned index) {
        band.add(x * hann(index, length));
        // A 100 ms Hann projection at 100 Hz covers the target band
        // while attenuating the fan fundamental and higher harmonics.
        const unsigned j = index % block;
        const float next = x * hann(j, block) + coeff * prev - older;
        older = prev;
        prev = next;
        if (j+1 == block) {
            envelope[index / block] = power(prev, older, coeff);
            prev = older = 0;
        }
    }
    void reset() {
        band.reset();
        prev = older = 0;
        // Only a complete scan reaches finish(), overwriting all 60 powers.
    }
    Beat finish(float energy, bool repeated) {
        const auto& p = band.finish();
        const unsigned k = unsigned(std::max_element(p.begin(), p.end()) - p.begin());
        const float background = Band::background(p), floor = alias_floor(energy, length);
        constexpr Beat uncertain{0, 0, 0, true};
        const Beat fallback = repeated && varies() ? uncertain : Beat{};
        if (!k || k+1 == Band::bins || p[k] < 10*background || p[k] <= floor)
            return fallback;
        const auto first = Band::peak(p, k);
        const auto in_band = [](float f) {
            const auto rounded = std::lround(100*f);
            return rounded >= 9000 && rounded <= 11000;
        };
        if (!in_band(first.frequency)) return fallback;
        Band::Peak second{};
        for (unsigned i = 1; i+1 < Band::bins; ++i) {
            if (i == k || p[i] <= p[i-1] || p[i] < p[i+1] ||
                p[i] < 2*background || p[i] <= floor) continue;
            const auto candidate = Band::peak(p, i);
            const float contrast = first.level - candidate.level;
            if (contrast > 12) continue;
            if (second.frequency || !in_band(candidate.frequency) ||
                contrast > 6 || p[i] < 10*background) return uncertain;
            second = candidate;
        }
        if (!second.frequency) return fallback;
        const float gap = std::abs(first.frequency - second.frequency);
        if (gap < .365f || gap > 2.1f || mirrored(p, first, second)) return uncertain;
        const auto peak = *std::max_element(envelope.begin(), envelope.end());
        if (!(peak > 0)) return uncertain;
        for (float& value : envelope) value /= peak;
        const unsigned duration = period(gap);
        if (!duration) return uncertain;
        const unsigned a = unsigned(std::lround(100*first.frequency));
        const unsigned b = unsigned(std::lround(100*second.frequency));
        return {std::min(a,b), std::max(a,b), duration, false};
    }
};
}
