#pragma once
#include <cmath>
#include <complex>

namespace roomtone {

// Additional evidence for the existing small downward check, never a
// calibration, enable ticket or fault decision. Input is validated by Control.
class QuantizedResponse {
    using Complex = std::complex<double>;
    static constexpr unsigned grid = 1u << 23;

    // The true sample may lie anywhere within half a code of the reading.
    // Move a constant phasor only as far as needed to reach this strip.
    struct Fit {
        Complex tone{};
        double cost{};
        void add(double value, Complex carrier) {
            const double error = value - std::real(tone * carrier);
            const double excess = std::abs(error) - .5;
            if (excess > 0) {
                tone += std::copysign(excess, error) * std::conj(carrier);
                cost += excess * excess;
            }
        }
    } source, mic;

    // A slow level or phase change can also leave nearly constant codes.
    // Allow one coordinate of the source to move monotonically, keeping
    // the orthogonal coordinate fixed but unknown. Try both choices of axis.
    struct Drift {
        // Boundary of a sample interval for the moving coordinate
        // as a function of the fixed coordinate b: (value - q*b) / p, p > 0.
        struct Edge { double value, p, q; };
        struct Interval {
            double low = -.01, high = .01;
            bool empty() const { return low > high; }
            void require_order(Edge lower, Edge upper) {
                if (empty()) return;
                // lower(b) <= upper(b) requires slope * b <= limit.
                const double slope = lower.p * upper.q - upper.p * lower.q;
                const double limit = lower.p * upper.value - upper.p * lower.value;
                const bool cut_low = slope * low > limit;
                const bool cut_high = slope * high > limit;
                if (cut_low && cut_high) {
                    low = 1;
                } else if (cut_low) low = limit / slope;
                else if (cut_high) high = limit / slope;
            }
        } rising, falling;
        struct Bounds { Edge lower{}, upper{}; };
        Bounds past[2]{};
        bool excluded() const { return rising.empty() && falling.empty(); }
        void add(double p, double q, double value) {
            if (excluded() || std::abs(p) <= .02 * std::abs(q)) return;
            if (p < 0) {
                p = -p;
                q = -q;
                value = -value;
            }
            constexpr double margin = .50005;  // Slightly widen the rounding interval.
            const Edge lo{value - margin, p, q}, hi{value + margin, p, q};
            for (const auto& bounds : past) {
                if (!bounds.lower.p) continue;
                rising.require_order(bounds.lower, hi);
                falling.require_order(lo, bounds.upper);
            }
            // Bounds with opposite slopes can trade places as b varies.
            // Keep the tightest pair at b = 0 for each slope direction.
            // Only actual earlier edges constrain b. A missing edge can
            // leave a trend possible, never exclude one.
            auto& [lower, upper] = past[q < 0];
            if (!lower.p || lower.value * p < lo.value * lower.p) lower = lo;
            if (!upper.p || upper.value * p > hi.value * upper.p) upper = hi;
        }
    } level, phase;

    Complex reference{};
    unsigned codes{};
    double scale{};
    int reports{}, stable{}, ready{}, repeats{};
    bool collecting{};

public:
    void reset() {
        // Keep the blank state off the audio task stack.
        static constexpr QuantizedResponse initial{};
        *this = initial;
    }

    void observe(double x, double reconstructed, Complex carrier) {
        if (!collecting) return;
        const double reading = x * grid;
        if (reading != int(reading)) {
            collecting = false;
            return;
        }
        codes |= unsigned(int(reading));
        if (!scale) return;
        const double d = reconstructed * scale;
        source.add(d, carrier);
        mic.add(x * scale, carrier);
        if (!ready) return;
        const Complex axis = reference * carrier;
        const double offset = d - axis.real();
        if (std::abs(offset) < .46) return;  // Only inspect near-edge samples.
        level.add(axis.real(), -axis.imag(), offset);
        phase.add(-axis.imag(), axis.real(), offset);
    }

    bool suspect(Complex error, Complex external, Complex deviation) {
        // Use the finest bit seen over a full report. A different or
        // unsupported grid invalidates the entire comparison, including
        // partial windows. This does not identify the hardware's bit depth.
        const unsigned step = codes & (0u - codes);
        codes = 0;
        const double resolution = collecting && step && step <= 256 ? grid / step : 0;
        const bool settled = std::norm(deviation) <= 5.e-5 * 5.e-5;
        if (!settled || !resolution || resolution != scale) {
            reset();
            collecting = settled;
            if (settled && resolution) {
                scale = resolution;
                reference = source.tone = external * scale;
                mic.tone = error * scale;
            }
            return false;
        }

        if (++reports < 5) return false;
        reports = 0;
        const double a = source.cost, b = mic.cost;
        source.cost = mic.cost = 0;
        // First see three seconds of motion explained by the delayed
        // command. An unchanged microphone throughout is insufficient.
        constexpr double floor = 6.e-4 * 6.e-4;
        constexpr int windows = 6;
        if (a < floor && b > floor) {
            if (stable < windows) ++stable;
            if (stable == windows) ready = windows;
        } else stable = 0;

        // Require the reverse pattern twice, with little absolute
        // microphone motion. Do not carry drift constraints across gaps.
        repeats = ready && a > floor && b < 1.e-3 * 1.e-3 && a > 9 * b ? repeats + 1 : 0;
        if (!repeats) {
            reference = source.tone;
            level = phase = {};
        }
        if (ready) --ready;
        return repeats >= 2 && level.excluded() && phase.excluded();
    }
};
}  // namespace roomtone
