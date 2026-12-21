#pragma once
#include "../audio/port.h"
#include "../ui/panel.h"
#include "../../dsp/control/control.h"
#include <type_traits>

namespace runtime {
using ui::Mode;
using ui::Sample;
using roomtone::IQ;
constexpr unsigned block = 128, settle = 13, phase_blocks = 55, probes = phase_blocks * 4;
static_assert(phase_blocks > settle && (phase_blocks - settle) % 2 == 0);
constexpr double polarity[] = {1, -1, -1, 1};
// Reserve at least 200 ms of the V5 deadline for stale lock information.
static_assert(probes * block <= 2 * audio::rate - audio::rate / 5);
constexpr unsigned post_probe_silence = 69;
constexpr double level = 0.04;
enum class Board { Atom, Adv };

// ADC gain and format identify audio settings. Increment path on movement/input change.
struct Config {
    Board board;
    unsigned gain, format, path, revision;
    int delay;
    bool operator==(const Config& b) const {
        return board == b.board && gain == b.gain && format == b.format &&
               path == b.path && revision == b.revision && delay == b.delay;
    }
};

struct Signals {
    Config config;
    bool ready = false, stop = false, reboot = false, panel_ok = true;
    bool high = true;
    std::uint8_t key = 0;
    Sample displayed = 0;
    audio::Reason failure = audio::Reason::none;
};

struct Ticket {
    Sample session{}, first{};
    Mode mode{};
    Config config{};
    unsigned probe_index{};
    bool enable{};
    double hz{};
    IQ applied{};
};

// The audio owner copies its lease before the next port call.
struct Input {
    audio::Block mic{};
    audio::Reason error{};
    Sample session{}, requested_at{}, sequence{}, first{};
};
template<class Backend>
bool capture(Backend backend, audio::Action action, const Ticket& ticket, Input& in) {
    audio::Snapshot snap{};
    in = {};
    // Bind before the potentially blocking read, never on delivery.
    in.session = ticket.session;
    in.requested_at = ticket.first;
    const bool ok = backend(action, snap);
    if (!ok || action != audio::Action::tick || !snap.frame || !snap.status.running) {
        in.error = snap.status.reason == audio::Reason::none ? audio::Reason::reset : snap.status.reason;
        return ok && action != audio::Action::tick;
    }
    in.mic = snap.frame->input;
    in.sequence = snap.frame->sequence;
    in.first = snap.frame->first_sample;
    return true;
}

struct Result {
    Sample session{}, first{};
    roomtone::Estimate estimate{};
    IQ proposal{};
    const char* fault{};
    bool calibrated{};
    double power{};
};

class Worker {
public:
    Result process(const Ticket&, const Input&);
private:
    Sample session_{}, origin_{}, next_sequence_{};
    roomtone::Control control_;
    roomtone::Projection fit_;
    IQ front_{}, first_response_{}, first_gain_{}, first_background_{};
    double first_spread_{};
    roomtone::Calibration model_{};
    double energy_{}, baseline_{};
    unsigned samples_{}, loud_{};
};

struct Dispatch {
    Ticket ticket{};
    audio::Block output{}; // Offline sink only. Never passed to the hardware TX.
    ui::Frame frame{};
    bool draw{};
};

IQ carrier(double hz, Sample n);

// Single writer on an independent block clock. Exchange tickets/results by
// value, never wait for the worker, a display acknowledgment or a bus.
template<class Panel>
class Guard {
    static constexpr bool atom = std::is_same_v<Panel, ui::Atom>;
    static constexpr Board board = atom ? Board::Atom : Board::Adv;
    Panel panel_;
    Mode mode_ = Mode::Muted;
    Config config_{};
    Sample session_ = 1, next_{}, transition_{};
    bool pending_{}, calibrated_{};
    unsigned probe_{}, drops_{};
    double hz_{};
    const char* reason_ = "boot";
    roomtone::Estimate estimate_{};
    double power_{};

    void enter(Mode m, Sample now, const char* why) {
        mode_ = m;
        transition_ = now;
        reason_ = why;
        if (m == Mode::Muted || m == Mode::Locked) {
            ++session_;
            pending_ = calibrated_ = false;
            estimate_ = {};
            power_ = hz_ = 0;
            probe_ = 0;
        }
    }

    bool recognized(const Config& c) const {
        return c.board == board && c.format == audio::rate && c.path && c.revision &&
               c.gain && c.delay >= 0 && c.delay <= roomtone::Control::max_delay;
    }

    ui::Event read(Sample now, const Signals& s) {
        if (s.displayed) panel_.displayed(s.displayed);
        if constexpr (atom) return panel_.poll(now, mode_, s.high);
        else return panel_.key(now, mode_, s.key);
    }

public:
    Mode mode() const { return mode_; }
    bool calibrated() const { return calibrated_; }
    Sample transition() const { return transition_; }
    const char* reason() const { return reason_; }
    const roomtone::Estimate& estimate() const { return estimate_; }

    void tick(Sample now, const Signals& s, const Result* result, Dispatch& out) {
        out = {};
        const auto request = read(now, s).request;
        const bool late = now != next_;
        next_ = now + block;
        IQ u{};
        bool start_control = false;
        if (s.stop || request == ui::Request::Stop || !s.panel_ok)
            enter(Mode::Locked, now, s.panel_ok ? "stop" : "panel");
        else if (s.reboot) enter(Mode::Muted, now, "boot");
        else if (s.failure != audio::Reason::none) {
            ++drops_;
            enter(Mode::Locked, now, "transport");
        }
        else if (late) enter(Mode::Locked, now, "clock");
        else if (mode_ == Mode::Locked) {
            if (request == ui::Request::Reset) enter(Mode::Muted, now, "reset");
        } else if (!recognized(s.config)) enter(Mode::Locked, now, "config");
        else if (mode_ == Mode::Muted) {
            if (s.ready) {
                config_ = s.config;
                enter(Mode::Listening, now, "listen");
            }
        } else if (!(config_ == s.config)) enter(Mode::Locked, now, "changed");
        else if (!pending_ || !result || result->session != session_ || result->first != now - block) {
            ++drops_;
            enter(Mode::Locked, now, "deadline");
        } else if (result->fault) {
            ++drops_;
            enter(Mode::Locked, now, result->fault);
        } else {
            estimate_ = result->estimate;
            power_ = result->power;
            calibrated_ = result->calibrated;
            if (mode_ == Mode::Calibrating) {
                if (probe_ == probes) {
                    if (calibrated_) enter(Mode::Listening, now, "relock");
                    else enter(Mode::Locked, now, "calibration");
                }
            } else if (mode_ == Mode::Controlling) {
                u = result->proposal;
                if (!calibrated_ || !estimate_.valid || !(std::abs(u) <= roomtone::Control::limit + 1e-12))
                    enter(Mode::Locked, now, "invalid");
            } else if (request == ui::Request::Calibrate && estimate_.valid) {
                probe_ = 0;
                calibrated_ = false;
                hz_ = estimate_.hz;
                enter(Mode::Calibrating, now, "probe");
            } else if (calibrated_ && estimate_.valid && !roomtone::Control::matches(hz_, estimate_.hz)) {
                reason_ = "frequency";
            } else if (request == ui::Request::Enable && !calibrated_) {
                reason_ = "uncalibrated";
            } else if (request == ui::Request::Enable && calibrated_ && estimate_.valid) {
                hz_ = estimate_.hz;
                start_control = true;
                enter(Mode::Controlling, now, "control");
            } else reason_ = estimate_.reason;
        }

        pending_ = mode_ != Mode::Locked && mode_ != Mode::Muted;
        if (mode_ == Mode::Calibrating) u = polarity[probe_ / phase_blocks] * level;
        if (!ui::active(mode_)) u = {};
        out.ticket = {session_, now, mode_, config_, probe_, start_control, hz_, u};
        if (mode_ == Mode::Calibrating) ++probe_;
        if (u != IQ{}) {
            for (unsigned i = 0; i < block; ++i)
                out.output[i] = static_cast<float>(std::real(u * carrier(hz_, now + i)));
        }
        const ui::Status status{mode_, float(estimate_.hz), float(estimate_.prominence_db),
            float(estimate_.confidence), float(10 * std::log10(power_ + 1e-20)),
            float(std::abs(u) / roomtone::Control::limit), drops_, reason_};
        out.draw = panel_.frame(now, status, out.frame);
    }
};
}  // namespace runtime
