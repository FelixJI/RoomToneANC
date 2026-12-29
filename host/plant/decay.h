#pragma once
#include "probe.h"
#include <vector>

namespace simulation {
struct DecayFit {
    const char* reason = "incomplete";
    double time_ms{}, detune_hz{};
    double train_db{}, check_db{};
    roomtone::IQ gain{}, tail{};
};

namespace decay {
using namespace runtime;
constexpr unsigned train = 2 * phase_blocks;
constexpr double floor_power = 1.e-14;
using Samples = std::vector<float>;

inline double median(std::vector<double> data) {
    auto middle = data.begin() + data.size()/2;
    std::nth_element(data.begin(), middle, data.end());
    return *middle;
}

// Project one real block exactly, even when it contains a fraction of a
// period. Retain the negative-frequency image to project the decay too.
struct Observation {
    IQ measured, applied, image, start;
};

struct Basis {
    IQ real, imag;
    IQ operator()(IQ coefficient) const {
        return real * coefficient.real() + imag * coefficient.imag();
    }
    void add(Basis x) {
        real += x.real / double(phase_blocks);
        imag += x.imag / double(phase_blocks);
    }
};

struct Candidate {
    double ms{}, detune{}, loss = 1.e30;
    IQ tail{}, gain{}, background{};
    // Projected transient averaged over each of the two training segments.
    std::array<Basis, 2> mean{};
};

class Experiment {
    std::vector<Observation> rows;
    IQ center[2]{};
    IQ image_step;
    double noise{};

    // For pole a, the transient at sample j within the block equals
    // C * (state - applied) * a^(j+1). Sum both geometric series before
    // fitting the real and imaginary parts of the unknown complex C.
    void basis(double ms, double detune, unsigned end, Basis* out) const {
        const IQ a = ms ? std::polar(std::exp(-1000. / (audio::rate * ms)),
                                      6.283185307179586 * detune / audio::rate) : IQ{};
        auto average = [](IQ z) {
            return z * (1. - std::pow(z, int(block))) / (double(block) * (1. - z));
        };
        const IQ q0 = average(a), r0 = average(image_step * std::conj(a)) / image_step;
        const IQ advance = std::pow(a, int(block));
        IQ state{};
        for (unsigned k = 0; k < end; ++k) {
            const auto& row = rows[k];
            const IQ offset = state - row.applied;
            const IQ q = q0 * offset, r = row.start * r0 * std::conj(offset);
            const double det = 1. - std::norm(row.image);
            const IQ s = (q - row.image * std::conj(r)) / det;
            const IQ d = (r - row.image * std::conj(q)) / det;
            out[k] = {s + d, IQ{0, 1} * (s - d)};
            state = row.applied + advance * offset;
        }
    }

    Candidate fit(double ms, double detune) const {
        Candidate result{ms, detune};
        std::array<Basis, train> v;
        basis(ms, detune, train, v.data());
        for (unsigned k = 0; k < train; ++k)
            result.mean[k/phase_blocks].add(v[k]);
        // Center the +/- segments separately to eliminate the unknown
        // constant background and steady transfer before least squares.
        double xx = 0, xy = 0, yy = 0, xb = 0, yb = 0, bb = 0;
        auto dot = [](IQ x, IQ y) { return std::real(x * std::conj(y)); };
        for (unsigned k = 0; k < train; ++k) {
            const unsigned part = k / phase_blocks;
            const IQ b = rows[k].measured - center[part];
            const IQ x = v[k].real - result.mean[part].real;
            const IQ y = v[k].imag - result.mean[part].imag;
            xx += dot(x, x);
            xy += dot(x, y);
            yy += dot(y, y);
            xb += dot(x, b);
            yb += dot(y, b);
            bb += dot(b, b);
        }
        if (ms) {
            const double det = xx*yy - xy*xy;
            if (!(det > 1.e-16)) return result;
            result.tail = IQ{yy*xb-xy*yb, xx*yb-xy*xb} / det;
        }
        result.loss = std::max(0., (bb - dot(result.tail, {xb, yb})) / train);
        const IQ plus = center[0] - result.mean[0](result.tail);
        const IQ minus = center[1] - result.mean[1](result.tail);
        result.background = (plus + minus) / 2.;
        result.gain = (plus - minus) / (2. * level);
        return result;
    }

    Candidate search() const {
        Candidate best;
        auto probe = [&](double t, double f) {
            if (t < 3 || t > 600 || std::abs(f) > 4) return;
            const auto candidate = fit(t, f);
            if (candidate.loss < best.loss) best = candidate;
        };
        for (double t = 4; t < 600; t *= 1.6)
            for (int f = -4; f <= 4; ++f) probe(t, f);
        for (double step = .5; step > 1.e-7; step *= .5) {
            const auto start = best;
            for (int i : {-1, 0, 1}) for (int j : {-1, 0, 1})
                probe(start.ms * std::exp(i * step * .5), start.detune + j * step);
        }
        return best;
    }

public:
    Experiment(const Samples& adc, double hz, int delay) : image_step(carrier(-2*hz, 1)) {
        std::vector<double> scatter;
        for (unsigned n = delay, k = 0; n + block <= adc.size(); n += block, ++k) {
            roomtone::Projection y;
            IQ image{};
            for (unsigned i = 0; i < block; ++i) {
                const IQ c = carrier(hz, n+i);
                y.add(adc[n+i], c);
                image += std::conj(c*c) / double(block);
            }
            const IQ u = k < probes ? polarity[k/phase_blocks] * level : IQ{};
            rows.push_back({y.value(), u, image, carrier(-2*hz, n)});
            if (k >= train) continue;
            center[k/phase_blocks] += y.value() / double(phase_blocks);
            double sum = 0;
            for (unsigned i = 0; i < block; ++i) {
                const double dx = adc[n+i] - std::real(y.value() * carrier(hz, n+i));
                sum += dx * dx;
            }
            scatter.push_back(4 * sum / ((block-2) * block * (1.-std::norm(image))));
        }
        noise = std::max(floor_power, median(scatter));
    }

    DecayFit evaluate() const {
        const auto plain = fit(0, 0);
        const auto best = search();
        // Freeze both fits before looking at the quadrature pair and silence.
        std::array<Basis, verification_end> v;
        basis(best.ms, best.detune, unsigned(rows.size()), v.data());
        std::vector<double> differences;
        double baseline = 0, loss = 0, peak = 0;
        IQ previous{}, lag{};
        for (unsigned k = 0; k < rows.size(); ++k) {
            const auto& row = rows[k];
            const IQ e = row.measured - best.background - best.gain * row.applied - v[k](best.tail);
            if (k < train) {
                if (k % phase_blocks) differences.push_back(std::norm(e - previous));
            } else {
                baseline += std::norm(row.measured - plain.background - plain.gain * row.applied);
                loss += std::norm(e);
                if (k > train) lag += e * std::conj(previous);
                peak = std::max(peak, std::abs(e));
            }
            previous = e;
        }
        const double count = double(rows.size() - train);
        const double scale = std::sqrt(std::max(noise, median(differences) / (2 * std::log(2.))));
        auto improvement = [](double before, double after) {
            return 10 * std::log10(std::max(before, floor_power) / std::max(after, floor_power));
        };
        const char* reason = "supported";
        if (!(std::abs(best.gain) >= .2 && std::abs(best.gain) <= 4 &&
              std::abs(best.gain) * level > 4 * std::max(scale, std::abs(best.background))))
            reason = "weak";
        else if (!(plain.loss > 4 * std::max(best.loss, floor_power) &&
                   baseline > 4 * std::max(loss, count * floor_power))) reason = "inconclusive";
        else if (!(best.ms > 4 && best.ms < 500 && std::abs(best.detune) < 3.95))
            reason = "boundary";
        else if (!(std::sqrt(best.loss) < 1.45 * scale && std::sqrt(loss/count) < 1.45 * scale &&
                   peak < 4 * scale && std::abs(lag) < .25 * std::max(loss, count * floor_power)))
            reason = "mismatch";
        return {reason, best.ms, best.detune, improvement(plain.loss, best.loss),
                improvement(baseline/count, loss/count), best.gain, best.tail};
    }
};
} // namespace decay

// No access to the plant, control, known pole, mix, phase or random seed.
inline DecayFit analyze_decay(const decay::Samples& adc, double hz, int delay) {
    if (adc.size() != verification_end * runtime::block || !roomtone::in_band(hz) ||
        delay < 0 || delay > roomtone::Control::max_delay) return {};
    for (float x : adc)
        if (!(std::abs(x) < 1)) return {};
    return decay::Experiment(adc, hz, delay).evaluate();
}
} // namespace simulation
