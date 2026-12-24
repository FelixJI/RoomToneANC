#pragma once
#include "../../firmware/ui/local.h"
#include "../../firmware/ui/font5x7.h"
#include "../../firmware/runtime/runtime.h"
#include "../../firmware/diagnostics/diagnostics.h"
#include "../../host/plant/path.h"
#include "atoms3r.h"
#include "cardputer_adv/board.h"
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
    bool fail_open{};
    bool open(Sample g) { return !fail_open && Bus::open(g); }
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
    unsigned arm_at=enable;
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

    void queue(Fault f, bool authorize, unsigned key, bool pressed) {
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
                gesture(arm_at-250, arm_at, continuous ? 31 : 15, true);
                if (atom && continuous && at >= arm_at-200 && at < arm_at-195) signals.high = false;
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
        // Warm up the scanner before the first trusted audio block. Cold
        // startup without a successful scan is covered by tests/ui/local.cpp.
        if (!at) {
            panel.resync(true);
            for (unsigned i = 0; i < 68; ++i) {
                panel.beat(true);
                keys.take(i * block, screen);
            }
        }
        if (key) signals.key=key;
        if (pressed) signals.high=false;
        const auto stamp = ui::local::Stamp((at + 68) * 8000u);
        panel.beat(signals.high);
        if (signals.key) require(panel.keys.push(signals.key, stamp), "key overflow");
    }

    void prepare(Fault f, bool authorize) {
        queue(f, authorize, 0, false);
        const auto sample = keys.take((at + 68) * block, screen);
        signals.key = sample.key;
        signals.high = sample.high;
        signals.displayed = sample.displayed;
        signals.panel_ok = signals.panel_ok && sample.panel_ok;
    }

    void display(bool offered=false) {
        const auto stamp = ui::local::Stamp((at + 68) * 8000u);
        if (out.draw) {
            if (!offered) {
                screen.offer(out.frame);
                keys.offered(out.frame.revision);
            }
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
            if (offered || frame.lit) screen.finish(true, stamp + 1);
        }
    }

    void clock(Fault f, bool authorize) {
        prepare(f, authorize);
        const auto* done = available && f != Fault::blocked ? &prior : nullptr;
        if (scenario == "reset" && at == 3350) done = &late;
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
        display();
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

} // namespace
