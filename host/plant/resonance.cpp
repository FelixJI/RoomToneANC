#include "decay.h"
#include "modal.h"
#include <iomanip>
#include <iostream>
#include <random>
#include <string_view>

namespace {
using namespace runtime;
using namespace simulation;
constexpr unsigned per_second = audio::rate / block;
constexpr unsigned end = verification_end + 24 * per_second;
constexpr unsigned score_start = verification_end + 16 * per_second;

double pcm16(double x) { return std::round(32768 * x) / 32768; }

struct Trial {
    unsigned mhz;
    int delay, ms, percent, detune;
    unsigned seed, returns;
};

struct Outcome {
    const char* reason = "held";
    unsigned blocks = end, first{}, commands{};
    double peak{}, off{}, on{};
    DecayFit fit;
};

Outcome run(Trial trial) {
    const double hz = trial.mhz / 1000.;
    const Config config{Board::Atom, 1, audio::rate, 1, 1, trial.delay};
    ModalPath path(hz, trial.delay, trial.ms, trial.percent / 100., trial.detune);
    std::mt19937 random(trial.seed);
    Outcome out;
    const IQ phase = std::polar(1., .7);
    auto render = [&](const Ticket& ticket, audio::Block& mic) {
        const bool returned = trial.returns && ticket.first >= verification_end * block;
        for (unsigned j = 0; j < block; ++j) {
            const Sample n = ticket.first + j;
            const IQ c = carrier(hz, n);
            const IQ u = ticket.applied * carrier(ticket.hz - hz, n);
            const double x = (returned ? .12 : .003) * std::real(phase * c) +
                             .012 * (double(random()) / 4294967296. - .5);
            mic[j] = float(pcm16(x + std::real(path.step(u) * c)));
            if (n >= score_start * block) {
                out.off += pcm16(x) * pcm16(x);
                out.on += double(mic[j]) * mic[j];
            }
        }
    };

    Worker worker{};
    decay::Samples adc;
    const auto measurement = calibrate_worker(worker, config, hz, [&](const Ticket& t, audio::Block& mic) {
        render(t, mic);
        adc.insert(adc.end(), mic.begin(), mic.end());
        return true;
    });
    if (measurement.failure) {
        out.reason = measurement.failure;
        out.blocks = measurement.blocks;
        return out;
    }
    out.fit = analyze_decay(adc, hz, config.delay); // observation only, never a control input

    // Simplified, synthetic operator. Wait for continuous confirmation,
    // enable once, apply the actual proposal on the next block, stop on
    // first fault. No Guard, transport, human permission or recurrence.
    double drive_hz = hz;
    unsigned stable = 0;
    bool drive = false, enable = false;
    IQ applied{};
    for (unsigned k = verification_end; k < end; ++k) {
        const auto first = Sample(k) * block;
        const Ticket ticket{1, first, drive ? Mode::Controlling : Mode::Listening,
                            config, probes, enable, drive_hz, applied};
        if (applied != IQ{}) {
            if (!out.commands) out.first = k;
            ++out.commands;
            out.peak = std::max(out.peak, std::abs(applied));
        }
        Input in{};
        in.first = in.requested_at = first;
        in.sequence = k;
        in.session = ticket.session;
        in.applied_blocks = probes + out.commands;
        render(ticket, in.mic);
        const auto result = worker.process(ticket, in);
        if (result.fault || result.halt) {
            out.reason = result.fault ? result.fault : result.halt;
            out.blocks = k + 1;
            return out;
        }
        enable = false;
        if (!drive) {
            const auto& e = result.estimate;
            if (result.calibrated && result.present && roomtone::qualified(e) &&
                roomtone::Control::matches(hz, e.hz)) ++stable;
            else stable = 0;
            if (stable > steady_blocks && e.confirmed()) {
                drive = enable = true;
                drive_hz = e.hz;
            }
        }
        applied = result.proposal;
    }
    if (!out.commands) out.reason = "not_started";
    else if (out.commands != end - out.first) out.reason = "interrupted";
    return out;
}
} // namespace

int main() {
    std::cout << std::setprecision(17);
    Trial t{};
    while (std::cin >> t.mhz >> t.delay >> t.ms >> t.percent >> t.detune >> t.seed >> t.returns) {
        if (!roomtone::in_band(t.mhz / 1000.) || t.delay < 0 || t.delay > roomtone::Control::max_delay ||
            t.ms < 0 || t.ms > 500 || t.percent < 0 || t.percent > 100 ||
            t.detune < -4 || t.detune > 4 || t.returns > 1) return 1;
        const auto r = run(t);
        std::cout << t.mhz << ' ' << t.delay << ' ' << t.ms << ' ' << t.percent << ' ' << t.detune
                  << ' ' << t.seed << ' ' << t.returns << ' ' << r.reason << ' ' << r.blocks << ' '
                  << r.first << ' ' << r.commands << ' ' << r.peak << ' ';
        if (std::string_view(r.reason) == "held" && r.first <= score_start)
            std::cout << 10 * std::log10(r.off / r.on);
        else std::cout << '-';
        std::cout << ' ' << r.fit.reason << ' ' << r.fit.time_ms << ' ' << r.fit.detune_hz
                  << ' ' << r.fit.train_db << ' ' << r.fit.check_db << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
