#pragma once
#include "../tracker/tracker.h"

namespace roomtone {
using IQ = std::complex<double>;

// Fit real samples to Re(z * carrier), even for non-integral periods.
struct Projection {
    void add(double x, IQ carrier);
    IQ value() const;

private:
    IQ sum{}, image{};
    int count = 0;
};

struct Context {
    unsigned path_id;
    unsigned calibration_id;
};

struct Calibration {
    Context context;
    double hz;
    int delay_samples;
    IQ h;
};

Calibration identify(Context context, double hz, int delay_samples, double probe, IQ positive, IQ negative);

class Control {
public:
    static constexpr double limit = 0.25;
    static constexpr double slew = 0.01;
    static constexpr int max_delay = Tracker::rate / 10;
    static bool matches(double calibrated_hz, double tracked_hz);

    // Call select before rendering any block after a configuration change.
    void select(Context current);
    IQ command() const { return u; }
    const Estimate& estimate() const { return lock; }
    const char* fault() const { return reason; }
    IQ residual() const { return e; }
    IQ external() const { return d; }
    bool enabled() const { return active; }
    void enable(Calibration model, bool timed_ramp = false);
    bool ingest(std::uint64_t first, const Tracker::Block& mic);

private:
    void stop(const char* why);
    Tracker tracker;
    Estimate lock{};
    Calibration path{};
    double carrier_hz = 0;
    Context selected{};
    bool active = false;
    const char* reason = nullptr;
    IQ u{}, e{}, d{}, reference{};
    Projection error_window, source_window;
    std::uint64_t next = 0;
    std::uint64_t ramp_end = 0;
    static constexpr int block = 128;
    static constexpr int capacity = (max_delay + block - 1) / block + 1;
    std::array<IQ, capacity> history{};
    int head = 0, updates = 0, loud = 0;
};
}  // namespace roomtone
