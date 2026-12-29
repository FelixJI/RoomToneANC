#pragma once
#include "../audio/port.h"
#include "../ui/panel.h"
#include "../../dsp/control/control.h"
#include <type_traits>
#include <string_view>
#include <atomic>

namespace runtime {
using ui::Mode;
using ui::Sample;
using roomtone::IQ;
constexpr unsigned block = 128, settle = 13, phase_blocks = 55, probes = phase_blocks * 4;
static_assert(phase_blocks > settle && (phase_blocks - settle) % 2 == 0);
constexpr IQ polarity[] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
// Reserve at least 200 ms of the V5 deadline for stale lock information.
static_assert(probes * block <= 2 * audio::rate - audio::rate / 5);
constexpr unsigned post_probe_silence = 69;
static_assert(post_probe_silence > settle);
constexpr double level = 0.04;
// v0.3 session rules. All limits count the monotonic 16 kHz sample clock.
constexpr Sample recurrence = 480000;             // 30 s from the first missing sample
constexpr unsigned steady_blocks = 80000 / block;  // continuous re-check before ramp-in
constexpr unsigned warmup_blocks = audio::rate / block; // first 1 s spectrum
constexpr unsigned quiet_blocks = 2;               // raw mic confirmation after zeroing
constexpr double screen_level = 0.01;              // block pre-screen, about -40 dBFS
constexpr double quiet_fraction = 0.5;             // of the external amplitude at enable
enum class Board { Atom, Adv };

// External consumers may only revoke. Arming needs the local panel.
enum class Command { None, Cancel, Stop };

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

// Per-tick stop line. Assigning a button level also clears any previous cause.
// Automatic interlocks share immediate revocation, but retain the first failure.
struct StopSignal {
    enum Cause : std::uint8_t { None, Manual, Deadline, Stale, Sequence, Clock, Output, Transport };
    Cause cause;
    constexpr StopSignal(bool pressed = false) : cause(pressed ? Manual : None) {}
    constexpr operator bool() const { return cause != None; }

    void trip(Cause c) {
        if (cause == None || cause == Manual) cause = c;
    }
    const char* reason() const {
        switch (cause) {
        case Deadline: return "deadline";
        case Stale: return "stale";
        case Sequence: return "sequence";
        case Clock: return "clock";
        case Output: return "output";
        case Transport: return "transport";
        default: return "stop";
        }
    }
    bool automatic() const { return cause != None && cause != Manual; }
    bool lost_block() const {
        return cause == Deadline || cause == Stale || cause == Sequence || cause == Clock;
    }
};

struct Signals {
    Config config;
    bool ready = false;
    StopSignal stop{};
    bool reboot = false, panel_ok = true;
    bool high = true;
    std::uint8_t key = 0;
    Sample displayed = 0;
    audio::Reason failure = audio::Reason::none;
    Command command = Command::None;
    // Borrowed only for this tick. The producer can withdraw, never confirm.
    std::atomic<unsigned>* offer{};
    unsigned offer_id{};
    bool require_display{}; // integrated local input needs a current, lit receipt
    bool awaiting_release{}; // held button blocks recovery even on a healthy panel
#if ROOMTONE_LAUNCHER
    bool keys_released{}; // full matrix idle and FIFO drained
    bool path_verified{};
    bool escape() const { return key == 129; }
#endif
};

struct Ticket {
    Sample session{}, first{};
    Mode mode{};
    Config config{};
    unsigned probe_index{};
    bool enable{};
    double hz{};
    IQ applied{};
    bool release{};  // rebuild the controller: no old command, lock history or ramp
    bool closing{};  // last whole block before the single-event deadline
    double previous_hz{}; // last captured carrier for the single-event check
};

// The audio owner copies its lease before the next port call.
struct Input {
    audio::Block mic{};
    audio::Reason error{};
    Sample session{}, requested_at{}, sequence{}, first{};
    std::uint64_t applied_blocks{};  // transport counter after this tick
    bool output_denied{};            // non-zero offer refused by the permit check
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

// Integrated path. `permit` and `output` are the protection owner's value
// copies for `ticket`. The serial owner passes them straight to the transport
// in the same call that reads the frame; nothing is retained for a later block.
template<class Backend>
bool capture_output(Backend backend, audio::Action action, const Ticket& ticket,
                    const audio::Permit& permit, const audio::Block& output, Input& in) {
    audio::Snapshot snap{};
    in = {};
    in.session = ticket.session;
    in.requested_at = ticket.first;
    if (action != audio::Action::reset &&
        (!ticket.session || ticket.session != permit.session || ticket.first != permit.first ||
         permit.active != ui::active(ticket.mode) ||
         (ticket.mode == Mode::Calibrating && ticket.probe_index >= probes))) {
        in.error = audio::Reason::invalid;
        return false;
    }
    const bool ok = backend(action, permit, output, snap);
    in.applied_blocks = snap.status.applied_blocks;
    in.output_denied = snap.status.denied;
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
    const char* halt{};   // controller stop that may be a normal end: source_lost, lost_lock
    bool calibrated{};
    bool absent{};        // reconstructed external fell silent
    bool present{};       // 128-point pre-screen passed at the ticket frequency
    bool quiet{};         // raw mic below quiet_fraction of the enabled external amplitude
    bool continues{};     // no detected interruption during the boundary check
    double prefix_low_hz{}, prefix_high_hz{};  // pre-deadline interval, zero when unresolved
    Sample missing{};     // first sample of the first consecutive low reconstruction block
    double power{};
    bool output_denied{}; // transport refused a non-zero offer: lock out
    std::uint64_t applied_blocks{}; // digital feedback only, never acoustic evidence
};

class Worker {
public:
    Result process(const Ticket&, const Input&);
#ifdef ROOMTONE_HOST_ECHO_STUDY
    // Only the isolated host comparison can replace the echo prediction.
    // Return the accepted gain before Control rotates it to its carrier.
    IQ study_echo(roomtone::Control::EchoStudy& experiment) {
        control_.study = &experiment;
        return model_.h;
    }
#endif
private:
    Sample session_{}, origin_{}, next_sequence_{};
    roomtone::Control control_;
    roomtone::Projection fit_;
    IQ front_{}, first_response_{}, first_gain_{}, first_background_{}, second_background_{};
    double first_spread_{}, background_tolerance_{};
    roomtone::Calibration candidate_{}, model_{};
    double energy_{}, baseline_{}, reference_{};
    unsigned samples_{}, loud_{}, missing_run_{};
    Sample missing_first_{};
    // Independent of controller resets. Include the first pre-screen
    // block, even when rebuilding the long tracker on the following tick.
    struct Prefix {
        unsigned blocks{};
        bool last_low{}, invalid{}, closed{}, detuned{};
        std::uint8_t faint{};
        IQ previous{};
        double power{}, residual{}, sum{}, squares{}, drift_sum{};
        double tail_value{}, tail_slope{}, edge_cross{}, edge_power{};
        struct Reference {
            double primary{}, secondary{}, limit{}, secondary_limit{}, later_squares{};
            void reset(double hz);
        } calibration{}, captured{};
        unsigned later_blocks{};
        void observe(const Ticket&, const audio::Block&, IQ, double, Result&);
    } prefix_;
};

struct Dispatch {
    Ticket ticket{};
    audio::Block output{}; // Value copy. Reaches TX only via an explicit permit (#45), else offline sink.
    ui::Frame frame{};
    bool draw{};
    unsigned maintenance{};
    bool setup{}, forget{};
#if ROOMTONE_LAUNCHER
    bool exit_requested{};
#endif
};

// Read-only copy for diagnostics and later paired clients.
struct Snapshot {
    Mode mode{};
    bool single{}, calibrated{};
    Sample transition{}, missing{}, candidate{}, deadline{};
    unsigned events{}, grants{}, steady{};
    Sample session{};
    const char* reason{};
};

IQ carrier(double hz, Sample n);

// Single writer on an independent block clock. Exchange tickets/results by
// value, never wait for the worker, a display acknowledgment or a bus.
template<class Panel, bool collect = true>
class Guard {
    static constexpr bool atom = std::is_same_v<Panel, ui::Atom>;
    static constexpr Board board = atom ? Board::Atom : Board::Adv;
    Panel panel_;
    unsigned displayed_offer_{};
    ui::Trends trends_{};
    Mode mode_ = Mode::Muted;
    Config config_{};
    Sample session_ = 1, next_{}, transition_{};
    bool pending_{}, calibrated_{}, release_{};
    bool single_{}, window_match_{};
    bool saw_lock_{};  // display only, within one uninterrupted recurrence check
    static_assert(warmup_blocks <= 255);
    std::uint8_t recent_level_{}; // display only, expires after one second below the trigger
    unsigned probe_{}, drops_{}, steady_{}, run_{}, quiet_{}, tail_{};
    unsigned events_{}, grants_{};
    double hz_{}, pursuit_{};
    Sample missing_{}, candidate_{};
    const char* reason_ = "boot";
    roomtone::Estimate estimate_{};
    double power_{};

    void enter(Mode m, Sample now, const char* why) {
        mode_ = m;
        transition_ = now;
        reason_ = why;
        if (m == Mode::Muted || m == Mode::Locked) {
            ++session_;
            pending_ = calibrated_ = release_ = false;
            estimate_ = {};
            power_ = hz_ = pursuit_ = 0;
            probe_ = steady_ = run_ = quiet_ = listen_steady_ = 0;
            single_ = false;
            missing_ = candidate_ = 0;
        }
    }

    // Revoke on every trip. A late reply or an additional button press is not
    // a second loss and must not erase a failure before the next display frame.
    void lock(Sample now, const char* why, bool dropped = false) {
        if (mode_ == Mode::Locked) {
            // A real panel or transport failure can still prevent recovery
            // after a manual stop. An obsolete reply cannot.
            const std::string_view cause = why;
            if (std::string_view(reason_) != "stop" || (cause != "panel" && cause != "transport"))
                why = reason_;
        } else if (dropped) ++drops_;
        enter(Mode::Locked, now, why);
    }

    // Drop the old session's recurrence evidence. Calibration stays compatible.
    void revoke(Sample now, const char* why) {
        steady_ = run_ = quiet_ = 0;
        missing_ = candidate_ = 0;
        pursuit_ = 0;
        single_ = false;
        listen_steady_ = 0;
        release_ = calibrated_;
        enter(Mode::Listening, now, why);
    }

    const char* config_fault(const Config& c) const {
        if (c.board != board || c.format != audio::rate || !c.path || !c.revision ||
            !c.gain || c.delay < 0 || c.delay > roomtone::Control::max_delay) return "config";
        return mode_ != Mode::Muted && !(config_ == c) ? "changed" : nullptr;
    }

    ui::Event read(Sample now, const Signals& s) {
        if (s.displayed) panel_.displayed(s.displayed);
        if constexpr (atom) return panel_.poll(now, mode_, s.high);
        else return panel_.key(now, mode_, s.key);
    }

    bool compatible(double hz) const {
        return calibrated_ && roomtone::Control::matches(hz_, hz) &&
               (mode_ != Mode::Recur || roomtone::Control::matches(pursuit_, hz));
    }
    bool compatible() const { return compatible(estimate_.hz); }

    static constexpr unsigned last_recheck_block = warmup_blocks + steady_blocks + 1;

    // A single event gets one uninterrupted silent check across the
    // deadline. Later samples can only veto the pre-deadline evidence.
    bool within_window(Sample now, const Result& result) {
        const Sample deadline = missing_ + recurrence;
        if (now < deadline) return true;
        if (candidate_ >= deadline) return false;
        if (now == deadline) {
            if (!result.continues) return false;
            if (run_ > warmup_blocks && (!roomtone::qualified(estimate_) || !compatible())) return false;
            // Entire prefix, including the trigger discarded by release.
            window_match_ = compatible(result.prefix_low_hz) && compatible(result.prefix_high_hz);
            // A single unresolved block is an isolated peak. A longer
            // noisy run may finish its pending spectrum, never enable.
            return window_match_ || (run_ > 1 && !result.prefix_high_hz && !estimate_.confirmed());
        }
        if (window_match_ && !result.continues) return false;
        if (run_ <= warmup_blocks) return true;
        return run_ <= last_recheck_block &&
               roomtone::qualified(estimate_) && compatible() &&
               (window_match_ || !estimate_.confirmed());
    }

    // Count continuous qualified blocks. Any break restarts the re-check.
    void recheck() {
        if (run_ > 1 && roomtone::qualified(estimate_) && compatible()) {
            if (steady_ < steady_blocks) ++steady_;
        }
        else steady_ = 0;
        if (!run_) {
            reason_ = mode_ == Mode::Recur ? "recur" : "wait";
            return;
        }
        reason_ = estimate_.peak_pending ? "peak_check"
                : estimate_.reason && !std::strcmp(estimate_.reason, "ambiguous") ? "ambiguous"
                : calibrated_ && estimate_.valid && !compatible() ? "frequency"
                : steady_ ? "recheck" : mode_ == Mode::Recur ? "recur" : "wait";
    }

    // Display only. A rejection can last 100 ms between two 500 ms
    // frames. Remember why the current uninterrupted check is sampling
    // again, only until the next spectrum or the end of this run.
    const char* retry_{};
    void explain_wait(ui::Status& status, bool present, Mode previous) {
        const bool waiting = mode_ == Mode::Waiting || mode_ == Mode::Recur;
        if (!waiting || run_ <= 1 || status.valid || !status.candidate) retry_ = nullptr;
        // Preserve only the fact that this same wait passed the block
        // screen recently. No samples or old lock carry into a new run.
        if (!waiting) recent_level_ = 0;
        else if (run_ == 1) {
            if (recent_level_) retry_ = "retry_level";
            recent_level_ = warmup_blocks;
        } else if (!run_ && recent_level_) --recent_level_;
        // Both a trigger and revocation discard the spectrum on the
        // NEXT block. Even when expiry or cancellation already cleared
        // run_, the last observation belongs only in history.
        const bool ended = mode_ == Mode::Listening &&
                           (previous == Mode::Waiting || previous == Mode::Recur);
        if (ended || (waiting && run_ == 1)) {
            status.valid = false;
            status.candidate = !ended;
            status.summary.current = 0;
            status.hz = status.prominence_db = status.confidence = 0;
            if (!ended) status.reason = retry_ ? retry_ : "warmup";
            return;
        }
        if (!waiting || !reason_) return;
        // A long-window lock can outlive (or never pass) the current
        // 128-sample level screen. It is not a trigger for control.
        if (!present && status.candidate) {
            if (!status.valid) status.reason = estimate_.peak_pending ? "low_peaks" : "low_check";
            else status.reason = !roomtone::Control::matches(hz_, estimate_.hz) ? "low_cal" :
                                 !compatible() ? "low_event" : "low_level";
            return;
        }
        const std::string_view why = reason_;
        if (mode_ == Mode::Recur && why == "frequency") {
            status.reason = roomtone::Control::matches(hz_, estimate_.hz) ? "event_frequency" : "cal_frequency";
            return;
        }
        if (status.valid || !status.candidate || !estimate_.reason) return;
        if (why == "wait" || why == "recur")
            status.reason = estimate_.peak_pending ? "peak_check" : estimate_.reason;
        if (!run_) return;
        const std::string_view cause = status.reason;
        if (cause == "warmup") {
            if (retry_) status.reason = retry_;
        } else {
            retry_ = cause == "low_prominence" ? "retry_peak" :
                     cause == "out_of_band" ? "retry_range" :
                     cause == "unstable" ? "retry_unstable" :
                     cause == "ambiguous" ? "retry_ambiguous" : nullptr;
        }
    }

    void capture(Sample now, bool new_event) {
        pursuit_ = estimate_.hz;
        steady_ = run_ = quiet_ = 0;
        candidate_ = missing_ = 0;
        if (new_event) ++events_;
        enter(Mode::Controlling, now, "control");
    }

public:
    void maintenance_frame(Sample now, const char* message, Dispatch& out) {
        out = {};
        ui::Status status{};
        status.notice = message;
        out.draw = panel_.frame(now, status, out.frame);
        if (out.draw) out.frame.lit = true;
    }
    // Guard owner only. Publish value copies to asynchronous consumers.
    ui::Summary summary() const { return trends_.summary(); }
    ui::Point recent(unsigned age) const { return trends_.recent(age); }
    Mode mode() const { return mode_; }
    bool showing(Sample revision) const { return panel_.showing(revision); }
    bool current_selection(Sample revision) const { return panel_.current_selection(revision); }
    bool calibrated() const { return calibrated_; }
    Sample transition() const { return transition_; }
    const char* reason() const { return reason_; }
    Sample history_revision() const { return panel_.history_revision(); }
    const roomtone::Estimate& estimate() const { return estimate_; }
    Snapshot snapshot() const {
        return {mode_, single_, calibrated_, transition_, missing_, candidate_,
                missing_ ? missing_ + recurrence : 0, events_, grants_, steady_, session_, reason_};
    }

    void tick(Sample now, const Signals& s, const Result* result, Dispatch& out) {
        out = {};
        if constexpr (collect) {
            if (mode_ == Mode::Muted) trends_.clear(now, drops_);
        }
        const auto previous = mode_;
#if ROOMTONE_LAUNCHER
        if (s.reboot) {
            panel_ = {};
            grants_ = events_ = 0;
        }
#endif
        if (panel_.offered() && (!s.offer || displayed_offer_ != s.offer_id || s.command != Command::None))
            panel_.invalidate();
        const bool remote = panel_.offered();
        auto request = read(now, s).request;
        if (remote && !panel_.offered()) {
            auto expected = displayed_offer_;
            if (!s.offer->compare_exchange_strong(expected, 0) &&
                (request == ui::Request::Maintain || request == ui::Request::Enable || request == ui::Request::Continuous)) {
                request = ui::Request::None;
                panel_.invalidate(); // The withdrawn offer cannot leave a confirmation hint.
            }
        }
        if (s.offer && s.offer_id && !remote && displayed_offer_ != s.offer_id) {
            displayed_offer_ = s.offer_id;
            if (mode_ != Mode::Listening || (!(s.offer_id & 2) && !calibrated_) || request != ui::Request::None ||
                s.command != Command::None || s.key || !s.high || !panel_.offer(s.offer_id)) {
                auto expected = s.offer_id;
                s.offer->compare_exchange_strong(expected, 0);
            }
        }
#if ROOMTONE_LAUNCHER
        if (s.stop || !s.panel_ok || s.command == Command::Stop) panel_.invalidate();
#endif
        const bool late = now != next_;
        next_ = now + block;
        IQ u{};
        bool start_control = false;
        // A stop never waits for work. If the matching reply is already here,
        // keep a simultaneous failure without applying its proposal.
        const bool complete = pending_ && result && result->session == session_ && result->first == now - block;
        const char* rejected = complete ? result->fault : nullptr;
        if (complete && !rejected && result->output_denied) rejected = "output";
        // A timely quiet-check failure explains a simultaneous manual exit.
        // The block was delivered, so this mismatch does not count as a drop.
        const bool quiet_due = mode_ == Mode::Withdraw && now - transition_ > tail_ * block;
        const char* manual_exit = quiet_due && complete && !result->quiet ? "mismatch" : "stop";
        const bool failed = s.failure != audio::Reason::none;
        const bool bad_block = rejected || (pending_ && s.stop.lost_block()) ||
            (failed && s.failure != audio::Reason::initialization && s.failure != audio::Reason::cleanup);
        if (!s.panel_ok || s.stop || request == ui::Request::Stop || s.command == Command::Stop) {
            if (!s.panel_ok && !s.awaiting_release) lock(now, "panel", bad_block);
            else if (failed) lock(now, "transport", bad_block);
            else if (rejected || s.stop.automatic()) lock(now, rejected ? rejected : s.stop.reason(), bad_block);
            else {
                // Once running, a changed or invalid path is independent of
                // the user's stop. Do not infer one at startup or after lock.
                const auto fault = mode_ == Mode::Muted || mode_ == Mode::Locked ? nullptr : config_fault(s.config);
                lock(now, fault ? fault : manual_exit, bad_block);
            }
        } else if (s.reboot) enter(Mode::Muted, now, "boot");
        else if (failed) lock(now, "transport", bad_block);
        else if (late) lock(now, "clock");
        else if (mode_ == Mode::Locked) {
#if ROOMTONE_LAUNCHER
            out.exit_requested = request == ui::Request::Exit;
#endif
            if (request == ui::Request::Reset) enter(Mode::Muted, now, "reset");
        } else if (const auto fault = config_fault(s.config)) enter(Mode::Locked, now, fault);
        else if (mode_ == Mode::Muted) {
            // Input can change the selection or turn the panel off between
            // throttled frames, including during this very tick.
            if (s.ready && (!s.require_display || showing(s.displayed))) {
                config_ = s.config;
                enter(Mode::Listening, now, "listen");
            }
        } else if (!complete) lock(now, "deadline", true);
        else if (rejected) lock(now, rejected, true);
        else if (mode_ == Mode::Listening && request == ui::Request::Maintain && remote) {
            enter(Mode::Muted, now, "maintenance");
            out.maintenance = displayed_offer_;
        } else {
            estimate_ = result->estimate;
            power_ = result->power;
            calibrated_ = result->calibrated;
            const bool cancel = request == ui::Request::Cancel || s.command == Command::Cancel;
            const bool arm_single = request == ui::Request::Enable;
            const bool arm_continuous = request == ui::Request::Continuous;
            if (cancel && (ui::active(mode_) || mode_ == Mode::Withdraw)) enter(Mode::Locked, now, manual_exit);
            else if (cancel && mode_ == Mode::Listening) revoke(now, "cancel");
            else if (mode_ == Mode::Calibrating) {
                if (probe_ == probes) enter(Mode::Listening, now, "verify");
            } else if (mode_ == Mode::Controlling) {
                if (result->absent) {
                    // Normal stop candidate, backdated to the first consecutive
                    // low reconstruction block. Output is zero from the next block.
                    missing_ = result->missing ? result->missing : now - block;
                    tail_ = (unsigned(config_.delay) + block) / block;
                    release_ = true;
                    steady_ = run_ = quiet_ = 0;
                    candidate_ = 0;
                    enter(Mode::Withdraw, now, result->halt);
                } else {
                    u = result->proposal;
                    if (!calibrated_ || !estimate_.confirmed() || !(std::abs(u) <= roomtone::Control::limit + 1e-12))
                        enter(Mode::Locked, now, "invalid");
                }
            } else if (ui::armed(mode_) && cancel) {
                revoke(now, "cancel");
            } else if (mode_ == Mode::Withdraw) {
                if (quiet_due) {
                    quiet_ = result->quiet ? quiet_ + 1 : 0;
                    if (!result->quiet) enter(Mode::Locked, now, "mismatch");
                    else if (quiet_ >= quiet_blocks) {
                        steady_ = 0;
                        release_ = true;
                        reason_ = "quiet";
                        enter(single_ ? Mode::Recur : Mode::Waiting, now, "quiet");
                    } else reason_ = "quiet";
                }
            } else if (ui::armed(mode_)) {
                const Sample first = now - block;
                if (mode_ == Mode::Recur) {
                    if (result->present) {
                        if (!run_) { candidate_ = first; release_ = true; window_match_ = false; }
                        ++run_;
                        if (!within_window(now, *result)) revoke(now, "expired");
                    } else {
                        run_ = 0; candidate_ = 0;
                        if (first >= missing_ + recurrence) revoke(now, "expired");
                    }
                } else if (result->present) {
                    if (!run_) { candidate_ = first; release_ = true; }
                    ++run_;
                } else {
                    run_ = 0; candidate_ = 0;
                }
                if (mode_ != Mode::Listening) {
                    recheck();
                    // If the final confirmation and deadline coincide, the
                    // next block must still be allowed to veto before enable.
                    const bool boundary = mode_ == Mode::Recur && now == missing_ + recurrence;
                    if (!boundary && steady_ >= steady_blocks && estimate_.confirmed() && calibrated_ && compatible()) {
                        start_control = true;
                        capture(now, mode_ != Mode::Recur);
                    }
                }
            } else if (request == ui::Request::Calibrate && estimate_.confirmed()) {
                probe_ = 0;
                calibrated_ = false;
                hz_ = estimate_.hz;
                enter(Mode::Calibrating, now, "probe");
            } else if (calibrated_ && estimate_.valid && !roomtone::Control::matches(hz_, estimate_.hz)) {
                reason_ = "frequency";
            } else if ((arm_single || arm_continuous) && !calibrated_) {
                reason_ = "uncalibrated";
            } else if (arm_single || arm_continuous) {
                // Manual confirmation. Arming never sounds; a current stable lock
                // may start at once, otherwise wait silently for a fresh re-check.
                single_ = arm_single;
                steady_ = run_ = quiet_ = 0;
                candidate_ = missing_ = pursuit_ = 0;
                ++grants_;
                enter(Mode::Waiting, now, "wait");
                if (calibrated_ && estimate_.confirmed() && compatible() && result->present && listen_steady_ >= steady_blocks) {
                    start_control = true;
                    capture(now, true);
                }
            } else reason_ = estimate_.peak_pending ? "peak_check" : estimate_.reason;
            if (mode_ == Mode::Listening) {
                // Continuous qualification count allows an immediate, still confirmed arming.
                if (calibrated_ && result->present && roomtone::qualified(estimate_) && compatible()) {
                    if (listen_steady_ < steady_blocks) ++listen_steady_;
                }
                else listen_steady_ = 0;
            } else if (!start_control) listen_steady_ = 0;
        }

        if (mode_ != Mode::Listening && s.offer && s.offer_id) {
            auto expected = s.offer_id;
            s.offer->compare_exchange_strong(expected, 0);
        }
        out.setup = mode_ == Mode::Listening && request == ui::Request::Network;
        out.forget = request == ui::Request::Forget;
        pending_ = mode_ != Mode::Locked && mode_ != Mode::Muted;
        if (mode_ == Mode::Calibrating) u = polarity[probe_ / phase_blocks] * level;
        if (!ui::active(mode_)) u = {};
        const double hz = mode_ == Mode::Controlling ? pursuit_ : hz_;
        out.ticket = {session_, now, mode_, config_, probe_, start_control, hz, u, release_};
        out.ticket.closing = mode_ == Mode::Recur && now + block == missing_ + recurrence;
        if (mode_ == Mode::Recur) out.ticket.previous_hz = pursuit_;
        release_ = false;
        if (mode_ == Mode::Calibrating) ++probe_;
        if (u != IQ{}) {
            for (unsigned i = 0; i < block; ++i)
                out.output[i] = static_cast<float>(std::real(u * carrier(hz, now + i)));
        }
        ui::Status status{mode_, float(estimate_.hz), float(estimate_.prominence_db),
            float(estimate_.confidence), float(10 * std::log10(power_ + 1e-20)),
            float(std::abs(u) / roomtone::Control::limit), drops_, reason_};
        status.single = single_;
        // Only a completed quiet check carries a loss timestamp into repeat
        // waiting. Capture, cancellation and a new grant all clear it.
        status.after_quiet = mode_ == Mode::Waiting && !single_ && missing_ != 0;
        status.calibrated = calibrated_;
        status.verifying = mode_ == Mode::Listening && !calibrated_ &&
            (previous == Mode::Calibrating || (estimate_.reason && !std::strcmp(estimate_.reason, "verify")));
        status.valid = estimate_.confirmed() && mode_ != Mode::Calibrating && mode_ != Mode::Withdraw;
        status.candidate = mode_ != Mode::Calibrating && (candidate_ || roomtone::qualified(estimate_));
        status.external = previous == Mode::Controlling;
        if (mode_ == Mode::Recur && now - missing_ < recurrence)
            status.remaining = unsigned((recurrence - (now - missing_) + audio::rate - 1) / audio::rate);
        // A revoked peak needs five more seconds (PeakCheck::refill).
        // It took at least five seconds to confirm it, so both cannot
        // fit in one six-second check. Ignore the old lock on a trigger.
        if (mode_ != Mode::Recur || run_ <= 1) saw_lock_ = false;
        else if (status.valid) saw_lock_ = true;
        // Enable cannot occur on the boundary itself. A matching
        // prefix still needs at least one more block and enough time
        // to finish the uninterrupted count before the guard expires.
        if (mode_ == Mode::Recur && !status.remaining && run_ && window_match_) {
            const bool late = (saw_lock_ && estimate_.peak_pending) || run_ >= last_recheck_block ||
                              steady_blocks - steady_ > last_recheck_block - run_;
            status.deadline_check = late ? ui::DeadlineCheck::Late : ui::DeadlineCheck::Checking;
        }
        if constexpr (collect) {
            const bool clear = mode_ == Mode::Muted || (mode_ == Mode::Listening && request == ui::Request::Clear);
            if (clear) trends_.clear(now, drops_);
            if (mode_ != Mode::Muted) {
                const bool checking = status.candidate && !status.verifying &&
                    (mode_ == Mode::Listening || mode_ == Mode::Waiting || mode_ == Mode::Recur);
                const auto peak = status.valid ? ui::PeakState::Confirmed :
                                  checking ? ui::PeakState::Candidate : ui::PeakState::None;
                trends_.update(now, peak, status.hz, status.relative_db, status.external, drops_,
                               mode_ == Mode::Locked, reason_ && std::strcmp(reason_, "stop") == 0);
            }
            status.summary = trends_.summary();
            if constexpr (!atom) status.age = panel_.age();
            status.past = trends_.recent(status.age);
        }
        explain_wait(status, complete && result->present, previous);
        // Bind the display to this check, after discarding any stale lock.
        const auto source = ui::comparison(status);
        if (source == ui::Reference::Calibration) status.reference_hz = float(hz_);
        if (source == ui::Reference::Previous) status.reference_hz = float(pursuit_);
        out.draw = panel_.frame(now, status, out.frame);
    }

private:
    unsigned listen_steady_{};
};
}  // namespace runtime
