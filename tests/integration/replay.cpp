#include "../../firmware/ui/local.h"
#include "../../firmware/ui/font5x7.h"
#include "../../firmware/runtime/runtime.h"
#include "../../firmware/diagnostics/diagnostics.h"
#include "../../host/plant/path.h"
#include "atoms3r.h"
#include "cardputer_adv/board.h"
#include "trends.h"
#include "../../firmware/web/service.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>

namespace {
using namespace runtime;
constexpr unsigned calibration = 900, enable = 2150, event = 3000;
constexpr unsigned verified = calibration + probes + post_probe_silence;
constexpr unsigned duration = 30 * 60 * audio::rate / block;
constexpr double tone = 100;
unsigned at;
std::string scenario;

void require(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(scenario + " block " + std::to_string(at) + ": " + message);
}

struct Bus {
    audio::Block input{};
    Sample generation{}, count{}, written{};
    bool skip{};
    bool open(Sample g) { generation = g; count = 0; return true; }
    audio::Completion read() {
        return {generation, count++ + unsigned(skip), &input, audio::Reason::none};
    }
    audio::Reason write(const audio::Block& tx) {
        for (float value : tx) require(value == 0, "physical TX");
        ++written;
        return audio::Reason::none;
    }
    void release(const audio::Block*) {}
    bool disable() { return true; }
    bool clear() { input.fill(0); return true; }
};

enum class Fault { none, stop, overload, nan, gap, blocked, reboot, gain, path, board, panel, stale };
constexpr const char* names[] = {"none", "stop", "overload", "nan", "gap", "blocked", "reboot",
                                  "gain", "path", "board", "panel", "stale"};

// Compare the muted backend with an independent, in-memory integrated TX.
struct OutputBus : Bus {
    audio::Block applied{};
    Sample now() const { return Sample(at) * 8000; }
    audio::Reason write(const audio::Block& tx) {
        applied = tx;
        ++written;
        return audio::Reason::none;
    }
    bool clear() { applied = {}; return Bus::clear(); }
};

template<class Panel, class Hardware>
struct Rig {
    static constexpr bool atom = std::is_same_v<Panel, ui::Atom>;
    ui::local::Exchange panel;
    ui::local::Screen screen;
    ui::local::Input keys{panel, !atom};
    Guard<Panel> guard;
    Guard<Panel, false> baseline;
    web::Port slow_client;
    Worker worker;
    Bus bus;
    audio::Duplex<Bus> duplex{bus};
    OutputBus sink;
    audio::Duplex<OutputBus> output_port{sink};
    simulation::Path plant{std::polar(0.8, simulation::tau / 8), 37};
    Signals signals{{atom ? Board::Atom : Board::Adv, 1, audio::rate, 1, 1, 37}};
    Result prior{};
    Result late{};
    Ticket deferred{};
    Input captured{};
    Dispatch out{};
    Sample last{}, active_blocks{}, probe_blocks{};
    bool available{};
    bool continuous{};
    Command command{};

    // Two distinct physical gestures, completed on the same block.
    void gesture(unsigned start, unsigned end, int key, bool twice) {
        if constexpr (atom) {
            if ((at >= start && at < start + 5) || (twice && at >= start + 25 && at < start + 30) ||
                (at >= end - 100 && at <= end)) signals.high = false;
        } else {
            if (at == start) signals.key = std::uint8_t(128 + key);
            if (at == start + 1) signals.key = std::uint8_t(key);
            if (at == end) signals.key = 128 + 67;
            if (at == end + 1) signals.key = 67;
        }
    }

    void clock(Fault f, bool authorize) {
        static_assert(Hardware::codec_address == 0x18);
        signals.ready = at > 0;
        signals.high = true;
        signals.key = signals.key == 129 ? 1 : 0;
        signals.reboot = f == Fault::reboot;
        signals.stop = false;
        signals.failure = audio::Reason::none;
        signals.command = command;
        command = Command::None;
        if (authorize) {
            if (scenario != "uncalibrated") gesture(650, calibration, 11, false);
            if (scenario != "unconfirmed") {
                gesture(1900, enable, continuous ? 31 : 15, true);
                if (atom && continuous && at >= 1950 && at < 1955) signals.high = false;
            }
            if (scenario == "reset") gesture(3100, 3350, 21, false);
            if (scenario == "bad_probe" && (guard.mode() == Mode::Locked || at == 1401))
                gesture(1205, 1400, 21, false);
        }
        if (f == Fault::gain) ++signals.config.gain;
        if (f == Fault::path) ++signals.config.path;
        if (f == Fault::board) signals.config.board = atom ? Board::Adv : Board::Atom;
        if (f == Fault::panel) signals.panel_ok = false;
        if (f == Fault::stop) {
            if (ui::active(guard.mode())) {
                if constexpr (atom) signals.high = false;
                else signals.key = 129;
            } else signals.stop = true;
        }
        if (!available) {
            if (f == Fault::gap || f == Fault::overload || f == Fault::nan || f == Fault::blocked)
                signals.failure = f == Fault::blocked ? audio::Reason::timeout : audio::Reason::invalid;
        }
        if (f == Fault::stale) ++prior.session;
        if (scenario == "reset" && at == event) late = prior;
        const auto* done = available && f != Fault::blocked ? &prior : nullptr;
        if (scenario == "reset" && at == 3350) done = &late;
        // Warm up the scanner before the first trusted audio block. Cold
        // startup without a successful scan is covered by tests/ui/local.cpp.
        if (!at) {
            panel.resync(true);
            for (unsigned i = 0; i < 68; ++i) {
                panel.beat(true);
                keys.take(i * block, screen);
            }
        }
        const auto stamp = ui::local::Stamp((at + 68) * 8000u);
        panel.beat(signals.high);
        if (signals.key) require(panel.keys.push(signals.key, stamp), "key overflow");
        const auto sample = keys.take((at + 68) * block, screen);
        signals.key = sample.key;
        signals.high = sample.high;
        signals.displayed = sample.displayed;
        signals.panel_ok = signals.panel_ok && sample.panel_ok;
        Dispatch plain{};
        baseline.tick(at * block, signals, done, plain);
        slow_client.enabled = true; // report slot is never drained
        slow_client.receive(at * block, signals);
        guard.tick(at * block, signals, done, out);
        slow_client.publish(at * block, guard, out);
        require(baseline.mode() == guard.mode() && baseline.transition() == guard.transition() &&
                baseline.calibrated() == guard.calibrated() && plain.ticket.session == out.ticket.session &&
                plain.ticket.enable == out.ticket.enable && plain.draw == out.draw && plain.output == out.output &&
                baseline.snapshot().grants == guard.snapshot().grants, "summary affected protection");
        if (out.draw) {
            screen.offer(out.frame);
            keys.offered(out.frame.revision);
            ui::Frame frame{};
            require(screen.take(frame), "missing panel frame");
            const auto text = ui::render(frame);
            unsigned ink = 0;
            const auto painted = ui::raster(text.lines, atom ? 128 : 240, atom ? 128 : 135,
                [&](unsigned, const auto* row, unsigned width) {
                    for (unsigned x = 0; x < width; ++x) ink += row[x] != 0;
                    return true;
                });
            require(painted && bool(ink) == frame.lit, "incomplete simulated draw");
            if (frame.lit) screen.displayed(frame.revision, stamp + 1);
        }
        available = false;
        if (guard.mode() == Mode::Calibrating) ++probe_blocks;
        if (at >= calibration + probes && at < verified)
            require(!guard.calibrated() && out.ticket.applied == IQ{}, "premature calibration");
        if (guard.mode() == Mode::Controlling) {
            ++active_blocks;
            require(guard.estimate().valid && guard.calibrated(), "unlocked");
            const double ramp = std::min(1.0, double(at * block - guard.transition()) / (2 * audio::rate));
            require(std::abs(out.ticket.applied) <= ramp * 0.25 + 1e-10, "ramp");
        }
        for (unsigned i = 0; i < block; ++i) {
            const float x = out.output[i];
            require(std::isfinite(x) && std::abs(x) <= 0.25, "limit");
            if (x != 0) {
                require(ui::active(guard.mode()), "unarmed output");
                last = at * block + i;
            }
        }
    }

    void sample(const audio::Block& external, Fault f) {
        auto backend = [&](audio::Action action, audio::Snapshot& snapshot) {
            return audio::run_muted(duplex, action, snapshot);
        };
        Input input;
        if (guard.mode() == Mode::Locked || guard.mode() == Mode::Muted) {
            if (scenario == "deferred" && at == event) {
                prior = worker.process(deferred, captured);
                require(!prior.fault && std::abs(prior.proposal) > 0.1, "not a live result");
                available = true;
            }
            // A transport fault stops the port but retains its fault reason.
            // Acknowledge that latch on manual reset even when already disabled.
            const auto status = duplex.status();
            if (status.running || (guard.mode() == Mode::Muted && status.reason != audio::Reason::reset))
                require(capture(backend, audio::Action::reset, out.ticket, input), "cleanup");
            require(duplex.status().digital_clear, "pending transport");
            require(output_port.reset() && output_port.status().digital_clear &&
                    sink.applied == audio::Block{}, "integrated cleanup");
            return;
        }
        if (!duplex.status().running) require(capture(backend, audio::Action::start, out.ticket, input), "start");
        for (unsigned i = 0; i < block; ++i) {
            const IQ analytic = out.ticket.applied * simulation::oscillator(out.ticket.hz, at * block + i);
            require(std::abs(out.output[i] - analytic.real()) < 1e-7, "synthesis");
            bus.input[i] = static_cast<float>(external[i] + plant.sample({out.output[i], analytic.imag()}));
        }
        if (f == Fault::overload) bus.input.back() = 1;
        if (f == Fault::nan) bus.input.back() = std::numeric_limits<float>::quiet_NaN();
        bus.skip = f == Fault::gap;
        sink.input = bus.input;
        sink.skip = bus.skip;
        capture(backend, audio::Action::tick, out.ticket, input);
        const audio::Permit permit{out.ticket.session, out.ticket.first, sink.now() + 8000,
                                   ui::active(out.ticket.mode), output_port.epoch()};
        auto integrated = [&](audio::Action action, const audio::Permit& p,
                              const audio::Block& data, audio::Snapshot& snapshot) {
            return audio::run_output(output_port, action, p, data, snapshot);
        };
        Input feedback{};
        if (!output_port.status().running)
            require(capture_output(integrated, audio::Action::start, out.ticket, permit, {}, feedback),
                    "integrated start");
        const auto writes = sink.written;
        const auto applied = output_port.status().applied_blocks;
        const bool sent = capture_output(integrated, audio::Action::tick, out.ticket, permit,
                                         out.output, feedback);
        require(feedback.applied_blocks == applied + unsigned(sent && out.output != audio::Block{}),
                "incorrect digital feedback");
        require(sent == (input.error == audio::Reason::none), "transport mismatch");
        require(sink.written == writes + unsigned(sent), "stale or missing TX");
        require(sink.applied == (sent ? out.output : audio::Block{}), "integrated TX mismatch");
        if (scenario == "reset" && at == 1) captured = input;
        if (scenario == "reset" && at == 3351) {
            require(!captured.sequence && !input.sequence && !captured.first && !input.first &&
                    captured.session != input.session, "first-frame collision");
            const auto stale = worker.process(out.ticket, captured);
            require(stale.fault && std::strcmp(stale.fault, "stale") == 0, "accepted stale first frame");
            // An old session must be rejected even with a matching block timestamp.
            captured.requested_at = out.ticket.first;
            const auto wrong_session = worker.process(out.ticket, captured);
            require(wrong_session.fault && std::strcmp(wrong_session.fault, "stale") == 0, "wrong session");
        }
        if (scenario == "deferred" && at + 1 == event) {
            deferred = out.ticket;
            captured = input;
            return;
        }
        prior = worker.process(out.ticket, input);
        available = true;
    }
};

struct Pair {
    Rig<ui::Atom, atoms3r::Board> a;
    Rig<ui::Adv, cardputer_adv::Board> b;
    std::mt19937 random{6200};
    double max_hz{}, max_output{};
    double frequency = tone, noise = 0.0002, amplitude = 0.12, phase = 0.7;
    double interferer{}, interference{};
    unsigned withdraw{}, silence_blocks = 250;
    unsigned withdraw2{}, silence2{}, flip{};
    unsigned blip{}, blip_len{};

    void step(Fault f = Fault::none, bool authorize = true) {
        a.clock(f, authorize);
        b.clock(f, authorize);
        if (flip && at == flip) {
            a.plant.transfer = -a.plant.transfer;
            b.plant.transfer = -b.plant.transfer;
        }
        require(a.guard.mode() == b.guard.mode() && a.guard.transition() == b.guard.transition() &&
                a.guard.calibrated() == b.guard.calibrated() &&
                a.out.ticket.enable == b.out.ticket.enable &&
                a.guard.estimate().valid == b.guard.estimate().valid &&
                std::strcmp(a.guard.reason(), b.guard.reason()) == 0, "board state");
        if (a.guard.estimate().valid) {
            const double diff = std::abs(a.guard.estimate().hz - b.guard.estimate().hz);
            require(diff <= 0.001, "frequency");
            max_hz = std::max(max_hz, diff);
        }
        audio::Block external;
        for (unsigned i = 0; i < block; ++i) {
            const double diff = std::abs(double(a.out.output[i]) - b.out.output[i]);
            require(diff <= 0.00001, "output");
            max_output = std::max(max_output, diff);
            const auto n = at * block + i;
            double x = amplitude * std::cos(simulation::tau * frequency * n / audio::rate + phase)
                       + (double(random()) / 4294967296.0 - 0.5) * noise;
            if (scenario == "self" && at >= event && at < event + 250) x = 0;
            if (interference && at >= calibration && at < calibration + probes)
                x += interference * std::cos(simulation::tau * interferer * n / audio::rate);
            if (withdraw && at >= withdraw && at < withdraw + silence_blocks) x = 0;
            if (withdraw2 && at >= withdraw2 && at < withdraw2 + silence2) x = 0;
            if (blip && at >= blip && at < blip + blip_len)
                x = 0.12 * std::cos(simulation::tau * frequency * n / audio::rate + 0.7) +
                    (double(random()) / 4294967296.0 - 0.5) * noise;
            if (scenario == "no_lock" && at >= verified) x = 0;
            if (scenario == "loud" && at >= enable) x += 0.14 * std::sin(simulation::tau * 1000 * n / audio::rate);
            external[i] = static_cast<float>(x);
        }
        a.sample(external, f);
        b.sample(external, f);
    }
};

void contaminated_probes() {
    // Include quarter-cycle advances per segment.
    const double quarter = double(audio::rate) / (4 * phase_blocks * block);
    for (double offset : {1.1, -1.1, quarter, -quarter, 3 * quarter, -3 * quarter, 0.25, -0.25}) {
        scenario = "nearby_" + std::to_string(offset);
        Pair p;
        p.a.plant.transfer = p.b.plant.transfer = IQ{};
        p.noise = 0;
        p.interferer = tone + offset;
        p.interference = std::abs(offset) == quarter ? 0.015 : 0.03;
        for (at = 0; at <= enable; ++at) {
            p.step();
            if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "no probe");
            if (at >= calibration + probes)
                require(p.a.guard.mode() == Mode::Locked && !p.a.guard.calibrated(),
                        "interference accepted as path");
        }
        require(!p.a.active_blocks && p.a.last < (calibration + probes) * block, "unexpected replay");
    }
}

void rejected_probes() {
    for (bool disconnected : {true, false}) {
        for (unsigned stop : {960u, 1010u, 955u, 1065u, 0u, calibration, calibration + probes}) {
            if (stop == calibration && !disconnected) continue;
            if (stop == calibration + probes && disconnected) continue;
            scenario = "bad_probe";
            Pair p;
            if (disconnected) p.a.plant.transfer = p.b.plant.transfer = IQ{};
            p.withdraw = stop;
            if (stop == 960) p.silence_blocks = 1076 - stop;
            p.noise = 0;
            const bool reboot = !disconnected && !stop;
            for (at = 0; at <= event; ++at) {
                p.step(reboot && at == 1200 ? Fault::reboot : Fault::none);
                if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "no probe");
                if (at == verified && stop == calibration + probes)
                    require(std::strcmp(p.a.guard.reason(), "background") == 0, "missed background step");
                if (at == 1199) {
                    if (reboot) require(p.a.guard.calibrated(), "missing pre-reboot model");
                    else require(p.a.guard.mode() == Mode::Locked && !p.a.guard.calibrated(),
                                 "accepted invalid probe");
                }
                if (at == enable) {
                    require(p.a.guard.estimate().valid, p.a.guard.reason());
                    require(p.a.guard.mode() == Mode::Listening && !p.a.guard.calibrated(),
                            "false calibration enabled");
                    require(std::strcmp(p.a.guard.reason(), "uncalibrated") == 0, "no enable attempt");
                }
            }
            require(!p.a.active_blocks && p.a.last < (calibration + probes) * block,
                    "unsafe calibration recovery");
        }
    }
}

void probe_withdrawal() {
    scenario = "probe_withdrawal";
    for (unsigned stop : {calibration, calibration - 1, calibration + 100}) {
        Pair p;
        p.withdraw = stop;
        for (at = 0; at <= event; ++at) {
            // Restore the source after 2 s, without a second authorization.
            p.step(Fault::none, at <= calibration + 1);
            if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "probe did not start");
            if (at >= stop + 250) {
                require(p.a.last < stop * block + 2 * audio::rate &&
                        p.b.last < stop * block + 2 * audio::rate, "V5 probe timeout or replay");
                require(!ui::active(p.a.guard.mode()), "still active");
            }
        }
        require(p.a.last >= stop * block && !p.a.active_blocks, "missing probe or unauthorized control");
        std::cout << "probe withdrawal block=" << stop << " silent_after_samples="
                  << p.a.last + 1 - stop * block << std::endl;
    }
}

void frequency_cases() {
    using roomtone::Control;
    require(Control::matches(99.6, 99.65) && Control::matches(99.65, 99.6) &&
            !Control::matches(99.6, 99.651) && !Control::matches(94.999, 95) &&
            !Control::matches(105.001, 105) && !Control::matches(100, std::numeric_limits<double>::infinity()) &&
            !Control::matches(std::numeric_limits<double>::quiet_NaN(), 100), "frequency limits");
    for (const char* test : {"boundary", "offset"}) {
        scenario = test;
        Pair p;
        p.frequency = 99.6005;
        p.noise = 0.12 * std::sqrt(0.6);
        p.random.seed(6203);
        for (at = 0; at <= event; ++at) {
            if (at == verified && scenario == "offset") p.frequency += 0.06;
            p.step();
            auto& g = p.a.guard;
            if (at == calibration) require(p.a.out.ticket.hz == 99.6, "calibration frequency");
            if (at < enable) continue;
            if (scenario == "boundary") {
                if (at == enable) require(g.estimate().hz == 99.601, "relock frequency");
                require(g.mode() == Mode::Controlling, g.reason());
                require(p.a.out.ticket.hz == 99.601, "carrier drift");
            } else {
                require(g.mode() == Mode::Listening && g.estimate().valid &&
                        std::strcmp(g.reason(), "frequency") == 0 && p.a.last < enable * block, "offset");
            }
        }
        if (scenario == "boundary") require(std::abs(p.a.out.ticket.applied) > 0.1, "no control");
    }
}

void faults() {
    std::ofstream log("faults.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "mode,fault,trigger,last_nonzero,zero,reason\n";
    for (unsigned injection : {0u, 500u, 1000u, event, 20u, 2200u, 3004u, 3030u}) {
        for (Fault f : {Fault::stop, Fault::overload, Fault::nan, Fault::gap, Fault::blocked,
                        Fault::reboot, Fault::gain, Fault::path, Fault::board, Fault::panel, Fault::stale}) {
            if (f > Fault::reboot && injection != event) continue;
            scenario = names[int(f)];
            Pair p;
            if (injection == 2200) p.withdraw = 2000;
            if (injection > event) p.withdraw = event;
            for (at = 0; at < injection; ++at)
                p.step(injection == 20 && at == 10 ? Fault::stop : Fault::none);
            const auto mode = p.a.guard.mode();
            if (injection == 2200) require(mode == Mode::Waiting, "not waiting");
            if (injection == 3004) require(mode == Mode::Withdraw, "not withdrawing");
            if (injection == 3030) require(mode == Mode::Recur, "not in window");
            const auto old = p.a.prior;
            if (ui::active(mode)) require(p.a.last >= (at - 1) * block, "no pending signal");
            p.step(f);
            if (ui::active(p.a.guard.mode()) || ui::armed(p.a.guard.mode()) || p.a.guard.mode() == Mode::Listening) {
                ++at;
                p.step();
            }
            require(p.a.guard.mode() == (f == Fault::reboot ? Mode::Muted : Mode::Locked), "no trip");
            require((at - injection) * block <= 1600 && p.a.last < at * block + unsigned(!at), "V5");
            require(!p.a.guard.calibrated(), "stale calibration");
            if (f == Fault::stop) require(std::strcmp(p.a.guard.reason(), "stop") == 0, "late stop");
            log << int(mode) << ',' << scenario << ',' << injection * block << ',';
            if (p.a.last) log << p.a.last;
            log << ',' << at * block << ',' << p.a.guard.reason() << std::endl;
            const auto last = p.a.last;
            for (unsigned j = 0; j < 20; ++j) {
                ++at;
                if (j == 1) {
                    p.a.prior = p.b.prior = old;
                    p.a.available = p.b.available = true;
                }
                p.step(Fault::none, false);
                require(p.a.last == last && !p.a.guard.calibrated(), "late replay");
            }
        }
    }
    scenario = "reset";
    for (Fault f : {Fault::stop, Fault::gap, Fault::overload, Fault::nan}) {
        Pair p;
        for (at = 0; at < 4100; ++at) {
            p.step(at == event ? f : Fault::none);
            if (at > event && at < 3350) require(p.a.guard.mode() == Mode::Locked, "not latched");
            if (at == 3350) require(p.a.guard.mode() == Mode::Muted, "reset");
            if (at > 3350) require(p.a.guard.mode() == Mode::Listening && !p.a.guard.calibrated(),
                                   "failed to resume uncalibrated listening");
            if (at > event) require(p.a.last < (event + 1) * block, "replay");
        }
        require(p.a.guard.estimate().valid && p.a.duplex.status().running && p.b.duplex.status().running,
                "did not reacquire");
    }
    for (const char* test : {"self", "loud", "deferred", "uncalibrated", "unconfirmed", "no_lock"}) {
        scenario = test;
        Pair p;
        Sample quiet_start{}, last_self{};
        for (at = 0; at < 4100; ++at) {
            p.step(scenario == "deferred" && at == event ? Fault::stop : Fault::none);
            if (scenario == "self" && p.a.guard.mode() == Mode::Withdraw && !quiet_start) {
                quiet_start = at * block;
                last_self = p.a.last;
                require(p.a.guard.snapshot().missing == event * block, "self origin");
            }
        }
        auto& g = p.a.guard;
        if (scenario == "deferred") {
            require(g.mode() == Mode::Locked && std::strcmp(g.reason(), "stop") == 0 &&
                    p.a.last == event * block - 1, "deferred worker overrode stop");
        } else if (scenario == "self") {
            // Only self sound remains: output must stop at once, the stop is
            // confirmed by a quiet raw mic, and the 2 s return is a fresh re-check.
            const auto trigger = event * block;
            const auto snap = g.snapshot();
            require(g.mode() == Mode::Controlling && snap.single && snap.events == 1 && snap.grants == 1 &&
                    quiet_start && quiet_start <= trigger + 2 * audio::rate && last_self >= trigger && last_self < quiet_start, "no re-entry");
            require(g.transition() >= (event + 250 + warmup_blocks + steady_blocks) * block &&
                    g.transition() < (event + 250 + warmup_blocks + steady_blocks + 100) * block, "recheck length");
            log << "3," << scenario << ',' << trigger << ',' << last_self << ','
                << quiet_start << ",source_lost" << '\n';
        } else if (scenario == "loud") {
            const auto trigger = enable * block;
            require(g.mode() == Mode::Locked && g.transition() > trigger &&
                    g.transition() <= trigger + 2 * audio::rate, "retreat");
            require(std::strcmp(g.reason(), "amplification") == 0 &&
                    g.transition() == trigger + 3200, g.reason());
            log << "3," << scenario << ',' << trigger << ',' << p.a.last << ','
                << g.transition() << ',' << g.reason() << std::endl;
        } else {
            require(g.mode() == (scenario == "no_lock" ? Mode::Waiting : Mode::Listening) && g.estimate().valid == (scenario != "no_lock"), "listen");
            require(g.calibrated() == (scenario == "unconfirmed" || scenario == "no_lock"), "unexpected model");
            require(!p.a.active_blocks, "replay");
        }
    }
}

// v0.3 sessions: silent arming, normal stop, 30 s recurrence (V12), continuous
// re-entry (V13), concurrent cancel, mismatch and stop while waiting.
void sessions() {
    for (bool weak : {false, true}) {
        scenario = weak ? "weak" : "late_match";
        Pair p;
        p.noise = 0;
        p.withdraw = 2000;
        p.silence_blocks = 2000;
        unsigned good = 0;
        for (at = 0; at < 5800; ++at) {
            if (at == 4000) {
                if (weak) p.amplitude = 0.011;
                else p.frequency = 100.06;
            }
            if (!weak && at == 4550) {
                p.phase += simulation::tau * 0.02 * at * block / audio::rate;
                p.frequency = 100.04;
            }
            p.step();
            if (at <= 4000) continue;
            const auto& e = p.a.guard.estimate();
            if (roomtone::qualified(e) && std::abs(e.hz - tone) <= 0.05) ++good;
            else good = 0;
            if (p.a.guard.mode() == Mode::Controlling) {
                require(good >= steady_blocks, "premature match");
                break;
            }
            require(p.a.guard.mode() == Mode::Waiting && !p.a.active_blocks, "unsafe recheck");
        }
        require(at < 5800, "stable candidate never captured");
    }
    std::ofstream log("sessions.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "case,gap_blocks,events,grants,trigger,last_nonzero,first_output_after,final_mode,transition,reason\n";
    struct Case { const char* name; unsigned gap; bool continuous, arm, cancel, mismatch, estop, blip; };
    const Case cases[] = {
        {"single_299", 3738, false, true, false, false, false, false},
        {"single_300", 3750, false, true, false, false, false, false},
        {"single_301", 3763, false, true, false, false, false, false},
        {"single_blip", 4000, false, true, false, false, false, true},
        {"continuous_short", 250, true, true, false, false, false, false},
        {"continuous_301", 3763, true, true, false, false, false, false},
        {"continuous_long", 5000, true, true, false, false, false, false},
        {"cancel", 100, true, true, true, false, false, false},
        {"mismatch", 3738, false, true, false, true, false, false},
        {"estop_wait", 3738, false, true, false, false, true, false},
        {"unarmed", 3738, false, false, false, false, false, false},
    };
    constexpr unsigned quiet_at = 2000, back = enable + 7501, stop = back + 1200, cancel_at = stop + 200;
    for (const auto& c : cases) {
        scenario = c.name;
        Pair p;
        p.withdraw = quiet_at;
        p.silence_blocks = back - quiet_at;
        p.withdraw2 = stop;
        p.silence2 = c.mismatch ? 0 : c.gap;
        p.flip = c.mismatch ? stop : 0;
        if (c.blip) p.blip = stop + 3749, p.blip_len = 3;
        const unsigned end = stop + c.gap + steady_blocks + 200;
        Sample last_before = 0, first_after = 0;
        bool stopped = false;
        const char* reason = "none";
        for (at = 0; at < end; ++at) {
            p.a.continuous = p.b.continuous = c.continuous;
            if (at == cancel_at && c.cancel) p.a.command = p.b.command = Command::Cancel;
            p.step(at == back + 100 && c.estop ? Fault::stop : Fault::none, c.arm);
            auto& g = p.a.guard;
            auto& h = p.b.guard;
            require(g.snapshot().events == h.snapshot().events && g.snapshot().grants == h.snapshot().grants &&
                    g.snapshot().missing == h.snapshot().missing && g.snapshot().candidate == h.snapshot().candidate &&
                    g.snapshot().steady == h.snapshot().steady, "board snapshot");
            if (at == enable && c.arm) {
                require(g.mode() == Mode::Waiting && std::strcmp(g.reason(), "wait") == 0, "armed while quiet");
                require(!p.a.active_blocks && !p.b.active_blocks, "output before capture");
            }
            if (at == back + 1 && c.arm) require(g.mode() == Mode::Waiting && g.snapshot().candidate == back * block, "candidate");
            if (at == back + steady_blocks + 150 && c.arm && !c.estop) {
                require(g.mode() == Mode::Controlling && g.transition() >= (back + steady_blocks) * block &&
                    g.transition() < (back + steady_blocks + 150) * block, "first re-check");
                require(p.a.last >= (back + steady_blocks) * block, "no ramp after re-check");
            }
            if (c.estop && at == back + 101) require(g.mode() == Mode::Locked && std::strcmp(g.reason(), "stop") == 0, "estop");
            if (at >= enable && at < back && c.arm)
                require(g.mode() == Mode::Waiting && !p.a.active_blocks && !p.b.active_blocks, "60s silent wait");
            if (g.transition() == at * block) reason = g.reason();
            if (g.mode() == Mode::Withdraw && !stopped) {
                stopped = true;
                last_before = p.a.last;
                require(p.b.last == last_before && last_before < (stop + 250) * block && last_before >= stop * block,
                        "normal stop did not zero at once");
                require(g.snapshot().missing == stop * block, "first missing");
            }
            if (at == stop + 3751 && c.gap >= 3750 && !c.blip && !c.continuous && c.arm)
                require(g.mode() == Mode::Listening && std::strcmp(g.reason(), "expired") == 0, "deadline");
            if (stopped && !first_after && p.a.last > last_before) {
                for (unsigned j = 0; j < block; ++j)
                    if (p.a.out.output[j]) { first_after = at * block + j; break; }
            }
            if (stopped && at < stop + c.gap && p.a.last != last_before) require(false, "output during silence");
            if (at == cancel_at && c.cancel) require(std::strcmp(g.reason(), "cancel") == 0, "cancel lost");
            if (c.cancel && at > cancel_at && (p.a.last != last_before || g.mode() != Mode::Listening)) require(false, "cancel");
        }
        auto& g = p.a.guard;
        const auto s = g.snapshot();
        if (!c.arm) {
            const auto report = g.summary();
            require(report.events >= 2 && report.total > 0 && report.evicted && report.count == 16 &&
                    !p.a.active_blocks && !p.b.active_blocks && report.total == p.b.guard.summary().total, "listen history");
        }
        if (c.mismatch) {
            require(g.mode() == Mode::Locked && g.transition() > stop * block && !g.calibrated() &&
                    p.a.last < g.transition() && s.events == 1, g.reason());
            last_before = p.a.last;
        }
        else if (c.estop) require(g.mode() == Mode::Locked && !p.a.active_blocks && s.events == 0 && s.grants == 1, "estop");
        else if (!c.arm) require(g.mode() == Mode::Listening && p.a.last == 0 && s.events == 0 && s.grants == 0, "unarmed");
        else if (c.cancel) require(g.mode() == Mode::Listening &&
                                 s.events == 1 && s.grants == 1 && !first_after, "cancel");
        else if (c.continuous || c.gap == 3738)
            require(g.mode() == Mode::Controlling && s.events == (c.continuous ? 2u : 1u) && s.grants == 1 &&
                    first_after >= (stop + c.gap + steady_blocks) * block,
                    c.continuous ? "continuous re-entry" : "crossing re-check");
        else require(g.mode() == Mode::Listening && s.events == 1 &&
                         s.grants == 1 && !first_after, "expire");
        log << c.name << ',' << c.gap << ',' << s.events << ',' << s.grants << ','
            << (c.estop ? back + 100 : c.cancel ? cancel_at : stop) * block << ','
            << last_before << ',' << first_after << ',' << int(g.mode()) << ',' << g.transition() << ',' << reason << '\n';
    }
}

void summary_controls() {
    scenario = "summary_controls";
    for (unsigned trigger : {0u, 1u}) {
        Guard<ui::Adv> g;
        Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
        Dispatch d{};
        if (trigger) g.tick(0, s, nullptr, d);
        s.failure = audio::Reason::timeout;
        g.tick(trigger * block, s, nullptr, d);
        require(g.mode() == Mode::Locked && g.summary().drops == 1 && g.summary().faults == 1,
                "self-test first drop");
    }
    for (bool manual : {true, false}) {
        Guard<ui::Adv> g;
        Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
        s.ready = true;
        Result r{};
        Dispatch d{};
        for (at = 0; at <= 126; ++at) {
            s.key = at == 30 ? 169 : at == 31 ? 41 : at == 65 ? 195 : at == 66 ? 67 :
                    at == 80 ? 163 : at == 81 ? 35 : 0;
            s.stop = manual && at == 75;
            if (!manual && at == 75) s.failure = audio::Reason::timeout;
            else s.failure = audio::Reason::none;
            g.tick(at * block, s, &r, d);
            s.displayed = d.draw ? d.frame.revision : 0;
            r.session = d.ticket.session;
            r.first = d.ticket.first;
            r.estimate.valid = true;
            r.estimate.hz = 100;
            r.power = 0.01;
            if (at == 64) require(g.summary().total == 64*block, "missing history");
            if (at == 65) require(g.summary().total == block && g.summary().count == 1, "clear");
            require(g.mode() == (at < 75 ? Mode::Listening : Mode::Locked) && !g.snapshot().grants &&
                    d.output == audio::Block{}, "summary changed mode or output");
            if (at == 126) require(d.draw && d.frame.choice == ui::Choice::History &&
                std::strstr(ui::render(d.frame).lines, manual ? "Drop 0 Fault 0" : "Drop 1 Fault 1"), "locked history");
        }
    }
}

void permissions() {
    using namespace diagnostics;
    scenario = "permissions";
    at = 0;
    Events e;
    e.mounted = true;
    e.show = true;
    Offers jobs;
    ui::Text text;
    auto run = [&] {
        roomtone_diagnostics(at++ * block, {}, e, jobs);
        e.record = Record::None;
        e.reboot = false;
        e.sd = e.display = {};
    };
    run();
    require(!jobs.recording && !jobs.sd.id, "default recording");
    require(roomtone_screen(jobs.display, text) &&
            std::string(text.lines) == "90-110 Hz\nunknown\nBattery unknown", "missing values");
    const auto old_screen = jobs.display;
    e.show = false;
    run();
    require(!roomtone_screen(old_screen, text), "screen off");
    e.display = {old_screen.id, false};
    for (int battery : {0, 100, 101}) {
        e.show = true;
        e.battery = battery;
        run();
        const auto value = battery > 100 ? "unknown" : std::to_string(battery) + "%";
        require(roomtone_screen(jobs.display, text) &&
                std::string(text.lines) == "90-110 Hz\nunknown\nBattery " + value, "battery");
        e.display = {jobs.display.id, true};
        e.show = false;
        run();
    }
    for (int revoke : {0, 1, 2}) {
        e.record = Record::Start;
        run();
        auto stale = jobs.sd;
        require(stale.id && jobs.recording, "manual start");
        e.reboot = revoke == 1;
        e.removed = revoke == 2;
        e.record = revoke ? Record::Start : Record::Stop;
        run();
        e.removed = false;
        require(!jobs.recording && !jobs.sd.id && !roomtone_summary(stale, text), "revoke");
        at += 125;
        run();
        require(!jobs.recording && !jobs.sd.id, "automatic resume");
        e.record = Record::Start;
        run();
        require(jobs.recording && !jobs.sd.id, "overlapping writes");
        e.sd = {stale.id, false};
        run();
        at += 125;
        run();
        auto fresh = jobs.sd;
        e.sd = {stale.id, false};
        run();
        require(jobs.recording && !roomtone_summary(stale, text) && roomtone_summary(fresh, text) &&
                std::string(text.lines) == "1,0,0\n", "late completion or relative time");
        e.sd = {fresh.id, true};
        e.record = Record::Stop;
        run();
    }
}

void diagnostic_faults() {
    using namespace diagnostics;
    constexpr unsigned start = event - 375;
    std::ofstream log("diagnostics.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "case,block,mode,recording,sd_drops,display_drops,written,last_nonzero\n";
    for (const char* name : {"absent", "full", "slow", "removed", "screen"}) {
        scenario = name;
        Pair p;
        Events e;
        Offers jobs;
        ui::Text text;
        Summary first{};
        Screen stalled{};
        unsigned sd_base{}, display_base{};
        for (at = 0; at <= event + 20; ++at) {
            if (at >= start && scenario == "screen") p.b.signals.displayed = 0;
            p.step(at == event ? Fault::stop : Fault::none);
            e.reboot = !at;
            e.show = at >= start;
            e.mounted = scenario != "absent" && !(scenario == "removed" && at == start + 25);
            e.record = at == start ? Record::Start : Record::None;
            auto& g = p.b.guard;
            roomtone_diagnostics(at * block, snapshot(g.mode(), g.estimate()), e, jobs);
            e.display = e.sd = {};
            if (at < start) {
                sd_base = jobs.sd_drops;
                display_base = jobs.display_drops;
                require(!jobs.recording && !jobs.sd.id && !jobs.display.id, "unsolicited jobs");
                continue;
            }
            if (at == start) {
                first = jobs.sd;
                stalled = jobs.display;
                require(bool(first.id) == (scenario != "absent") && jobs.display.id, "initial jobs");
            }
            if (jobs.display.id && scenario != "screen") {
                require(roomtone_screen(jobs.display, text), "display");
                e.display = {jobs.display.id, true};
            }
            if (jobs.sd.id) {
                if (scenario == "screen") {
                    require(roomtone_summary(jobs.sd, text), "write");
                    if (at == event) require(std::string(text.lines) == "3,0,4\n", "locked row");
                    e.sd = {jobs.sd.id, true};
                } else {
                    require(at == start, "retry or backlog");
                    if (scenario == "full") e.sd = {jobs.sd.id, false};
                }
            }
            if (at == start + 26 && scenario == "removed") {
                require(!roomtone_summary(first, text), "remounted stale write");
                e.sd = {first.id, true};
            }
            if (at == start + 125) {
                if (scenario == "slow") require(!roomtone_summary(first, text), "expired summary");
                if (scenario == "screen") require(!roomtone_screen(stalled, text), "expired screen");
            }
            if (at < event) {
                require(g.mode() == Mode::Controlling && p.b.last == (at + 1) * block - 1 &&
                        p.b.bus.written == at, "diagnostics interrupted audio");
            } else {
                require(g.mode() == Mode::Locked && g.transition() == event * block &&
                        p.b.last == event * block - 1 && p.b.bus.written == event - 1 &&
                        std::strcmp(g.reason(), "stop") == 0, "diagnostics delayed stop");
                require(jobs.recording == (scenario == "slow" || scenario == "screen"), "authorization");
                require(jobs.sd_drops - sd_base == (scenario == "slow" ? 4u : scenario == "screen" ? 0u : 1u)
                        && jobs.display_drops - display_base == (scenario == "screen" ? 4u : 0u), "drop count");
            }
            log << name << ',' << at << ',' << int(g.mode()) << ',' << jobs.recording << ','
                << jobs.sd_drops - sd_base << ',' << jobs.display_drops - display_base << ','
                << p.b.bus.written << ',' << p.b.last << '\n';
        }
        e.reboot = true;
        e.sd = {first.id, false};
        e.display = {stalled.id, false};
        roomtone_diagnostics(at * block, {}, e, jobs);
    }
}

void stress() {
    using namespace diagnostics;
    scenario = "stress";
    Pair p;
    std::ofstream log("timeline.csv");
    Events e;
    Offers jobs;
    unsigned rows{}, frames{};
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "first,mode,calibrated,locked,transition,reason,hz,amplitude,max_hz_diff,max_sample_diff\n";
    for (at = 0; at <= duration; ++at) {
        p.step();
        auto& g = p.a.guard;
        e.reboot = !at;
        e.show = e.mounted = true;
        e.battery = 73;
        e.record = at == 1 ? Record::Start : Record::None;
        roomtone_diagnostics(at * block, snapshot(p.b.guard.mode(), p.b.guard.estimate()), e, jobs);
        e.display = e.sd = {};
        ui::Text text;
        if (jobs.display.id) {
            require(roomtone_screen(jobs.display, text), "render");
            if (at > event) require(jobs.display.bands[5] == 9 &&
                std::string(text.lines).find("Battery 73%") != std::string::npos, "spectrum");
            e.display = {jobs.display.id, true};
            ++frames;
        }
        if (jobs.sd.id) {
            const auto expected = std::to_string(rows) + "," + (g.estimate().valid ? "1000" : "0") +
                "," + std::to_string(int(g.mode())) + "\n";
            require(roomtone_summary(jobs.sd, text) && text.lines == expected, "summary fields");
            e.sd = {jobs.sd.id, true};
            ++rows;
        }
        if (at >= enable) require(g.mode() == Mode::Controlling, g.reason());
        if (at > event) require(std::abs(p.a.out.ticket.applied) > 0.1, "empty replay");
        log << at * block << ',' << int(g.mode()) << ',' << g.calibrated() << ',' << g.estimate().valid
            << ',' << g.transition() << ',' << g.reason() << ',' << g.estimate().hz << ','
            << std::abs(p.a.out.ticket.applied) << ',' << p.max_hz << ',' << p.max_output << '\n';
    }
    require(p.a.bus.written == duration && p.b.bus.written == duration, "drop");
    require(rows == 1800 && frames == 1800, "diagnostic cadence");
    require(p.a.probe_blocks == probes && p.a.active_blocks == duration - enable + 1, "duration");
    require(!p.a.prior.fault && !p.b.prior.fault, "last result");
    std::cout << "V8 blocks/board=" << duration << " samples=" << duration * block
              << " max_hz_diff=" << p.max_hz << " max_sample_diff=" << p.max_output << std::endl;
}
} // namespace

int main() {
    try {
        contaminated_probes();
        rejected_probes();
        probe_withdrawal();
        frequency_cases();
        faults();
        test_trends();
        summary_controls();
        std::cout << "V15 trends=" << sizeof(ui::Trends) << " frame=" << sizeof(ui::Frame) << std::endl;
        sessions();
        permissions();
        diagnostic_faults();
        stress();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
