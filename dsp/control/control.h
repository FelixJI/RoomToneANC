#pragma once
#include "quantized.h"
#include "../tracker/tracker.h"
#include <cstring>

namespace roomtone {
using IQ = std::complex<double>;

// Fit real samples to Re(z * carrier), even for non-integral periods.
struct Projection {
    void add(double x, IQ carrier);
    IQ value() const;
    int samples() const { return count; }
    double fitted_power(IQ z) const {
        return count ? std::real(z * std::conj(sum)) / count : 0;
    }

private:
    IQ sum{}, image{};
    int count = 0;
};

struct Context {
    unsigned path_id;
    unsigned calibration_id;
};

// Quality conditions of the last tracker report, before stability is complete.
inline bool qualified(const Estimate& e) {
    return e.reason && (std::strcmp(e.reason, "ok") == 0 || std::strcmp(e.reason, "stabilizing") == 0);
}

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
    static constexpr double tolerance_hz = 0.05;
    static bool matches(double calibrated_hz, double tracked_hz);

    // Call select before rendering any block after a configuration change.
    void select(Context current);
#ifdef ROOMTONE_HOST_ECHO_STUDY
#if defined(ESP_PLATFORM) || defined(ARDUINO)
#error "The echo model study is only for the isolated host comparison"
#endif
    struct EchoStudy {
        virtual IQ shape(IQ delayed_prediction) = 0;
    };
    EchoStudy* study = nullptr;
#endif
    IQ command() const { return u; }
    const Estimate& estimate() const { return lock; }
    const char* fault() const { return reason; }
    IQ residual() const { return e; }
    IQ external() const { return d; }
    IQ initial_source() const { return reference; }
    double source_power() const { return block_power; }
    bool enabled() const { return active; }
    void enable(Calibration model, bool timed_ramp = false);
    bool ingest(std::uint64_t first, const Tracker::Block& mic);

private:
    void stop(const char* why);
    // The midpoint tracks a coherent residual only when the observed
    // range is consistent with the power of bounded uniform noise.
    struct Range {
        double low{}, high{};
        int count{};
        void add(double x);
        double center() const { return (low + high) / 2; }
        bool matches(double half_width, int minimum) const;
    };
    // Estimate the response to the phase correction of a running
    // controller when the background does not give a usable range.
    struct PhaseResponse {
        struct Pair { double angle, observed; };
        std::array<Pair, 12> pairs{};
        std::size_t count{}, next_pair{};
        Projection fit;
        IQ echo{};
        double angle{}, lead{}, ripple{};
        bool active{};
        void observe(double x, IQ carrier, IQ predicted, double applied_lead);
        bool suspect(bool eligible);
        double rotation(double turn, double mean, double nominal, double maximum);
    };
    struct QuietResponse {
        struct Pair { IQ error, echo; };
        std::array<Pair, 10> history{};
        std::size_t next{};
        int stable{}, ready{}, repeats{};
        double bias{};
        bool suspect(IQ error, IQ source, double variance, IQ deviation, bool tracking);
    };
    struct WeakInput {
        PhaseResponse phase;
        QuietResponse quiet;
        QuantizedResponse quantized;
        static constexpr int settle = 2;
        static constexpr double reduction = .04;
        static constexpr double small = .00025;
        double power{}, before{};
        bool small_check{}, confirming{};
        double decrease() const { return small_check ? small : reduction; }
        int consecutive{}, remaining{};
        Range in_phase, quadrature;
        IQ model{}, slope{};
        int intervals{};
        bool tracking{}, constant{}, pending{};
        void observe(double x, IQ carrier);
        bool displaced(IQ d, double background);
        bool failed(IQ error, IQ source, double background, double variance, double gain2);
    } weak;
    Tracker tracker;
    Estimate lock{};
    Calibration path{};
    double carrier_hz = 0;
    Context selected{};
    bool active = false;
    const char* reason = nullptr;
    double block_power{};
    IQ u{}, e{}, d{}, reference{};
    struct Onset {
        enum class Decision { wait, match, reject };
        IQ phase{}, axis{};
        double peak{}, sum{}, variance{}, centers{}, first_error{};
        double rise{}, fall{};
        Range folded;
        std::array<double, 7> pairs{};
        int continuous{}, reports{}, budget = 25;
        bool bounded = true, recheck = false;
        bool observing(int updates) const;
        void observe(double x, IQ carrier);
        void accumulate(double offset);
        Decision check(IQ z, bool partial, double noise, double background);
        bool accepts_fold(int updates, IQ z, double background);
        bool accepts_active(int updates, IQ z, double noise, double background);
    } onset{};
    // Raw adjacent rotations are retained separately from the bounded lead.
    IQ last_source{};
    double advance{};
    int excursion{};
    double source_energy{};
    std::array<double, 10> turns{};
    Projection error_window, source_window;
    std::uint64_t next = 0;
    std::uint64_t ramp_end = 0;
    static constexpr int block = 128;
    static constexpr int capacity = (max_delay + block - 1) / block + 1;
    std::array<IQ, capacity> history{};
    std::array<double, capacity> phase_history{};
    int head = 0, updates = 0, loud = 0;
};
}  // namespace roomtone
