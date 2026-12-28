#pragma once
#include "session.h"
#include "beat.h"

namespace hum {
constexpr unsigned settle = mic::hum_settle, segment = 250, total = settle + 3 * segment;
constexpr unsigned length = 2 * rate;
static_assert(BeatScan::length == 3 * length);
static_assert(total * audio::period_us == 6400000 && segment * audio::Block{}.size() == length * 8);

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
            band.add(x * hann(index, length));
            if (++index == length) {
                spectra[part] = band.finish();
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
    };
    Result finish() {
        Result result{};
        if (!valid || expected != total) {
            reset();
            return result;
        }
        float low = 110, high = 90;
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
            low = std::min(low, f);
            high = std::max(high, f);
        }
        result.stable = result.hits == 3 && high-low <= 0.5f;
        result.beat = beat.finish(energy[0]+energy[1]+energy[2], result.stable);
        if (result.beat.detected() || result.beat.uncertain) result.stable = false;
        reset();
        return result;
    }
private:
    void reset() {
        for (auto& stage : taps) for (auto& x : stage) x = 0;
        for (auto& e : energy) e = 0;
        band.reset();
        beat.reset();
        index = expected = 0;
        valid = true;
        // Every complete scan overwrites all three power spectra.
    }
};
}
