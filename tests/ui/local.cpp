// Host replay of the local panel exchange: real Guard, Worker, Input, Screen.
#include "../../firmware/runtime/runtime.h"
#include "../../firmware/ui/local.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

using namespace ui;
using runtime::Signals;
using local::Stamp;

struct Rig {
    local::Exchange x;
    local::Screen screen;
    local::Input input{x, true};
    runtime::Guard<Adv> guard;
    runtime::Worker worker;
    Sample now = 0;
    Stamp us = 1000, completed = 0;
    unsigned sequence = 0, draws = 0;
    runtime::Result result{};
    decltype(runtime::Ticket{}.session) session{};
    // Keyboard task: stamp every byte with the shared microsecond clock.
    void key(int raw, Stamp at = 0) { us += 20; x.keys.push(std::uint8_t(raw), at ? at : Stamp(us)); }
    void resync() { us += 20; x.resync(true); }
    // Display task: copy, render, complete, then acknowledge.
    bool draw(bool complete = true) {
        Frame frame{};
        if (!screen.take(frame)) return false;
        (void)render(frame, frame.sampled);
        if (complete) { us += 50; completed = Stamp(us); screen.displayed(frame.revision, completed); }
        return true;
    }
    Signals tick(bool display = true, bool ready = false) {
        Signals s{{runtime::Board::Adv, 1, audio::rate, 1, 1, 0}};
        if (polling) x.beat(true);  // keyboard task keeps polling
        const auto t = input.take(now, screen);
        s.panel_ok = t.panel_ok; s.key = t.key; s.high = t.high; s.displayed = t.displayed; s.ready = ready;
        runtime::Dispatch out{};
        guard.tick(now, s, &result, out);
        if (out.draw) { screen.offer(out.frame); input.offered(out.frame.revision); lit = out.frame.lit; }
        if (display && draw()) ++draws;
        now += 128;
        us += 8000;
        // Only active sessions count, from block zero, like the scheduler.
        if (out.ticket.mode != Mode::Muted && out.ticket.mode != Mode::Locked) {
            if (out.ticket.session != session) { session = out.ticket.session; sequence = 0; }
            runtime::Input in{};
            in.session = out.ticket.session; in.requested_at = out.ticket.first;
            in.sequence = sequence++; in.first = in.sequence * 128;
            for (unsigned i = 0; tone && i < 128; ++i)
                in.mic[i] = float(0.12 * std::cos(6.283185307 * 100 * double(in.first + i) / audio::rate + 0.7));
            result = worker.process(out.ticket, in);
        }
        return s;
    }
    void settle() { const auto before = draws; while (draws == before) tick(); }
    Mode press(int raw) { key(128 + raw); tick(); key(raw); return tick(), guard.mode(); }
    bool tone = false;
    bool lit = true, polling = true;
    void trust(int untrusted = 67) {  // 68 release ticks from a resync; some may have elapsed
        for (int i = 0; i < untrusted; ++i) assert(!tick().panel_ok);
        assert(tick().panel_ok);
    }
    void boot() {
        assert(!tick().panel_ok && guard.mode() == Mode::Locked && guard.reason() == std::string("panel"));
        key(128 + 21);  // held through boot: dropped, released before any reset
        resync();
        key(21);
        trust();
        assert(guard.mode() == Mode::Locked);
        assert(press(21) == Mode::Locked);
        settle();
        assert(press(67) == Mode::Muted);
    }
};

int main() {
    Rig r;
    r.boot();
    r.us += 0x80000000u;  // fresh keys more than 36 minutes after boot
    r.tone = true;
    for (int i = 0; i < 3; ++i) r.tick(false, true);
    assert(r.guard.mode() == Mode::Listening);
    for (int i = 0; i < 2000 && !r.guard.estimate().valid; ++i) r.tick(false, true);
    assert(r.guard.estimate().valid);
    std::cout << "boot: untrusted until resync, held key dropped, reset -> Muted -> Listening -> locked\n";

    // A queued Enter older than the completed draw never confirms.
    assert(r.press(11) == Mode::Listening);
    r.settle();
    r.key(128 + 51, Stamp(r.completed - 1));
    assert(!r.tick().key); // queued recording request predates draw
    r.key(51); r.tick();
    r.key(128 + 51, Stamp(r.completed + 1));
    assert(r.tick().key == 128 + 51);
    r.key(51); r.tick();
    r.key(128 + 67, Stamp(r.completed - 1));
    r.tick();
    assert(r.guard.mode() == Mode::Listening);
    r.key(0x43); r.tick();
    r.key(128 + 67, Stamp(r.completed + 1));
    assert(r.tick().key == 128 + 67 && r.guard.mode() == Mode::Calibrating);
    std::cout << "stale Enter dropped, fresh Enter -> Calibrating\n";

    // Esc behind a full ring is served next tick, not 64 ticks later.
    for (int i = 0; i < 64; ++i) r.key(128 + 7);
    assert(!r.x.keys.lost());
    r.key(128 + 1);
    const Sample at = r.now;
    r.tick(false);
    assert(r.guard.mode() == Mode::Locked && r.guard.transition() == at && r.guard.reason() == std::string("stop"));
    r.key(1);
    std::cout << "Esc bypasses 64 queued events: Locked@" << at << "\n";
    // Overflow latches; reset only after a new self-test and release phase.
    r.key(128 + 7);
    assert(!r.guard.summary().faults);
    assert(r.x.keys.lost() && !r.tick().panel_ok && r.guard.reason() == std::string("panel"));
    assert(r.guard.summary().faults == 1 && !r.guard.summary().drops);
    r.resync();
    r.trust();
    assert(r.press(21) == Mode::Locked);
    r.settle();
    assert(r.press(67) == Mode::Muted);
    r.tone = false;
    for (int i = 0; i < 3; ++i) r.tick(false, true);
    // Blocked or unacknowledged display: a selection never confirms.
    assert(r.press(15) == Mode::Listening && r.press(67) == Mode::Listening);
    r.press(15);
    for (int i = 0; i < 70 && !r.draw(false); ++i) r.tick(false);
    assert(r.press(67) == Mode::Listening);
    // Dark needs its own drawn menu; the next key only wakes.
    assert(r.press(25) == Mode::Listening);
    r.settle();
    assert(!r.lit);
    assert(r.press(67) == Mode::Listening);
    r.settle();
    assert(r.lit);
    assert(r.press(15) == Mode::Listening);
    r.settle();
    assert(r.lit);
    std::cout << "blocked/lost receipt: no confirm; dark then wake\n";

    // A fault repaired inside one tick still locks; a stalled poll drops old
    // FIFO content and needs the release phase again.
    r.x.fail();
    r.resync();
    assert(!r.tick().panel_ok && r.guard.mode() == Mode::Locked && r.guard.reason() == std::string("panel"));
    r.trust(66);  // the release phase started in that tick
    assert(r.press(21) == Mode::Locked);
    r.settle();
    assert(r.press(67) == Mode::Muted);
    r.polling = false;
    r.now += 1281;
    const Sample stalled = r.now;
    assert(!r.tick().panel_ok && r.guard.transition() == stalled && r.guard.reason() == std::string("panel"));
    r.key(128 + 67);  // queued while the poll was dead
    r.polling = true;
    r.trust();
    assert(r.guard.mode() == Mode::Locked && r.guard.reason() == std::string("panel"));
    assert(r.press(67) == Mode::Locked);  // the queued Enter reset nothing
    assert(r.press(21) == Mode::Locked);
    r.settle();
    assert(r.press(67) == Mode::Muted);
    std::cout << "fault within a tick, stalled poll -> Locked(panel), release phase again\n";

    // Atom: a held button at boot, then a frozen low level, never stand in
    // for a measured hold; trust returns only after a high level is seen.
    local::Exchange ax;
    local::Screen as;
    local::Input atom{ax, false};
    runtime::Guard<Atom> ag;
    runtime::Dispatch out{};
    Signals asig{{runtime::Board::Atom, 1, audio::rate, 1, 1, 0}};
    auto poll = [&](Sample n) {
        const auto t = atom.take(n, as);
        asig.panel_ok = t.panel_ok; asig.key = 0; asig.high = t.high; asig.displayed = 0;
        ag.tick(n, asig, nullptr, out);
    };
    poll(0);
    assert(!asig.panel_ok && ag.mode() == Mode::Locked);
    ax.resync(false);  // held at boot
    poll(128);
    assert(!asig.panel_ok);
    for (Sample n = 256; n <= 1024; n += 128) { ax.beat(false); poll(n); }
    assert(!asig.panel_ok && ag.mode() == Mode::Locked);
    ax.beat(true);
    poll(1152);
    assert(asig.panel_ok);
    Frame frame{};
    frame.lit = true;
    frame.revision = 9;
    as.offer(frame);
    assert(as.take(frame));
    as.displayed(9, 1);
    ax.beat(false);
    assert(!atom.take(1280, as).displayed);  // press preceded draw receipt
    poll(1280);
    for (Sample n = 1408; n <= 1920; n += 128) { poll(n); assert(asig.panel_ok); }
    poll(2048);
    assert(!asig.panel_ok && ag.transition() == 2048 && ag.reason() == std::string("panel"));
    ax.beat(false);  // polling resumes, level still frozen low
    poll(2816);
    assert(!asig.panel_ok);
    ax.beat(true);
    poll(2944);
    assert(atom.take(2944, as).displayed == 9);
    assert(asig.panel_ok && ag.mode() == Mode::Locked);
    std::cout << "Atom held at boot and frozen low: Locked@2048, trusted again only after a high level\n";
}
