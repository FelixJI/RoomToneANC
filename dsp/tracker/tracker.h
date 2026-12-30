#pragma once
#include "band.h"
#include "mixer.h"
#include <array>
#include <complex>
#include <cstdint>

namespace roomtone {
using Spectrum = std::array<std::uint8_t, 11>; // 90..110 Hz, all zero if unavailable
// Diagnostic only. A regular ambiguous report can occur at the same time.
enum class PeakDeadline : std::uint8_t { none, recent_trend, jitter_and_crest, envelope };

struct Estimate {
    std::uint64_t end_sample;  // exclusive
    double hz = 0;
    double raw_hz = 0;
    double prominence_db = 0;
    double confidence = 0;
    bool valid = false;
    const char* reason = "warmup";
    Spectrum bands{};
    bool peak_pending{};  // Frequency observed, single-tone evidence still incomplete.
    PeakDeadline peak_deadline{};

    bool confirmed() const { return valid && !peak_pending; }
};

class Tracker {
public:
    static constexpr int rate = 16000;
    using Block = std::array<float, 128>;

    // True means a new estimate or fault event. Keep the last decision otherwise.
    bool push(std::uint64_t first_sample, const Block& input, Estimate& out);

private:
    using Phasor = std::complex<double>;
    static constexpr int cycle = rate / 100;
    static constexpr int capacity = 600;
    std::array<Phasor, capacity> history{};
    std::uint64_t next = 0;
    detail::Mixer<cycle> mixer;
    Phasor sum{};
    double energy = 0;
    int samples = 0;
    int head = 0;
    int count = 0;
    int stable = 0;
    double previous = 0;

    struct Envelope {
        double total{}, first{}, second{}, energy{};
        int bins{};
        void add(double value);
        double mean() const { return total / bins; }
        struct Trend {
            double power, concave_power;
        };
        Trend trend() const;
        bool moving(double jitter) const;
        bool steady_half_seconds(const Envelope& pairs) const;
        bool flat() const;
    };

    struct Crest {
        Envelope levels{};
        double low{}, high{};
        unsigned points{};
        void sample(double residual);
        void finish();
    };

    struct Roughness {
        float last{}, slope{}, sum{}, first{}, peak{}, mean{};
        void sample(float x, int index);
    } roughness{};

    struct PeakCheck {
        Envelope span{}, pairs{};
        double previous_bin{};
        double noise{}, relative_ceiling{}, residual{}, rough_base{};
        unsigned reports{};
        bool resolved{};
        std::uint8_t refill{};  // 100 ms reports needed after a revoked peak
        std::uint16_t residual_reports{};  // includes the refill, unlike the decision clock

        // Check the crest and its tip separately. Both see the same input.
        Crest broad{}, narrow{};
        Phasor prediction{}, rotation{};
        double amplitude{};
        unsigned ticks{};
        unsigned plateau_reports{};
        double plateau{};  // Positive once the one-time hold has been used.
        void sample(double x);
        void update(Phasor fit, int cycles, double offset, double correction);
        bool changed(double unmatched, double short_jitter, const Roughness& recent, double level);
        static bool has_step(const std::array<double, capacity>& amplitudes,
                             double anchor, double jitter);
        bool allows_change(const std::array<double, 10>& envelope,
                           const std::array<double, capacity>& amplitudes,
                           double spread, double jitter, double shift, bool needs_hold);
        bool competing(const Envelope& window, const std::array<double, 10>& envelope,
                       double jitter, double sustained, bool short_trend, PeakDeadline& deadline);
    } peaks{};

    void clear();
    friend class Control;
    double confirmed_level(double frequency) const;
    // Scale the observed per-cycle variance to the actual projection length.
    double onset_variance(int duration) const {
        return peaks.span.bins ? peaks.noise / peaks.span.bins * cycle / duration : 0.;
    }
    bool process(std::uint64_t first, const Block& input, Estimate& out, double carrier_hz);
    void analyze(Estimate& out, double carrier_hz);
};
}  // namespace roomtone
