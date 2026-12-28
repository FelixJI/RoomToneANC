#pragma once
#include "session.h"
#include "beat.h"
#include "companions.h"

namespace hum {
constexpr unsigned settle = mic::hum_settle, segment = 250, total = settle + 3 * segment;
constexpr unsigned length = 2 * rate;
static_assert(BeatScan::length == 3 * length);
static_assert(total * audio::period_us == 6400000 && segment * audio::Block{}.size() == length * 8);

// The first 2 s locate the main line. Cover +/-2 Hz around a multiple
// of its nearest bin, then check against each later window's own peak.
// A 0.5 Hz main drift plus half a bin moves 2x by at most 1.25 Hz.
class CompanionBand {
    using Local = Spectrum<4, 4>;
    Local band;
    float first{};
    std::array<Local::Powers, 2> spectra{};
    std::array<Local::Line, 2> lines{};
public:
    void aim(float center) {
        first = center - 2;
        band.tune(first);
    }
    void add(float value) { band.add(value); }
    void save(unsigned part) {
        spectra[part-1] = band.finish(&lines[part-1]);
        band.reset();
    }
    bool matches(unsigned part, float target, float main_power, float floor) const {
        const auto& p = spectra[part-1];
        const unsigned k = lines[part-1].bin;
        // In 16-bit replay, half a step of error per sample can project
        // up to one step of sine amplitude after Hann normalization.
        constexpr float step = length / (4.f * 32768);
        if (p[k] <= step*step || main_power <= step*step) return false;
        if (k < 2 || k+2 >= p.size() || p[k] <= floor || p[k] < .01f*main_power) return false;
        // At +/-0.5 Hz the geometric mean of a single Hann line's
        // flanking powers is at most 1/4 of its peak on this grid.
        // Broad crests can hide two lines on either side of the target.
        constexpr float width = 0.34f;
        if (p[k-2]*p[k+2] > width*width*p[k]*p[k]) return false;
        for (unsigned i = 0; i < p.size(); ++i)
            if ((i+4 <= k || k+4 <= i) && p[k] < 10*p[i]) return false;
        return std::abs(Local::peak(p, k, first).frequency - target) <= .10f;
    }
    bool continuous(float cycles) const {
        // A pair of unresolved sidebands can switch sign between windows.
        // Require less than a quarter turn of unexplained phase change.
        const float advance = lines[1].center_phase(first, length) - lines[0].center_phase(first, length);
        return std::cos(advance - tau*cycles) > 0;
    }
};

// Three cascaded 8-tap moving averages before 8:1 decimation. Recompute
// short sums so old roundoff cannot accumulate during quiet intervals.
class Scan {
    float taps[3][8]{};
    float energy[3]{};
    unsigned expected{};
    bool valid = true;
    using Short = Spectrum<4>;
    Short band;
    BeatScan beat;
    CompanionBand half, twice;
    bool focused{};
    std::array<Short::Powers, 3> spectra{};
    unsigned index = 0;
public:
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
            beat.add(x, part*length + index);
            const float sample = x * hann(index, length);
            band.add(sample);
            if (focused) {
                half.add(sample);
                twice.add(sample);
            }
            if (++index == length) {
                spectra[part] = band.finish();
                if (!part) {
                    const auto& p = spectra[0];
                    const auto peak = std::max_element(p.begin(), p.end());
                    const float anchor = Short::hz(unsigned(peak - p.begin()));
                    focused = anchor >= 90 && anchor <= 110 && *peak > alias_floor(energy[0], length);
                    if (focused) {
                        half.aim(.5f*anchor);
                        twice.aim(2*anchor);
                    }
                } else if (focused) {
                    half.save(part);
                    twice.save(part);
                }
                index = 0;
                band.reset();
            }
        }
    }
    struct Peak { float frequency, db, level_db; bool candidate; };
    struct Result {
        Peak peaks[3]{};
        unsigned hits = 0;
        bool stable = false;
        Beat beat{};
        Companions companions{};
        int delta10() const { return int(std::lround((peaks[2].level_db - peaks[0].level_db)*10)); }
    };
    Result finish() {
        Result result{};
        if (!valid || expected != total) {
            reset();
            return result;
        }
        float low = 110, high = 90;
        Companions found{focused, focused};
        for (unsigned j = 0; j < 3; ++j) {
            const auto& p = spectra[j];
            const unsigned k = unsigned(std::max_element(p.begin(), p.end()) - p.begin());
            float rival = 0;
            for (unsigned i = 0; i < Short::bins; ++i)
                if (i + 4 <= k || k + 4 <= i) rival = std::max(rival, p[i]);
            const float db = 10.f * std::log10((p[k]+1e-20f)/(Short::background(p)+1e-20f));
            const auto peak = Short::peak(p, k);
            const float f = std::round(peak.frequency*100)/100;
            const bool supported = p[k] > alias_floor(energy[j], length);
            const bool hit = f >= 90 && f <= 110 && supported && db >= 10 && p[k] > 4*rival;
            result.peaks[j] = {p[k] > 0 ? f : 0.f, db, peak.level, hit};
            if (hit) ++result.hits;
            if (j && hit) {
                found.half = found.half && half.matches(j, .5f*f, p[k], alias_floor(energy[j], length));
                // The 8:1 decimator leaks more near 220 Hz than at 100 Hz.
                found.twice = found.twice && twice.matches(j, 2*f, p[k], alias_floor(energy[j], length, .004f));
            }
            low = std::min(low, f);
            high = std::max(high, f);
        }
        result.stable = result.hits == 3 && high-low <= 0.5f;
        result.beat = beat.finish(energy[0]+energy[1]+energy[2], result.stable);
        if (result.beat.detected() || result.beat.uncertain) result.stable = false;
        if (result.stable) {
            // Trapezoidal estimate over the two seconds between centers.
            const float cycles = result.peaks[1].frequency + result.peaks[2].frequency;
            result.companions.half = found.half && half.continuous(.5f*cycles);
            result.companions.twice = found.twice && twice.continuous(2*cycles);
        }
        reset();
        return result;
    }
private:
    void reset() {
        for (auto& stage : taps) for (auto& x : stage) x = 0;
        for (auto& e : energy) e = 0;
        band.reset();
        beat.reset();
        focused = false; // aim() clears partial companion windows on the next scan.
        index = expected = 0;
        valid = true;
        // Every complete scan overwrites all three power spectra.
    }
};
}
