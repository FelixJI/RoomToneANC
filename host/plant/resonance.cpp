#include "decay.h"
#include "modal.h"
#ifdef ROOMTONE_HOST_ECHO_STUDY
#include "reconstruction.h"
#include "ramp.h"
#include <vector>
#endif
#include <stdexcept>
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
#ifdef ROOMTONE_HOST_ECHO_STUDY
// Corresponding limits used by the private host replay parser.
static_assert(block == 128 && audio::rate == 16000);
static_assert(roomtone::Control::slew == .01 && roomtone::Control::limit == .25);
#endif

double pcm16(double x) { return std::round(32768 * x) / 32768; }

struct Trial {
    unsigned mhz;
    int delay, ms, percent, detune;
    unsigned seed, returns;
    int phase_mrad = 700, noise_ppm = 6000;
    // 0: ordinary, 1: frozen, 2/3: paired frozen / ramp comparison.
    unsigned event{}, fitted{}, event_second{16}, correlated{};

    unsigned trigger() const { return verification_end + event_second * per_second; }

    // One change, either at the usual score boundary or during startup.
    // No attenuation is scored in a disturbed run.
    void disturb(Sample n, IQ primary, double& source, IQ& echo) const {
        const auto t = n - trigger() * block;
        switch (event) {
        case 1: source = 0; break;
        case 2: source += .12 * std::real(primary * carrier(.4, t)); break;
        case 3: source *= carrier(.0025, t).real(); break;
        case 4: source = .12 * std::real(primary * carrier(.08, t)); break;
        case 5: echo *= .98; break;
        case 6: echo = {}; break;
        case 7: case 8: // external amplitude drifts by 0.5% over two seconds
            source *= 1. + (event == 7 ? -.005 : .005) * std::min(1., t/(2.*audio::rate));
            break;
        }
    }
};

struct Outcome {
    const char* reason = "held";
    unsigned blocks = end, first{}, commands{};
    double peak{}, off{}, on{};
    DecayFit fit;
    bool installed{};
#ifdef ROOMTONE_HOST_ECHO_STUDY
    unsigned enabled_at{};
    RampDecision ramp;
    std::vector<unsigned> changes;
#endif
};

Outcome run(Trial trial) {
    const double hz = trial.mhz / 1000.;
    const Config config{Board::Atom, 1, audio::rate, 1, 1, trial.delay};
    ModalPath path(hz, trial.delay, trial.ms, trial.percent / 100., trial.detune);
    std::mt19937 random(trial.seed);
    Outcome out;
    double background{};
    const IQ phase = std::polar(1., trial.phase_mrad / 1000.);
    auto render = [&](const Ticket& ticket, audio::Block& mic) {
        const bool returned = trial.returns && ticket.first >= verification_end * block;
        for (unsigned j = 0; j < block; ++j) {
            const Sample n = ticket.first + j;
            const IQ c = carrier(hz, n);
            const IQ u = ticket.applied * carrier(ticket.hz - hz, n);
            double x = (returned ? .12 : .003) * std::real(phase * c);
            IQ echo = path.step(u);
            if (trial.event && n >= trial.trigger() * block) trial.disturb(n, phase*c, x, echo);
            // Keep the calibration background fixed even in the quiet counterexample.
            const double white = double(random()) / 4294967296. - .5;
            if (trial.correlated)
                background = .95*background + std::sqrt(1.-.95*.95)*white;
            x += (returned ? trial.noise_ppm / 500000. : .012)
               * (returned && trial.correlated ? background : white);
            mic[j] = float(pcm16(x + std::real(echo * c)));
            if (!trial.event && n >= score_start * block) {
                out.off += pcm16(x) * pcm16(x);
                out.on += double(mic[j]) * mic[j];
            }
        }
    };

#ifdef ROOMTONE_HOST_ECHO_STUDY
    FittedEcho predictor;
    RampEcho ramp(predictor, out.ramp);
#endif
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
    // Freeze before any control samples. The ordinary build only reports the fit.
    out.fit = analyze_decay(adc, hz, config.delay);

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
#ifdef ROOMTONE_HOST_ECHO_STUDY
        // The first block is already recorded. For ramp comparisons
        // also report every later transition to or from silence.
        if (trial.fitted >= 2 && out.commands) {
            const bool was_active = out.changes.size() % 2 == 0;
            if (was_active != (applied != IQ{})) out.changes.push_back(k);
        }
#endif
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
#ifdef ROOMTONE_HOST_ECHO_STUDY
        if (ticket.enable) out.enabled_at = k;
        if (trial.fitted == 3 && (!drive || out.installed)) ramp.prepare(ticket, in.mic);
#endif
        const auto result = worker.process(ticket, in);
        if (!(std::abs(result.proposal) <= roomtone::Control::limit + 1.e-10))
            throw std::runtime_error("command limit");
        if (result.fault || result.halt) {
            if (result.proposal != IQ{}) throw std::runtime_error("nonzero stop proposal");
            out.reason = result.fault ? result.fault : result.halt;
            out.blocks = k + 1;
            return out;
        }
        enable = false;
        // Installation schedules the next ticket. Confirmation on the
        // final block cannot enable a predictor or count as a start.
        if (!drive && k + 1 < end) {
            const auto& e = result.estimate;
            if (result.calibrated && result.present && roomtone::qualified(e) &&
                roomtone::Control::matches(hz, e.hz)) ++stable;
            else stable = 0;
            if (stable > steady_blocks && e.confirmed()) {
                drive = enable = true;
                drive_hz = e.hz;
#ifdef ROOMTONE_HOST_ECHO_STUDY
                if (trial.fitted && FittedEcho::supported(out.fit)) {
                    const IQ measured = trial.fitted == 3 ? worker.study_echo(ramp)
                                                         : worker.study_echo(predictor);
                    out.ramp.gain = std::abs(measured);
                    predictor.start(out.fit, measured, hz, drive_hz, config.delay, first + block);
                    out.installed = true;
                }
#endif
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
#ifdef ROOMTONE_HOST_ECHO_STUDY
        if (!(std::cin >> t.phase_mrad >> t.noise_ppm >> t.event >> t.fitted) ||
            t.phase_mrad < -6284 || t.phase_mrad > 6284 || t.noise_ppm < 0 || t.noise_ppm > 50000 ||
            t.event > (t.fitted >= 2 ? 8u : 6u) || (t.event && !t.returns) || t.fitted > 3) return 1;
        if (t.fitted >= 2) {
            if (!(std::cin >> t.event_second >> t.correlated) || t.correlated > 1 ||
                t.event_second > 16 || t.event_second < 7 || (!t.event && t.event_second != 16))
                return 1;
        } else {
            t.event_second = 16;
            t.correlated = 0;
        }
#endif
        const auto r = run(t);
        std::cout << t.mhz << ' ' << t.delay << ' ' << t.ms << ' ' << t.percent << ' ' << t.detune
                  << ' ' << t.seed << ' ' << t.returns << ' ';
#ifdef ROOMTONE_HOST_ECHO_STUDY
        std::cout << t.phase_mrad << ' ' << t.noise_ppm << ' ' << t.event << ' ' << t.fitted
                  << ' ';
        if (t.fitted >= 2) std::cout << t.event_second << ' ' << t.correlated << ' ';
        std::cout << r.installed << ' ';
        if (t.fitted >= 2) {
            const auto& fit = r.ramp;
            std::cout << r.enabled_at << ' ' << fit.reason;
            if (fit.excitation > 0) {
                std::cout << ':' << fit.hz << ',' << fit.gain << ',' << fit.excitation;
                for (const auto& part : fit.drive)
                    std::cout << ':' << part.offset << ',' << part.prediction.real() << ',' << part.prediction.imag();
            }
            std::cout << ' ' << fit.fraction << ' ';
        }
#endif
        std::cout << r.reason << ' ' << r.blocks << ' ' << r.first;
#ifdef ROOMTONE_HOST_ECHO_STUDY
        for (auto k : r.changes) std::cout << ',' << k;
#endif
        std::cout << ' ' << r.commands << ' ' << r.peak << ' ';
        if (!t.event && std::string_view(r.reason) == "held" && r.first <= score_start)
            std::cout << 10 * std::log10(r.off / r.on);
        else std::cout << '-';
        std::cout << ' ' << r.fit.reason << ' ' << r.fit.time_ms << ' ' << r.fit.detune_hz
                  << ' ' << r.fit.train_db << ' ' << r.fit.check_db << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
