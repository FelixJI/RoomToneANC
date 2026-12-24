#pragma once
#if !ROOMTONE_LAUNCHER
#error "ADV Launcher only"
#endif
#include "audio_start.h"
#include <new>
#include <atomic>

namespace launcher {
enum class Phase { Release, Running, Stopping, Draining, Manual, Failed };

// External board evidence is necessary: an empty FIFO cannot prove that
// a key held since before startup has been released.
struct Startup {
    bool matrix_idle, fifo_empty, path_verified;
    void apply(runtime::Signals& s) const {
        s.keys_released = s.panel_ok && !s.key && matrix_idle && fifo_empty;
        s.path_verified = path_verified;
        s.ready = s.panel_ok && path_verified;
    }
};

// A timeout leaves the live owners and all storage intact. Only the
// lifecycle owner can reap tasks, never a client or a protection tick.
template<class Owners>
bool retire(Owners& owners) {
    owners.revoke_all();
    for (unsigned i=0; i<2000 && !owners.idle(); ++i) owners.wait_tick();
    if (!owners.idle()) return false;
    owners.join_all();
    return true;
}
struct View {
    Phase phase;
    bool accept_commands;
    bool revoke;
    const char* prompt;
};

// Only the owner may finish, after stopping submissions and joining workers.
// The hook must drain stale tickets and revoke remote sessions before returning.
struct Cleanup {
    bool (*quiesce)();
    bool (*release_peripherals)();
    bool (*notice)(const char*){};
};

class Lifecycle {
    std::atomic<Phase> phase_{Phase::Release};
    std::atomic<unsigned> users_{0};
    ui::Sample last_draw_{};
public:
    struct Lease {
        Lifecycle& owner;
        explicit Lease(Lifecycle& app) : owner(app) { ++owner.users_; }
        ~Lease() { --owner.users_; }
        Lease(const Lease&) = delete;
    };
    void failed() { phase_=Phase::Failed; }
    static View describe(Phase phase) {
        const char* message = phase == Phase::Manual ? "Restart manually\nLauncher: Enter"
            : phase == Phase::Failed ? "Cleanup failed\nStay muted\nCheck USB recovery"
            : (phase == Phase::Stopping || phase == Phase::Draining) ? "Stopping"
            : phase == Phase::Release ? "Release keys" : "";
        return {phase, phase == Phase::Running, phase != Phase::Running, message};
    }

    View view() const { return describe(phase_.load()); }

    template<class Backend, class Epoch>
    void service_audio(runtime::AudioStart& owner, Backend backend, Epoch epoch) {
        Lease lease(*this);
        const auto state = view();
        // A held key can keep Release active indefinitely after reboot.
        // Drain cancelled audio under this lease without admitting an open.
        if (state.accept_commands || state.phase == Phase::Release)
            owner.service(backend, epoch, state.accept_commands);
    }

    void tick(runtime::Guard<ui::Adv>& guard, ui::Sample now, runtime::Signals s,
              const runtime::Result* completed, runtime::Dispatch& out) {
        if (phase_ != Phase::Release && phase_ != Phase::Running) {
            out = {};
            out.ticket.mode = ui::Mode::Locked;
            if (now - last_draw_ >= 8000) {
                out.frame.status.mode = ui::Mode::Locked;
                out.frame.status.notice = view().prompt;
                out.frame.lit = true;
                out.frame.sampled = last_draw_ = now;
                out.draw = true;
            }
            return;
        }
        const bool esc = s.key == 129;
        if (s.reboot) phase_ = Phase::Release;
        if (phase_ == Phase::Release) {
            const bool idle = s.keys_released && !s.key && s.panel_ok && !s.reboot;
            s.key = 0;
            s.ready = false;
            s.displayed = 0;
            if (idle) phase_ = Phase::Running;
        }
        // Boot and path evidence are volatile. Losing either never arms sound.
        s.ready = s.ready && s.path_verified;
        if (!s.path_verified && guard.mode() != ui::Mode::Muted &&
            guard.mode() != ui::Mode::Locked && !s.reboot) s.stop.trip(runtime::StopSignal::Output);
        if (esc && !s.stop) s.stop = true;
        guard.tick(now, s, completed, out);
        if (out.draw) last_draw_ = now;
        if (out.exit_requested) phase_ = Phase::Stopping;
    }

    template<class Backend>
    bool finish(runtime::Worker& worker, Backend backend, Cleanup hooks) {
        auto expected=Phase::Stopping;
        if (!phase_.compare_exchange_strong(expected,Phase::Draining)) return false;
        auto fail = [&] {
            phase_ = Phase::Failed;
            if (hooks.notice) hooks.notice(view().prompt);
            return false;
        };
        if (!hooks.quiesce || !hooks.quiesce() || users_.load()) return fail();
        worker.~Worker();
        new (&worker) runtime::Worker{};
        audio::Snapshot snap{};
        const bool stopped = backend(audio::Action::reset, snap);
        const bool clear = stopped && snap.status.digital_clear && !snap.status.running && snap.frame &&
                           snap.frame->input == audio::Block{} && snap.frame->output == audio::Block{};
        if (!clear || !hooks.release_peripherals || !hooks.release_peripherals() || users_.load()) return fail();
        if (hooks.notice && !hooks.notice(describe(Phase::Manual).prompt)) return fail();
        phase_ = Phase::Manual;
        return true;
    }
};
} // namespace launcher
