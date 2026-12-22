#include "../../firmware/main/local_proof.h"
#include "../../firmware/main/audio_start.h"
#if ROOMTONE_LAUNCHER
#include "../../firmware/main/launcher.h"
#endif
#include <cassert>
#include <iostream>
#include <string>

namespace {
unsigned verified{};
unsigned path(unsigned) { return verified; }
bool idle() { return true; }
bool held() { return false; }

struct Rig {
    local::Proof proof;
    ui::local::Screen screen;
    ui::local::Exchange exchange;
    ui::local::Input input;
    bool adv;
    std::uint8_t count{}, status{}, failed_register{};
    cardputer_adv::Fifo fifo() const {
        return cardputer_adv::recheck([&](std::uint8_t reg, std::uint8_t& value) {
            value = reg == 0x03 ? count : status;
            return reg != failed_register;
        });
    }
    ui::Sample now{};
    ui::Frame frame{};

    explicit Rig(bool keyboard) : input(exchange, keyboard), adv(keyboard) {
        proof.start();
        exchange.resync(true);
    }
    void poll(bool high = true, bool (*matrix)() = idle) {
        auto started = proof.begin_poll();
        if (adv && !proof.matrix(started, matrix, *this, exchange)) {
            exchange.resync(true); // even immediate repair must leave a fault edge
            return;
        }
        exchange.beat(high);
        if (!adv) proof.button(started, high);
    }
    runtime::Signals read(local::Proof::Provider provider = path, bool failed = false) {
        runtime::Signals s{{adv ? runtime::Board::Adv : runtime::Board::Atom, 1, audio::rate, 1, 1, 0}};
        proof.path(s, provider);
        proof.apply(s, now, input, exchange, screen, failed);
        now += 128;
        return s;
    }
    void publish(ui::Mode mode, unsigned revision = 0, bool lit = true) {
        runtime::Dispatch out{};
        out.ticket.mode = mode;
        if (revision) {
            out.draw = true;
            out.frame.revision = revision;
            out.frame.sampled = now;
            out.frame.lit = lit;
        }
        proof.publish(out, input, screen);
        if (revision) assert(screen.take(frame));
    }
    void settle() {
        for (int i = 0; i < 68; ++i) {
            poll();
            assert(!read().ready);
        }
    }
};

void common(bool adv) {
    Rig r(adv);
    r.settle();
    verified = r.proof.round();
    r.poll();
    assert(!r.read().ready); // no display
    r.publish(ui::Mode::Muted, 1);
    assert(!r.read().ready); // rendering has only begun
    r.screen.finish(false, 10);
    r.screen.finish(true, 11); // duplicate cannot repair a failed draw
    assert(!r.read().ready);
    r.publish(ui::Mode::Muted, 2, false);
    r.screen.finish(true, 20);
    r.poll();
    assert(!r.read().ready);
    r.publish(ui::Mode::Muted, 3);
    r.screen.finish(true, 30);
    assert(!r.read(nullptr).ready);
    verified = 0;
    assert(!r.read().ready);
    verified = r.proof.round();
    auto prior = r.read();
    assert(prior.ready);
    r.proof.apply(prior, r.now, r.input, r.exchange, r.screen, false);
    assert(!prior.ready); // reusing Signals cannot replay the consumed path check
    r.publish(ui::Mode::Muted, 4);
    r.poll();
    assert(!r.read().ready); // previous revision still in mailbox
    r.screen.finish(true, 40);
    assert(r.read().ready);
    r.publish(ui::Mode::Listening);
    r.poll();
    assert(r.read().ready);
    assert(r.read(nullptr).stop);
    r.publish(ui::Mode::Locked, 5);
    r.poll();
    r.publish(ui::Mode::Muted); // confirmed reset, even without a new frame
    r.screen.finish(true, 50);
    const auto reset = r.read();
    assert(!reset.ready && !reset.displayed);
    r.poll();
    assert(!r.read().displayed); // completion after reset belongs to old round
    r.publish(ui::Mode::Muted, 5);
    r.screen.finish(true, 60);
    assert(!r.read().ready); // stale path
    verified = r.proof.round();
    assert(r.read().ready);
    r.now = r.frame.sampled + 16000;
    r.poll();
    const auto expired = r.read();
    assert(!expired.ready && !expired.displayed && !expired.panel_ok);

    r.publish(ui::Mode::Muted, 6);
    r.screen.finish(true, 70);
    r.poll();
    verified = r.proof.round();
    assert(r.read().ready);
    if (adv) assert(r.exchange.keys.push(ui::local::Keys::esc, 80));
    else r.poll(false);
    const auto stop = r.read(nullptr, true);
    assert(!stop.panel_ok && !stop.ready && !stop.displayed);
    assert(adv ? stop.key == ui::local::Keys::esc : !stop.high);
}

void stale_selection(bool adv) {
    Rig r(adv);
    r.settle();
    r.publish(ui::Mode::Locked, 7);
    r.screen.finish(true, 30);
    r.poll();
    assert(r.read().displayed == 7);
    r.now = r.frame.sampled + 16000;
    r.poll();
    assert(!r.read().panel_ok);
    r.poll();
    assert(!r.read().displayed);
    if (adv) assert(r.exchange.keys.push(ui::local::Keys::enter, 50));
    else r.poll(false);
    auto attempted = r.read();
    assert(adv ? !attempted.key : (!attempted.high && !attempted.panel_ok));
}

void matrix() {
    Rig r(true);
    r.settle();
    const auto previous = r.proof.begin_poll();
    r.proof.restart();
    verified = r.proof.round();
    r.publish(ui::Mode::Muted, 1);
    r.screen.finish(true, 10);
    r.proof.matrix(previous, idle, r, r.exchange);
    assert(!r.read().ready);
    r.poll(true, nullptr);
    assert(!r.read().ready);
    r.poll(true, held);
    assert(!r.read().ready);
    r.count = 1;
    r.poll();
    assert(!r.read().ready);
    r.count = 0;
    r.poll();
    assert(r.exchange.keys.push(128+21, 20) && r.exchange.keys.push(21, 21));
    auto queued = r.read();
    assert(!queued.ready && !queued.key);
#if ROOMTONE_LAUNCHER
    assert(!queued.keys_released);
#endif
    assert(!r.read().ready);
    r.poll();
    auto clear = r.read();
    assert(clear.ready);
#if ROOMTONE_LAUNCHER
    assert(clear.keys_released && clear.path_verified);
#endif
    r.exchange.fail();
    r.exchange.resync(true);
    assert(!r.read().ready);
}

struct Integrated : Rig {
    runtime::Guard<ui::Adv> guard;
    runtime::AudioStart owner;
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle lifecycle;
#endif
    unsigned starts{}, resets{};
    bool permitted = true;
    runtime::Result result{};
    runtime::Dispatch out{};
    Integrated() : Rig(true) {
        settle();
        now = 0; // Guard starts after the keyboard release sequence
        verified = 0;
        assert(tick() == ui::Mode::Muted && out.draw);
    }
    ui::Mode tick(std::uint8_t raw = 0) {
        if (raw) assert(exchange.keys.push(raw, unsigned(now + 1)));
        poll();
        const auto at = now;
        auto s = read();
        auto gated = s;
        runtime::StartEvidence evidence{guard.snapshot().session, permitted, true};
#if ROOMTONE_LAUNCHER
        if (!lifecycle.view().accept_commands || !s.path_verified) evidence = {};
#endif
        if (!s.ready || !s.panel_ok) evidence = {};
        const auto epoch = [] { return 1u; };
        owner.gate(guard.snapshot(), evidence, epoch(), gated);
#if ROOMTONE_LAUNCHER
        lifecycle.tick(guard, at, gated, &result, out);
#else
        guard.tick(at, gated, &result, out);
#endif
        if ((guard.mode() == ui::Mode::Muted || guard.mode() == ui::Mode::Locked) &&
            !owner.request_after_guard(guard, s, out, evidence, epoch())) owner.cancel();
        audio::Frame silence{};
        auto backend = [&](audio::Action action, const audio::Permit& permit,
                           const audio::Block&, audio::Snapshot& snap) {
            assert(action == audio::Action::start || action == audio::Action::reset);
            starts += action == audio::Action::start;
            resets += action == audio::Action::reset;
            snap.frame = &silence;
            snap.status.session = permit.session;
            snap.status.running = action == audio::Action::start;
            return true;
        };
#if ROOMTONE_LAUNCHER
        lifecycle.service_audio(owner, backend, epoch);
#else
        owner.service(backend, epoch);
#endif
        proof.publish(out, input, screen);
        if (out.draw) {
            assert(screen.take(frame));
            screen.finish(true, unsigned(at + 1));
        }
        result.session = out.ticket.session;
        result.first = at;
        return guard.mode();
    }
};

void dark_before_refresh() {
    Integrated r;
    assert(r.tick(128 + 25) == ui::Mode::Muted); // ADV 5
    verified = r.proof.round();
    assert(r.tick(25) == ui::Mode::Muted);
    assert(r.tick() == ui::Mode::Muted && !r.out.draw && !r.starts);
    assert(r.tick(128 + 5) == ui::Mode::Muted); // wake before next frame
    assert(r.tick(5) == ui::Mode::Muted);
    do { assert(r.tick() == ui::Mode::Muted && !r.starts); } while (!r.out.draw);
    assert(r.frame.lit && r.tick() == ui::Mode::Muted && r.starts == 1);
    assert(r.tick() == ui::Mode::Listening && r.starts == 1);
    r.permitted = false;
    assert(r.tick() == ui::Mode::Locked && r.resets == 1 && r.starts == 1);
}

void fifo_fault(std::uint8_t failed_register, std::uint8_t count, std::uint8_t status) {
    Integrated r;
    verified = r.proof.round();
    assert(r.tick() == ui::Mode::Muted && r.starts == 1);
    assert(r.tick() == ui::Mode::Listening);
    r.count = 1; // normal new event after draining
    assert(r.tick() == ui::Mode::Listening);
    r.count = 0;
    r.status = 1;
    assert(r.tick() == ui::Mode::Listening);
    r.failed_register = failed_register;
    r.count = count;
    r.status = status;
    assert(r.tick() == ui::Mode::Locked);
    assert(std::string(r.guard.reason()) == "panel");
    assert(r.out.output == audio::Block{});
}

void button() {
    Rig r(false);
    verified = r.proof.round();
    r.publish(ui::Mode::Muted, 1);
    r.screen.finish(true, 10);
    r.poll(false);
    auto low = r.read();
    assert(!low.high && !low.ready && !low.displayed);
    r.poll(true, nullptr); // no matrix provider on Atom
    assert(r.read().ready);
    r.publish(ui::Mode::Listening, 2);
    r.screen.finish(true, 20);
    r.poll(false);
    low = r.read();
    assert(!low.high && !low.displayed && low.ready);
    r.poll();
    assert(r.read().displayed == 2);
    r.now += ui::local::stale;
    assert(r.read().stop);
}
}

int main() {
    common(true);
    common(false);
    stale_selection(true);
    stale_selection(false);
    dark_before_refresh();
    fifo_fault(0x03, 0, 0);
    fifo_fault(0x02, 1, 0);
    fifo_fault(0, 1, 8);
    fifo_fault(0, 11, 0);
    matrix();
    button();
    std::cout << "ADV and Atom: release, completed draw, path round, reset and stop passed" << std::endl;
}
