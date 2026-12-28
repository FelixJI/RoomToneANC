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

// Transient stop pulses complete before the next GPIO level sample.
enum class PressAt { none, paint, open, blocked, progress, close, checking };
struct Button {
    mic::StopLatch latch;
    PressAt pulse{};
    void during(PressAt stage) { if (stage == pulse) latch.note(); }
};

struct Display {
    Button* button{};
    meter::Page page{};
    unsigned paints{}, steps{}, fail_on{}, fail_step{};
    const unsigned* received{};
    bool blanked{}, clear_on_blank{};
    bool show(const meter::Page& p) {
        unsigned rows = 0;
        ++paints;
        if (!std::strcmp(p.rows[1],"MIC TEST")) button->during(PressAt::paint);
        if (!std::strcmp(p.rows[1],"CHECKING")) button->during(PressAt::checking);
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
        button->during(PressAt::progress);
        return ++steps != fail_step;
    }
    void blank(bool cleared) { blanked = true; clear_on_blank = cleared; }
    bool is(unsigned row, const char* s) const { return !std::strcmp(page.rows[row],s); }
};

struct Bus {
    Button* button{};
    audio::Block block{};
    unsigned opened{}, writes{}, closes{}, gap_at{};
    bool live{}, ready = true, clear_ok = true;
    double hz = 93., second{}, ratio = 1., third{};
    bool open(std::uint64_t generation) {
        assert(!live && generation == 1);
        ++opened;
        writes = 0;
        live = true;
        button->during(PressAt::open);
        button->during(PressAt::blocked);
        return ready && button->pulse != PressAt::blocked;
    }
    audio::Completion read() {
        constexpr double tau = 6.283185307179586;
        for (unsigned i = 0; i < block.size(); ++i) {
            const double t = tau*(writes*block.size()+i)/audio::rate;
            const double other = second ? ratio*std::cos(second*t) : 0.;
            const double extra = third ? .5*std::cos(third*t) : 0.;
            block[i] = float(.12*(std::cos(hz*t) + other + extra));
        }
        return {1, writes + unsigned(writes+1 == gap_at), &block, audio::Reason::none};
    }
    bool overflowed() const { return false; }
    audio::Reason write(const audio::Block& out) {
        assert(live && out == audio::Block{});
        ++writes;
        return audio::Reason::none;
    }
    void release(const audio::Block*) { block.fill(0); }
    bool disable() { button->during(PressAt::close); live = false; return true; }
    bool clear() { ++closes; return clear_ok; }
};

template<class Backend = Memory>
struct Rig {
    meter::App<Backend> owner;
    Display screen;
    Bus bus;
    Button button;
    Rig() {
        screen.received = &bus.writes;
        screen.button = bus.button = &button;
    }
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
            if (!owner.poll(screen, bus, button.latch, pressed, wait)) return false;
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
    assert(r.owner.start(d,true) && d.is(0,"ROOMTONE") && d.is(1,"RX/TX OFF") && d.is(5,"RAM ONLY"));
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

void beats() {
    Rig<Store> r;
    auto& d = r.screen;
    assert(r.owner.start(d,true));
    r.bus.second = 94;
    assert(r.press() && d.is(0,"RX/TX OFF") && d.is(1,"TWO PEAKS") && d.steps == 9);
    assert(d.is(2,"1  93.00HZ") && d.is(3,"2  94.00HZ") && d.is(4,"RISE-FALL"));
    assert(d.is(5,"1.00 SEC") && d.is(6,"SAVED") && d.is(7,"TAP TEST"));
    r.cancel_at = 799;
    assert(r.press() && d.is(3,"CANCELLED") && d.is(5,"NOT SAVED") && Store::writes == 1);
    r.cancel_at = 0;
    r.late_at = 800;
    assert(r.press() && d.is(3,"TOO LATE") && Store::writes == 1);
    r.late_at = 0;
    r.bus.second = 0;
    assert(r.press() && d.is(1,"REPEATED") && d.is(4,"3  93.00HZ"));
    r.bus.hz = 99.6;
    r.bus.second = 100;
    r.bus.ratio = .4;
    assert(r.press() && d.is(1,"UNCERTAIN") && d.is(5,"RECHECK") && d.is(6,"SAVED"));
    assert(!r.bus.live && Store::writes == 3);
    Rig<Store> reboot;
    auto& log = reboot.screen;
    assert(reboot.owner.start(log,true) && reboot.press(true));
    assert(log.is(0,"LOG1/3 OFF") && log.is(1,"UNCERTAIN") && log.is(5,"RECHECK"));
    assert(reboot.press() && log.is(0,"LOG2/3 OFF") && log.is(1,"REPEATED"));
    assert(reboot.press() && log.is(0,"LOG3/3 OFF") && log.is(1,"TWO PEAKS"));
    assert(log.is(2,"1  93.00HZ") && log.is(3,"2  94.00HZ") && log.is(5,"1.00 SEC"));
    assert(log.is(6,"HOLD BACK") && log.is(7,"TAP BACK") && !reboot.bus.opened);
    Store::opens = Store::writes = 0;
    for (auto& entry : Store::records) entry = {};
    std::puts("93/94 Hz, cancel, timeout, single retest, uncertain, reboot and mixed log: TX zero");
}

void companions() {
    Rig<Store> r;
    auto& d = r.screen;
    assert(r.owner.start(d,true));
    r.bus.second = 46.5;
    assert(r.press() && d.is(1,"ALSO 0.5X") && d.is(0,"RX/TX OFF") && d.steps == 9);
    r.bus.third = 186;
    assert(r.press() && d.is(1,"0.5X + 2X") && d.is(2,"1  93.00HZ") && d.is(3,"2  93.00HZ"));
    assert(d.is(4,"3  93.00HZ") && d.is(5,"+0.0 DB") && d.is(6,"SAVED") && d.is(7,"TAP TEST"));
    r.cancel_at = 790; // A partial third window must never be reused.
    assert(r.press() && d.is(3,"CANCELLED") && d.is(5,"NOT SAVED") && Store::writes == 2);
    r.cancel_at = 0;
    r.bus.second = 0;
    assert(r.press() && d.is(1,"ALSO 2X"));
    r.bus.gap_at = 680;
    assert(r.press() && d.is(3,"DATA GAP") && !r.bus.live && Store::writes == 3);
    r.bus.gap_at = 0;
    r.bus.third = 0;
    assert(r.press() && d.is(1,"REPEATED") && Store::writes == 4);

    Rig<Store> reboot;
    auto& log = reboot.screen;
    assert(reboot.owner.start(log,true) && reboot.press(true) && log.is(0,"LOG1/4 OFF"));
    assert(log.is(1,"REPEATED") && reboot.press() && log.is(1,"ALSO 2X"));
    assert(reboot.press() && log.is(1,"0.5X + 2X") && log.is(5,"+0.0 DB"));
    assert(reboot.press() && log.is(1,"ALSO 0.5X") && log.is(7,"TAP BACK"));
    assert(reboot.press() && log.is(7,"TAP TEST") && !reboot.bus.opened);
    Store::opens = Store::writes = 0;
    for (auto& entry : Store::records) entry = {};
    std::puts("0.5x / 2x, interrupted scans, clean retest and log replay: TX zero");
}

void faults() {
    Rig<> no_key, init, before, last, checking, complete, fatal, both;
    assert(!no_key.owner.start(no_key.screen,false) && no_key.screen.is(1,"KEY ERROR"));
    no_key.stopped(0);
    init.screen.fail_on = 1;
    assert(!init.owner.start(init.screen,true) && init.screen.blanked);
    init.stopped(0);
    before.screen.fail_on = 2;
    assert(before.owner.start(before.screen,true) && !before.press() && before.screen.blanked);
    before.stopped(0);
    last.screen.fail_step = 9;
    assert(last.owner.start(last.screen,true) && !last.press() && last.screen.clear_on_blank && last.bus.writes == 720);
    last.stopped(1);
    checking.screen.fail_on = 3;
    assert(checking.owner.start(checking.screen,true) && !checking.press() && checking.screen.blanked);
    checking.stopped(1);
    complete.screen.fail_on = 4;
    assert(complete.owner.start(complete.screen,true) && !complete.press() && complete.screen.blanked);
    complete.stopped(1);
    fatal.bus.clear_ok = false;
    assert(fatal.owner.start(fatal.screen,true) && !fatal.press());
    assert(fatal.screen.is(0,"STOP FAIL") && fatal.screen.is(7,"UNPLUG USB"));
    fatal.stopped(1);
    both.bus.clear_ok = false;
    both.screen.fail_step = 4;
    assert(both.owner.start(both.screen,true) && !both.press());
    assert(both.screen.blanked && !both.screen.clear_on_blank);
    both.stopped(1);
    assert(!Memory::touches);
}

void pulses() {
    Rig<Store> r;
    assert(r.owner.start(r.screen,true));
    for (auto at : {PressAt::paint,PressAt::open,PressAt::blocked,PressAt::progress,PressAt::close,
                    PressAt::checking}) {
        r.button.pulse = at;
        assert(r.press());
        assert(r.screen.is(3,"CANCELLED") && r.screen.is(5,"NOT SAVED") && !r.bus.live);
        assert(r.bus.opened == r.bus.closes && !Store::opens && !Store::writes);
        if (at == PressAt::paint) assert(!r.bus.opened);
        if (at == PressAt::open || at == PressAt::blocked) assert(!r.bus.writes);
        if (at == PressAt::progress) assert(r.bus.writes == 80);
    }
    r.button.pulse = PressAt::none;
    assert(r.sample(true,70) && r.sample(false,5) && !Store::writes);
    assert(r.press() && r.screen.is(6,"SAVED") && Store::writes == 1);
    Store::opens = Store::writes = 0;
    for (auto& entry : Store::records) entry = {};
    std::puts("Transient stop during draw, open, progress, close and handoff: no save, explicit retest OK");
}

void persistence() {
    Rig<Store> first, reboot, broken;
    assert(first.owner.start(first.screen,true) && first.screen.is(5,"LOCAL LOG"));
    assert(!Store::opens && !Store::writes);
    first.late_at = 800;
    assert(first.press() && first.screen.is(3,"TOO LATE") && first.screen.is(5,"NOT SAVED"));
    assert(!first.bus.live && !Store::opens && !Store::writes);
    first.late_at = 0;
    first.cancel_at = 799;
    assert(first.press() && !Store::opens && !Store::writes);
    first.cancel_at = 0;
    assert(first.press() && first.screen.is(6,"SAVED") && Store::writes == 1);
    assert(reboot.owner.start(reboot.screen,true) && Store::opens == 1);
    assert(reboot.press(true) && reboot.screen.is(2,"1  93.00HZ") && !reboot.bus.opened);
    assert(reboot.press(true));
    Store::fail_commit = true;
    assert(!reboot.press() && reboot.screen.is(6,"SAVE ERROR") && reboot.screen.is(7,"UNPLUG USB"));
    reboot.stopped(1);
    Store::unreadable = true;
    assert(broken.owner.start(broken.screen,true) && !broken.press(true) && broken.screen.is(1,"LOG ERROR"));
    broken.stopped(0);
    std::puts("No boot write, RAM only, explicit recall, failed read/commit/display/cleanup lock out retest");
}
}

int main() {
    use_meter();
    faults();
    pulses();
    beats();
    companions();
    persistence();
}
