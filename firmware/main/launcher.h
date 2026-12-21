#pragma once
#if !ROOMTONE_LAUNCHER
#error "ADV Launcher only"
#endif
#include "../runtime/runtime.h"
#include <new>
#include <atomic>

namespace launcher {
enum class Phase { Release, Running, Stopping, Manual, Failed };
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
    View view() const {
        const auto phase = phase_.load();
        const char* message = phase == Phase::Manual ? "Restart manually\nLauncher: Enter"
            : phase == Phase::Failed ? "Cleanup failed\nStay muted"
            : phase == Phase::Stopping ? "Stopping"
            : phase == Phase::Release ? "Release keys" : "";
        return {phase, phase == Phase::Running, phase != Phase::Running, message};
    }

    void tick(runtime::Guard<ui::Adv>& guard, ui::Sample now, runtime::Signals s,
              const runtime::Result* completed, runtime::Dispatch& out) {
        if (phase_ == Phase::Stopping || phase_ == Phase::Manual || phase_ == Phase::Failed) {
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
            guard.mode() != ui::Mode::Locked && !s.reboot) s.stop = true;
        if (esc) s.stop = true;
        guard.tick(now, s, completed, out);
        if (out.draw) last_draw_ = now;
        if (out.exit_requested) phase_ = Phase::Stopping;
    }

    template<class Backend>
    bool finish(runtime::Worker& worker, Backend backend, Cleanup hooks) {
        if (phase_ != Phase::Stopping) return false;
        phase_ = Phase::Failed;
        if (!hooks.quiesce || !hooks.quiesce() || users_.load()) return false;
        worker.~Worker();
        new (&worker) runtime::Worker{};
        audio::Snapshot snap{};
        const bool stopped = backend(audio::Action::reset, snap);
        const bool clear = stopped && snap.status.digital_clear && !snap.status.running && snap.frame &&
                           snap.frame->input == audio::Block{} && snap.frame->output == audio::Block{};
        if (!clear || !hooks.release_peripherals || !hooks.release_peripherals()) return false;
        phase_ = Phase::Manual;
        return true;
    }
};
} // namespace launcher
