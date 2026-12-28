#pragma once
#include "session.h"
#include <algorithm>

namespace hum {
constexpr unsigned settle = mic::hum_settle, segment = 250, total = settle + 3 * segment;
constexpr unsigned bins = 113, rate = audio::rate / 8, length = 2 * rate;
static_assert(total * audio::period_us == 6400000 && segment * audio::Block{}.size() == length * 8);
using Spectrum = std::array<float, bins>;
constexpr float hz(unsigned k) { return 86.f + k * 0.25f; }

// Three cascaded 8-tap moving averages before 8:1 decimation. Recompute
// short sums so old roundoff cannot accumulate during quiet intervals.
class Scan {
    float taps[3][8]{};
    float energy[3]{};
    unsigned expected{};
    bool valid = true;
    Spectrum coeff{}, prev{}, older{};
    std::array<Spectrum, 3> power{};
    unsigned index = 0;
public:
    Scan() {
        for (unsigned k = 0; k < bins; ++k)
            coeff[k] = 2.f * std::cos(6.283185307f * hz(k) / rate);
    }
    void add(unsigned block, const audio::Block& input) {
        if (!valid || block != expected || block >= total) {
            valid = false;
            return;
        }
        ++expected;
        if (block < settle) return;
        const unsigned part = (block - settle) / segment;
        for (unsigned i = 0; i < input.size(); ++i) {
            float x = input[i];
            if (!(x > -1 && x < 1)) {
                valid = false;
                return;
            }
            energy[part] += x*x;
            for (auto& stage : taps) {
                stage[i % 8] = x;
                x = 0;
                for (auto v : stage) x += v;
                x *= 0.125f;
            }
            if (i % 8 != 7) continue;
            // Periodic Hann and streaming Goertzel, no waveform buffer.
            x *= 0.5f - 0.5f * std::cos(6.283185307f * index / length);
            for (unsigned k = 0; k < bins; ++k) {
                const float next = x + coeff[k] * prev[k] - older[k];
                older[k] = prev[k];
                prev[k] = next;
            }
            if (++index == length) {
                for (unsigned k = 0; k < bins; ++k) {
                    const float a = prev[k], b = older[k];
                    power[part][k] = std::max(0.f, a*a + b*b - coeff[k]*a*b);
                }
                index = 0;
                prev.fill(0);
                older.fill(0);
            }
        }
    }
    struct Peak { float frequency, db, level_db; bool candidate; };
    struct Result {
        Peak peaks[3]{};
        unsigned hits = 0;
        bool stable = false;
    };
    Result finish() {
        Result result{};
        if (!valid || expected != total) {
            reset();
            return result;
        }
        float low = 110, high = 90;
        for (unsigned j = 0; j < 3; ++j) {
            const auto& p = power[j];
            const unsigned k = unsigned(std::max_element(p.begin(), p.end()) - p.begin());
            float background = 0, rival = 0;
            for (unsigned i = 0; i < bins; ++i) {
                if (hz(i) <= 89 || hz(i) >= 111) background += p[i];
                if (i + 4 <= k || k + 4 <= i) rival = std::max(rival, p[i]);
            }
            const float db = 10.f * std::log10((p[k]+1e-20f)/(background/26+1e-20f));
            // Sub-bin estimate from the local curvature of log power. Use the
            // outer bins to measure background even at the two band edges.
            float f = hz(k);
            float level = 10.f * std::log10(p[k]+1e-20f);
            if (k && k+1 < bins) {
                const float left = 10.f * std::log10(p[k-1]+1e-20f);
                const float right = 10.f * std::log10(p[k+1]+1e-20f);
                const float curve = 2*level-left-right;
                if (curve > 0) {
                    const float delta = std::clamp((right-left)/(2*curve), -.5f, .5f);
                    f += .25f * delta;
                    level += .25f * (right-left) * delta;
                }
            }
            f = std::round(f*100)/100;
            // A pure alias can dominate the decimated spectrum. A sine
            // of amplitude A has Hann peak power ~(A*N/4)^2, while
            // pre-decimation energy is ~4*N*A^2. Require a measurable
            // fraction of the original level, not just local contrast.
            constexpr float minimum = .0006f;
            const bool supported = p[k] > energy[j]*(length/64.f)*minimum*minimum;
            const bool hit = f >= 90 && f <= 110 && supported && db >= 10 && p[k] > 4*rival;
            result.peaks[j] = {p[k] > 0 ? f : 0.f, db, level, hit};
            if (hit) ++result.hits;
            low = std::min(low, f);
            high = std::max(high, f);
        }
        result.stable = result.hits == 3 && high-low <= 0.5f;
        reset();
        return result;
    }
private:
    void reset() {
        for (auto& stage : taps) for (auto& x : stage) x = 0;
        for (auto& e : energy) e = 0;
        prev.fill(0);
        older.fill(0);
        index = expected = 0;
        valid = true;
        // Every complete scan overwrites all three power spectra.
    }
};
}
