#pragma once
#include "../../firmware/runtime/runtime.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace simulation {
constexpr unsigned verification_end = runtime::probes + runtime::post_probe_silence;

struct Measurement {
    const char* failure{};
    unsigned blocks{};
    roomtone::IQ gain{};
    double prominence_db{};
};

// This is a second observation of the ADC blocks, not the simulated
// transfer function or a calibration to pass back into the controller.
class Response {
    std::array<roomtone::Projection, 5> segment{};
public:
    void observe(unsigned k, const runtime::Ticket& t, const audio::Block& mic) {
        using namespace runtime;
        const unsigned start = k < probes ? k % phase_blocks : k - probes;
        if (start < settle) return;
        auto& fit = segment[k < probes ? k / phase_blocks : 4];
        for (unsigned j = 0; j < block; ++j)
            fit.add(mic[j], carrier(t.hz, t.first + j));
    }

    Measurement read() const {
        using namespace runtime;
        const auto a = segment[0].value(), b = segment[1].value();
        const auto c = segment[2].value(), d = segment[3].value();
        // Undo each pair's rotation only on its response. Compare the
        // weaker of the two responses to the largest coherent background,
        // including the final quiet interval. Bound a zero denominator.
        const auto x = (a-b)*.5*std::conj(polarity[0]);
        const auto y = (c-d)*.5*std::conj(polarity[2]);
        const auto gain = (x+y)*(.5/level);
        const double background = std::max({1.e-7, std::abs((a+b)*.5), std::abs((c+d)*.5),
                                            std::abs(segment[4].value())});
        const double amplitude = std::min(std::abs(x), std::abs(y));
        if (!(amplitude > 0 && std::abs(gain) > 0)) return {"weak_path", verification_end};
        return {nullptr, verification_end, gain, 20*std::log10(amplitude/background)};
    }
};

// One synthetic calibration session. No Guard, transport, playback or
// enable request. The source sees each ticket and can abort a block.
// Worker sees only its standard tickets and the observed input blocks.
template<class Source>
Measurement calibrate_worker(runtime::Worker& worker, const runtime::Config& config,
                             double hz, Source&& source) {
    using namespace runtime;
    if (!roomtone::in_band(hz) || !config.gain || config.format != audio::rate ||
        !config.path || !config.revision ||
        config.delay < 0 || config.delay > roomtone::Control::max_delay)
        return {"invalid_config", 0};
    Response response;
    for (unsigned k = 0; k < verification_end; ++k) {
        const bool probing = k < probes;
        const auto first = Sample(k)*block;
        const IQ applied = probing ? level*polarity[k/phase_blocks] : IQ{};
        const Ticket ticket{1, first, probing ? Mode::Calibrating : Mode::Listening,
                            config, std::min(k, probes), false, hz, applied};
        Input input{};
        input.first = input.requested_at = first;
        input.sequence = k;
        input.session = ticket.session;
        input.applied_blocks = std::min(k+1, probes);
        if (!source(ticket, input.mic)) return {"cancelled", k};
        const auto result = worker.process(ticket, input);
        // Reject any control proposal, including on the last block of a
        // failed calibration. A normal refusal must not mask a protocol fault.
        if (result.proposal != IQ{}) return {"protocol", k+1};
        if (result.fault || result.halt)
            return {result.fault ? result.fault : result.halt, k+1};
        if (result.calibrated != (k+1 == verification_end)) return {"protocol", k+1};
        response.observe(k, ticket, input.mic);
    }
    return response.read();
}

template<class Source>
Measurement measure(const runtime::Config& config, double hz, Source&& source) {
    runtime::Worker worker{};
    return calibrate_worker(worker, config, hz, source);
}
} // namespace simulation
