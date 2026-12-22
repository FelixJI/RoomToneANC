#include "../../firmware/main/local_proof.h"
#include <cassert>
#include <iostream>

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
    bool fifo_empty = true;
    bool empty() const { return fifo_empty; }
    ui::Sample now{};
    ui::Frame frame{};

    explicit Rig(bool keyboard) : input(exchange, keyboard), adv(keyboard) {
        proof.start();
        exchange.resync(true);
    }
    void poll(bool high = true, bool (*matrix)() = idle) {
        auto started = proof.begin_poll();
        exchange.beat(high);
        if (adv) proof.matrix(started, matrix, *this);
        else proof.button(started, high);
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
    r.proof.matrix(previous, idle, r);
    assert(!r.read().ready);
    r.poll(true, nullptr);
    assert(!r.read().ready);
    r.poll(true, held);
    assert(!r.read().ready);
    r.fifo_empty = false;
    r.poll();
    assert(!r.read().ready);
    r.fifo_empty = true;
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
    matrix();
    button();
    std::cout << "ADV and Atom: release, completed draw, path round, reset and stop passed" << std::endl;
}
