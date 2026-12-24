#pragma once
#include "../runtime/runtime.h"
#include "../ui/local.h"
#include "../board/cardputer_adv/fifo.h"

namespace local {
// One protection owner. The key task samples round() BEFORE reading hardware.
// Providers return the round actually tested, zero on failure or while pending.
// No probe, allocation or waiting in the protection loop.
class Proof {
    std::atomic<unsigned> round_{0}, idle_{0};
    ui::Mode mode_ = ui::Mode::Muted;
    bool released_{}, drawn_{}, path_ok_{};
public:
    using Provider = unsigned (*)(unsigned);
    unsigned round() const { return round_.load(); }
    void restart() {
        released_ = drawn_ = path_ok_ = false;
        idle_ = 0;
        ++round_;
    }
    void start() {
        mode_ = ui::Mode::Muted;
        restart();
    }
    // Key owner. A new poll invalidates the previous release observation.
    unsigned begin_poll() {
        idle_ = 0;
        return round();
    }
    template<class Driver>
    bool matrix(unsigned started, bool (*released)(), Driver& driver, ui::local::Exchange& exchange) {
        const bool free = released && released();
        const auto fifo = driver.fifo();
        idle_ = free && fifo == cardputer_adv::Fifo::Empty ? started : 0;
        if (fifo != cardputer_adv::Fifo::Fault) return true;
        exchange.fail();
        return false;
    }
    void button(unsigned started, bool high) { idle_ = high ? started : 0; }

    // Before scheduler.tick: it must see path loss even with a pending job.
    void path(runtime::Signals& s, Provider provider) {
        const auto current = round();
        path_ok_ = current && provider && provider(current) == current;
        s.ready = path_ok_;
    }
    // Inside the scheduled protection tick. A release is needed once per
    // round, not on every ordinary press. Emergency input always passes.
    void apply(runtime::Signals& s, ui::Sample now, ui::local::Input& input,
               const ui::local::Exchange& exchange, const ui::local::Screen& screen,
               bool display_failed) {
        if (s.reboot) restart();
        const auto t = input.take(now, screen, round());
        s.require_display = true;
        s.key = t.key;
        s.high = t.high;
        // A locked standalone panel may still remember a previous visible
        // selection. Never let a hold/Enter confirm it during recovery.
        const bool healthy = t.panel_ok && !display_failed && (!drawn_ || t.drawn);
        s.awaiting_release = healthy && !s.high && !drawn_ && mode_ == ui::Mode::Locked;
        s.panel_ok = healthy && !s.awaiting_release;
        if (!s.panel_ok && released_) restart();
        const bool idle = s.panel_ok && !s.key && s.high && idle_ == round() &&
                          exchange.keys.empty() && !exchange.keys.lost();
        released_ = released_ || idle;
        if (!released_ && s.key != ui::local::Keys::esc && (s.key & 128)) s.key = 0;
        s.displayed = released_ && s.panel_ok ? t.displayed : 0;
        drawn_ = drawn_ || s.displayed;
        if (!drawn_ && mode_ == ui::Mode::Locked && s.key == ui::local::Keys::enter)
            s.key = 0;
        const bool active = mode_ != ui::Mode::Muted && mode_ != ui::Mode::Locked;
        const bool verified = path_ok_ && s.ready && s.panel_ok && released_ && drawn_ && t.drawn && !s.reboot;
        s.ready = verified && (active || (idle && s.displayed));
        path_ok_ = false;  // consume once, even if the caller reuses Signals
        if (active && !s.ready) s.stop.trip(runtime::StopSignal::Output);
#if ROOMTONE_LAUNCHER
        s.keys_released = idle;
        s.path_verified = verified; // Esc blocks idle, it need not invalidate the path.
#endif
    }
    void publish(const runtime::Dispatch& out, ui::local::Input& input, ui::local::Screen& screen) {
        const auto next = out.ticket.mode;
        if (next != mode_ && (next == ui::Mode::Muted || next == ui::Mode::Locked)) restart();
        mode_ = next;
        if (out.draw) {
            screen.offer(out.frame, round());
            input.offered(out.frame.revision);
        }
    }
};
}
