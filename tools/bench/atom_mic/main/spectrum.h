#pragma once
#include "duplex.h"
#include <algorithm>
#include <cmath>

namespace hum {
constexpr unsigned rate = audio::rate / 8;
constexpr float tau = 6.283185307f;

inline float hann(unsigned i, unsigned n) {
    return .5f - .5f * std::cos(tau * i / n);
}

inline float power(float a, float b, float coeff) {
    return std::max(0.f, a*a + b*b - coeff*a*b);
}

// A sine of amplitude A has Hann peak power ~(A*N/4)^2, while its
// pre-decimation energy is ~4*N*A^2. A pure alias may look prominent
// locally but carries very little of this energy.
inline float alias_floor(float energy, unsigned length, float minimum = .0006f) {
    return energy * (length / 64.f) * minimum * minimum;
}

// Streaming Goertzel bank shared by the 2 s and 6 s observations.
template<unsigned steps_per_hz, unsigned span = 28>
class Spectrum {
public:
    static constexpr unsigned bins = span * steps_per_hz + 1;
    using Powers = std::array<float, bins>;
    struct Peak { float frequency, level; };
    static constexpr float hz(unsigned k, float first = 86.f) { return first + float(k) / steps_per_hz; }

    Spectrum() { tune(86.f); }
    void tune(float first) {
        reset();
        for (unsigned k = 0; k < bins; ++k)
            coeff[k] = 2.f * std::cos(tau * hz(k, first) / rate);
    }
    void add(float value) {
        for (unsigned k = 0; k < bins; ++k) {
            const float next = value + coeff[k] * prev[k] - older[k];
            older[k] = prev[k];
            prev[k] = next;
        }
    }
    // Keep just the strongest bin's Goertzel state for an optional
    // phase comparison after the microphone has stopped.
    struct Line {
        unsigned bin;
        float last, before;
        float center_phase(float first, unsigned length) const {
            const float w = tau * hz(bin, first) / rate;
            // The terminal phasor refers to sample length-1. The periodic
            // Hann window is centered at length/2.
            return std::atan2(before*std::sin(w), last-before*std::cos(w)) - w*(length/2-1);
        }
    };
    // Reuse the state array. Consume or copy the result before reset().
    const Powers& finish(Line* line = nullptr) {
        float highest = -1;
        for (unsigned k = 0; k < bins; ++k) {
            const float level = power(prev[k], older[k], coeff[k]);
            if (line && level > highest) {
                *line = {k, prev[k], older[k]};
                highest = level;
            }
            prev[k] = level;
        }
        return prev;
    }
    void reset() {
        prev.fill(0);
        older.fill(0);
    }
    static float background(const Powers& p) {
        static_assert(span == 28);
        float sum = 0;
        for (unsigned i = 0; i < bins; ++i)
            if (hz(i) <= 89 || hz(i) >= 111) sum += p[i];
        return sum / (2 * (3 * steps_per_hz + 1));
    }
    static float db(float p) { return 10.f * std::log10(p + 1e-20f); }

    // Quadratic interpolation of log power at the local maximum.
    static Peak peak(const Powers& p, unsigned k, float first = 86.f) {
        Peak result{hz(k, first), db(p[k])};
        if (k && k+1 < bins) {
            const float left = db(p[k-1]), right = db(p[k+1]);
            const float curve = 2*result.level - left - right;
            if (curve > 0) {
                const float delta = std::clamp((right-left)/(2*curve), -.5f, .5f);
                result.frequency += delta / steps_per_hz;
                result.level += .25f * (right-left) * delta;
            }
        }
        return result;
    }
private:
    Powers coeff{}, prev{}, older{};
};
}
