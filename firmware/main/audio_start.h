#pragma once
#include "../runtime/runtime.h"

namespace runtime {
// Evidence is a value for one Guard session. No production source grants it.
struct StartEvidence {
    Sample session{};
    bool permitted{}, verified{};
    bool valid(Sample current) const {
        return current && current == session && permitted && verified;
    }
};

// One protection producer, one serial consumer. The producer only writes the
// request in Idle. The consumer releases it after resetting the transport.
class AudioStart {
    enum class Phase : unsigned { Idle, Pending, Running, Cancelled, Failed, Dirty };
    std::atomic<Phase> phase_{Phase::Idle};
    static_assert(std::atomic<Phase>::is_always_lock_free);
    Sample session_{}, epoch_{};
    Sample next_{}; // serial owner only
public:
    // Protection owner, only for a muted ticket after Guard checks the panel,
    // configuration, stop and clock. Repeated polls never enqueue another open.
    bool request(const Ticket& ticket, StartEvidence proof, Sample epoch) {
        if (ticket.mode != Mode::Muted || !proof.valid(ticket.session)) return false;
        const auto phase = phase_.load();
        if (phase != Phase::Idle)
            return (phase == Phase::Pending || phase == Phase::Running) &&
                   ticket.session == session_ && epoch == epoch_;
        if (ticket.session <= session_) return false;
        session_ = ticket.session;
        epoch_ = epoch;
        phase_ = Phase::Pending;
        return true;
    }

    // Use the original local signals: gate() withholds ready until the serial
    // owner has opened. Guard has now consumed the key, even on a no-draw tick.
    template<class Panel, bool collect>
    bool request_after_guard(const Guard<Panel, collect>& guard, const Signals& local,
                             const Dispatch& out, StartEvidence proof, Sample epoch) {
        if (!local.ready || !local.panel_ok || local.reboot || local.stop || out.maintenance ||
            guard.mode() != Mode::Muted || !guard.showing(local.displayed)) return false;
#if ROOMTONE_LAUNCHER
        if (!local.path_verified) return false;
#endif
        return request(out.ticket, proof, epoch);
    }

    bool ready(Sample current, StartEvidence proof, Sample epoch) const {
        return phase_ == Phase::Running && current == session_ &&
               proof.valid(current) && epoch == epoch_;
    }
    bool failed() const {
        const auto phase = phase_.load();
        return phase == Phase::Failed || phase == Phase::Dirty;
    }
    void gate(const Snapshot& guard, StartEvidence proof, Sample epoch, Signals& signals) const {
        const bool eligible = signals.ready && proof.valid(guard.session);
        signals.ready = eligible && ready(guard.session, proof, epoch);
#if ROOMTONE_LAUNCHER
        signals.ready = signals.ready && signals.path_verified;
#endif
        if ((!eligible && phase_ == Phase::Pending) ||
            (!signals.ready && (phase_ == Phase::Running ||
             (guard.mode != Mode::Muted && guard.mode != Mode::Locked)))) {
            auto cause = eligible ? StopSignal::Transport : StopSignal::Output;
#if ROOMTONE_LAUNCHER
            // Esc is allowed while muted. If it alone breaks startup idle,
            // revoke just as before without inventing a path or block failure.
            if (!eligible && guard.mode == Mode::Muted && signals.escape() && signals.displayed &&
                signals.path_verified && proof.valid(guard.session) && session_ == guard.session && epoch_ == epoch)
                cause = StopSignal::Manual;
#endif
            signals.stop.trip(cause);
        }
        if (failed()) signals.failure = audio::Reason::initialization;
    }

    // Pair with immediate transport revocation. Only the serial owner resets.
    void cancel() {
        auto phase = phase_.load();
        while (phase == Phase::Pending || phase == Phase::Running || phase == Phase::Failed) {
            if (phase_.compare_exchange_strong(phase, Phase::Cancelled)) break;
        }
    }

    // Serial loop, outside Scheduler::process. While open blocks, Guard remains
    // muted and Scheduler has no pending capture or deadline for this session.
    template<class Backend, class Epoch>
    void service(Backend backend, Epoch epoch, bool allow_start = true) {
        audio::Snapshot snap{};
        auto phase = phase_.load();
        if (phase == Phase::Pending && allow_start) {
            const audio::Permit start{session_, 0, 0, false, epoch_};
            const bool ok = epoch() == epoch_ &&
                backend(audio::Action::start, start, {}, snap) && snap.status.running &&
                snap.status.session == session_ && epoch() == epoch_;
            next_ = 0;
            if (ok && phase_.compare_exchange_strong(phase, Phase::Running)) return;
            if (phase == Phase::Pending)
                phase_.compare_exchange_strong(phase, Phase::Failed);
        } else if (phase != Phase::Cancelled) return;

        if (!backend(audio::Action::reset, {}, {}, snap) || snap.status.running ||
            !snap.status.digital_clear || !snap.frame ||
            snap.frame->input != audio::Block{} || snap.frame->output != audio::Block{}) {
            phase_ = Phase::Dirty;
            return;
        }
        phase = Phase::Cancelled;
        phase_.compare_exchange_strong(phase, Phase::Idle);
    }

    template<class Backend>
    bool capture(Backend backend, const Ticket& t, const audio::Permit& permit,
                 const audio::Block& output, Sample epoch, Input& in) {
        if (phase_ != Phase::Running || t.session != session_ ||
            t.mode == Mode::Muted || t.mode == Mode::Locked ||
            epoch != epoch_ || permit.epoch != epoch_ || (next_ && t.first != next_)) {
            in = {};
            in.error = audio::Reason::reset;
            return false;
        }
        if (!capture_output(backend, audio::Action::tick, t, permit, output, in)) {
            cancel();
            return false;
        }
        next_ = t.first + block;
        return true;
    }
};
}
