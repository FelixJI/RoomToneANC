#pragma once
#include <array>
#include <complex>
#include <cstdint>

namespace roomtone {
using Spectrum = std::array<std::uint8_t, 11>; // 90..110 Hz, all zero if unavailable
struct Estimate {
    std::uint64_t end_sample;  // exclusive
    double hz = 0;
    double raw_hz = 0;
    double prominence_db = 0;
    double confidence = 0;
    bool valid = false;
    const char* reason = "warmup";
    Spectrum bands{};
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
    Phasor sum{};
    double energy = 0;
    int samples = 0;
    int head = 0;
    int count = 0;
    int stable = 0;
    double previous = 0;

    void clear();
    void analyze(Estimate& out);
};
}  // namespace roomtone
