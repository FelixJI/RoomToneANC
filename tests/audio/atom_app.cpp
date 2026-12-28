// Replay the production meter owner without opening devices or saving audio.
#include "../../tools/bench/atom_mic/main/app.h"
#include <cassert>
#include <cstring>
#include <cstdio>

namespace {
struct Memory {
    inline static unsigned touches{};
    bool declared() const { return false; }
    bool open() { ++touches; return false; }
    history::Fetch read(unsigned, history::Words&) { ++touches; return history::Fetch::error; }
    bool write(unsigned, const history::Words&) { ++touches; return false; }
    bool commit() { ++touches; return false; }
};

struct Store {
    inline static bool unreadable{}, fail_commit{};
    inline static unsigned opens{}, writes{};
    inline static history::Words records[history::slots]{};
    bool declared() const { return true; }
    bool open() { ++opens; return !unreadable; }
    history::Fetch read(unsigned slot, history::Words& value) {
        value = records[slot];
        return value[0] ? history::Fetch::found : history::Fetch::empty;
    }
    bool write(unsigned slot, const history::Words& value) {
        ++writes;
        records[slot] = value;
        return true;
    }
    bool commit() { return !fail_commit; }
};

struct Display {
    meter::Page page{};
    unsigned paints{}, steps{}, fail_on{}, fail_step{};
    const unsigned* received{};
    bool blanked{}, clear_on_blank{};
    bool show(const meter::Page& p) {
        unsigned rows = 0;
        ++paints;
        if (!p.paint([&](unsigned y, const std::uint16_t*, unsigned width) {
            assert(y == rows++ && width == 128);
            return paints != fail_on || y != 80;
        })) return false;
        assert(rows == 128);
        page = p;
        if (is(3, "MEASURING")) steps = 0;
        return true;
    }
    bool progress(unsigned index) {
        assert(is(0, "OUT OFF") && is(7, "PRESS STOP"));
        assert(index == steps && index < 9 && *received == 80*(index+1));
        return ++steps != fail_step;
    }
    void blank(bool cleared) { blanked = true; clear_on_blank = cleared; }
    bool is(unsigned row, const char* s) const { return !std::strcmp(page.rows[row],s); }
};

struct Bus {
    audio::Block block{};
    unsigned opened{}, writes{}, closes{}, gap_at{};
    bool live{}, ready = true, clear_ok = true;
    double hz = 93.;
    bool open(std::uint64_t generation) {
        assert(!live && generation == 1);
        ++opened;
        writes = 0;
        live = true;
        return ready;
    }
    audio::Completion read() {
        constexpr double tau = 6.283185307179586;
        for (unsigned i = 0; i < block.size(); ++i)
            block[i] = float(.12*std::cos(tau*hz*(writes*block.size()+i)/audio::rate));
        return {1, writes + unsigned(writes+1 == gap_at), &block, audio::Reason::none};
    }
    bool overflowed() const { return false; }
    audio::Reason write(const audio::Block& out) {
        assert(live && out == audio::Block{});
        ++writes;
        return audio::Reason::none;
    }
    void release(const audio::Block*) { block.fill(0); }
    bool disable() { live = false; return true; }
    bool clear() { ++closes; return clear_ok; }
};

template<class Backend = Memory>
struct Rig {
    meter::App<Backend> owner;
    Display screen;
    Bus bus;
    Rig() { screen.received = &bus.writes; }
    unsigned cancel_at{}, late_at{};
    struct Ticks {
        unsigned late{};
        unsigned tick = 13, sleeps{};
        unsigned now() const { return tick; }
        bool delay_until(unsigned& next, unsigned period) {
            next += period;
            tick = next + (++sleeps == late ? 1u : 0u);
            return true; // Able to block, but may not run on the due tick.
        }
    };
    bool sample(bool down, unsigned times) {
        while (times--) {
            auto pressed = [&]{ return down || (bus.live && cancel_at && bus.writes == cancel_at); };
            mic::Cadence<Ticks> wait{{late_at}};
            if (!owner.poll(screen, bus, pressed, wait)) return false;
        }
        return true;
    }
    bool press(bool hold = false) {
        return sample(false,4) && sample(true,hold?50:9) && sample(false,3);
    }
    void stopped(unsigned count) {
        assert(!bus.live && bus.opened == count && bus.closes == count);
        assert(!sample(false,4) && !sample(true,12) && !sample(false,4) && bus.opened == count);
    }
};

void use_meter() {
    Rig<> r;
    auto& d = r.screen;
    assert(r.owner.start(d) && d.is(0,"ROOMTONE") && d.is(1,"RX/TX OFF") && d.is(5,"RAM ONLY"));
    assert(r.sample(true,100) && r.sample(false,100) && !r.bus.opened);
    assert(r.sample(true,2) && r.sample(false,6) && !r.bus.opened);
    assert(r.press(true) && d.is(1,"NO LOG") && r.press() && d.is(7,"TAP TEST"));
    assert(!r.bus.opened);
    assert(r.sample(false,4) && r.sample(true,10) && r.sample(false,2) && !r.bus.opened);
    assert(r.sample(false,1) && d.steps == 9 && r.bus.writes == 800);
    assert(!r.bus.live && d.is(0,"RX/TX OFF") && d.is(1,"REPEATED") && d.is(2,"1  93.00HZ"));
    assert(d.is(6,"RAM ONLY") && d.is(7,"TAP TEST"));
    r.cancel_at = 400;
    assert(r.press() && r.bus.writes == 400 && d.is(3,"CANCELLED") && d.is(5,"NOT SAVED"));
    assert(r.sample(true,100) && r.sample(false,7) && r.bus.opened == 2);
    r.cancel_at = 0;
    r.bus.hz = 100;
    assert(r.press() && d.is(2,"1 100.00HZ") && d.is(4,"3 100.00HZ") && d.steps == 9);
    assert(r.press(true) && d.is(0,"LOG1/2 OFF") && d.is(2,"1 100.00HZ"));
    assert(r.press() && d.is(0,"LOG2/2 OFF") && d.is(2,"1  93.00HZ"));
    assert(r.press() && d.is(7,"TAP TEST"));
    assert(r.press(true) && r.press(true) && d.is(7,"TAP TEST"));
    assert(r.bus.opened == 3 && r.bus.closes == 3 && !Memory::touches);
    r.late_at = 800;
    assert(r.press() && d.is(3,"TOO LATE"));
    r.late_at = 0;
    r.bus.gap_at = 456;
    assert(r.press() && d.is(3,"DATA GAP"));
    r.bus.ready = false;
    assert(r.press() && d.is(3,"INIT FAIL"));
    assert(r.press(true) && d.is(0,"LOG1/2 OFF") && !Memory::touches);
    std::puts("Boot held, bounce, 93 Hz, cancel, 100 Hz, newest first, timeout, gap, init: TX zero");
}

void faults() {
    Rig<> init, before, last, complete, fatal, both;
    init.screen.fail_on = 1;
    assert(!init.owner.start(init.screen) && init.screen.blanked);
    init.stopped(0);
    before.screen.fail_on = 2;
    assert(before.owner.start(before.screen) && !before.press() && before.screen.blanked);
    before.stopped(0);
    last.screen.fail_step = 9;
    assert(last.owner.start(last.screen) && !last.press() && last.screen.clear_on_blank && last.bus.writes == 720);
    last.stopped(1);
    complete.screen.fail_on = 3;
    assert(complete.owner.start(complete.screen) && !complete.press() && complete.screen.blanked);
    complete.stopped(1);
    fatal.bus.clear_ok = false;
    assert(fatal.owner.start(fatal.screen) && !fatal.press());
    assert(fatal.screen.is(0,"STOP FAIL") && fatal.screen.is(7,"UNPLUG USB"));
    fatal.stopped(1);
    both.bus.clear_ok = false;
    both.screen.fail_step = 4;
    assert(both.owner.start(both.screen) && !both.press());
    assert(both.screen.blanked && !both.screen.clear_on_blank);
    both.stopped(1);
    assert(!Memory::touches);
}

void persistence() {
    Rig<Store> first, reboot, broken;
    assert(first.owner.start(first.screen) && first.screen.is(5,"LOCAL LOG"));
    assert(!Store::opens && !Store::writes);
    first.late_at = 800;
    assert(first.press() && first.screen.is(3,"TOO LATE") && first.screen.is(5,"NOT SAVED"));
    assert(!first.bus.live && !Store::opens && !Store::writes);
    first.late_at = 0;
    first.cancel_at = 799;
    assert(first.press() && !Store::opens && !Store::writes);
    first.cancel_at = 0;
    assert(first.press() && first.screen.is(6,"SAVED") && Store::writes == 1);
    assert(reboot.owner.start(reboot.screen) && Store::opens == 1);
    assert(reboot.press(true) && reboot.screen.is(2,"1  93.00HZ") && !reboot.bus.opened);
    assert(reboot.press(true));
    Store::fail_commit = true;
    assert(!reboot.press() && reboot.screen.is(6,"SAVE ERROR") && reboot.screen.is(7,"UNPLUG USB"));
    reboot.stopped(1);
    Store::unreadable = true;
    assert(broken.owner.start(broken.screen) && !broken.press(true) && broken.screen.is(1,"LOG ERROR"));
    broken.stopped(0);
    std::puts("No boot write, RAM only, explicit recall, failed read/commit/display/cleanup lock out retest");
}
}

int main() {
    use_meter();
    faults();
    persistence();
}
