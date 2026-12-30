#pragma once
#include <array>
#include <bitset>
#include <cmath>
#include <complex>

namespace roomtone::detail {
template<int Period>
class Mixer {
    using Complex = std::complex<double>;
    static constexpr double tau = 6.283185307179586;
    inline static const auto table = [] {
        std::array<Complex, Period> result{};
        for (int i = 0; i < Period; ++i) {
            const double angle = -tau * i / Period;
            result[i] = {std::cos(angle), std::sin(angle)};
        }
        return result;
    }();
    std::bitset<Period> verified{};

public:
    Complex phase(int sample) {
        const int i = sample % Period;
        // Constant folding can differ from runtime polar by one ulp,
        // enough to flip a frequency rounded to the nearest millihertz.
        if (verified[i]) return table[i];
        const auto value = std::polar(1., -tau * i / Period);
        verified[i] = value == table[i];
        return value;
    }
};
}  // namespace roomtone::detail
