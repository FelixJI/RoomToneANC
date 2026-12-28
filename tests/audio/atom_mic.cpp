#include "../../tools/bench/atom_mic/main/session.h"
#include "../../tools/bench/atom_mic/main/diag.h"
#include <cstring>
#include <cassert>

struct Fake {
    audio::Block input{};
    unsigned writes = 0;
    bool gap = false, clean = true, stopped = false, cleared = false;
    bool ready = true, overflow = false, can_stop = true;
    bool overflowed() const { return overflow; }
    bool open(uint64_t generation) { return ready && generation == 1; }
    audio::Completion read() {
        return {1, writes + unsigned(gap), &input, audio::Reason::none};
    }
    audio::Reason write(const audio::Block& data) {
        assert(data == audio::Block{});
        ++writes;
        return audio::Reason::none;
    }
    void release(const audio::Block*) {}
    bool disable() { stopped = true; return can_stop; }
    bool clear() { assert(stopped); cleared = true; return clean; }
};

struct SimClock {
    std::uint32_t tick;
    unsigned late, missed;
    unsigned calls{};
    std::uint32_t now() const { return tick; }
    bool delay_until(std::uint32_t& next, unsigned period) {
        assert(period == 8);
        next += period;
        ++calls;
        tick = next + (calls == late ? 1u : 0u);
        return calls != missed;
    }
};

void deadlines() {
    auto check = [](std::uint32_t start, unsigned wake_late, unsigned missed, unsigned expected) {
        Fake bus;
        bus.input[1] = .3f;
        mic::Cadence<SimClock> wait{{start,wake_late,missed}};
        const auto r = mic::collect<800,mic::hum_settle>(bus, []{return false;}, wait,
            [](unsigned, const audio::Block&){});
        assert(r.received == expected && bus.cleared);
        if (wake_late || missed)
            assert(r.result == mic::Result::fault && r.reason == audio::Reason::timeout);
        else assert(r.result == mic::Result::complete);
    };
    check(13,800,0,800);
    check(13,1,0,1);
    check(13,0,799,799);
    check(UINT32_MAX-7,0,0,800);
    check(UINT32_MAX-7,1,0,1);
}

struct Checked : Fake {
    inline static unsigned committed{};
    audio::Reason write_checked(const audio::Block& data, const audio::Permit* p,
                                const std::atomic<unsigned>&) {
        ++committed;
        assert(!p && data == audio::Block{});
        return audio::Reason::none;
    }
};

void reject_output() {
    mic::ZeroOnly<Checked> bus;
    std::atomic<unsigned> epoch{0};
    const audio::Permit active{1,0,1000,true,0};
    assert(bus.write_checked({}, &active, epoch) == audio::Reason::invalid);
    assert(bus.write_checked({.001f}, nullptr, epoch) == audio::Reason::invalid);
    assert(Checked::committed == 0);
    assert(bus.write_checked({}, nullptr, epoch) == audio::Reason::none);
    assert(Checked::committed == 1);
}

// One failed mute write must prevent the first RX/TX enable, even when
// the other bus operations would succeed.
struct Registers {
    unsigned address{}, fail_at{};
    unsigned value[256]{};
    bool attach(int, unsigned addr) { address = addr; return true; }
    bool write(unsigned reg, unsigned data) {
        value[reg] = data;
        return !fail_at || reg != fail_at;
    }
    bool set(unsigned reg, unsigned data) { return write(reg,data); }
    void wait_reset() {}
};

void mute_before_start() {
    Registers amp, adc;
    assert(mic::MutedBoard::prepare(0,amp,adc));
    assert(amp.address == 0x43 && adc.address == 0x18);
    assert(adc.value[0x31] == 0x60 && adc.value[0x32] == 0);
    assert(adc.value[0x12] == 2 && adc.value[0x13] == 0x40);
    for (unsigned reg : {0x31,0x32,0x12,0x13}) {
        adc.fail_at = reg;
        assert(!mic::MutedBoard::prepare(0,amp,adc));
    }
    adc.fail_at = 0;
    amp.fail_at = 5;
    adc.address = 0;
    assert(!mic::MutedBoard::prepare(0,amp,adc) && !adc.address);
}

struct Channel {
    bool ready = true;
    unsigned attempts{};
    bool enable() { ++attempts; return ready; }
};
struct Device {
    unsigned pending{}, value{2}, polls{}, writes{};
    bool readable = true;
    bool write(unsigned reg, unsigned x) {
        assert(reg == 0x0d && x == 1);
        return ++writes == 1;
    }
    bool read(unsigned reg, std::uint8_t& x) {
        assert(reg == 0x0d && writes == 1);
        x = std::uint8_t(++polls <= pending ? 1 : value);
        return readable;
    }
};

void qualify() {
    Channel rx, tx;
    auto check = [&](unsigned pending, unsigned value, bool readable, bool ok, unsigned polls) {
        Device codec{pending,value,0,0,readable};
        unsigned delays = 0;
        assert(mic::clocked(rx,tx,codec,[&]{ ++delays; },[]{return false;}) == ok);
        assert(codec.writes == (polls ? 1u : 0u) && codec.polls == polls);
        assert(delays == (polls ? polls-1 : 0));
    };
    check(0,2,true,true,1);
    check(2,2,true,true,3);
    check(3,2,true,false,3);
    check(0,2,false,false,1);
    for (unsigned v = 0; v < 256; ++v)
        if (v != 1 && v != 2) check(0,v,true,false,1);
    Channel first, second;
    Device blocked;
    mic::StopLatch cancel;
    cancel.note();
    auto stop = [&] { return cancel.active(false); };
    assert(!mic::clocked(first,second,blocked,[]{},stop));
    assert(!first.attempts && !second.attempts && !blocked.writes);
    cancel.begin_poll();
    assert(!stop() && cancel.active(true));
    auto after_rx = [&]{ return first.attempts != 0; };
    assert(!mic::clocked(first,second,blocked,[]{},after_rx));
    assert(first.attempts == 1 && !second.attempts && !blocked.writes);
    tx.ready = false;
    check(0,2,true,false,0);
}

int main() {
    mute_before_start();
    deadlines();
    reject_output();
    qualify();
    diag::Trace vmid;
    vmid.record("read", 0, 0x18, 0x0d, 1, 1);
    assert(!vmid.failure && !vmid.vmid_polls);
    vmid.clocked = true;
    vmid.record("read", 0, 0x18, 0x0d, 1, 1);
    vmid.record("read", 0, 0x18, 0x0d, 1, 2);
    assert(!vmid.failure && vmid.vmid_polls == 2 && vmid.expected == 2);
    diag::Trace stuck;
    stuck.clocked = true;
    for (unsigned i = 0; i < 3; ++i) stuck.record("read", 0, 0x18, 0x0d, 1, 1);
    assert(stuck.failure && stuck.actual == 1 && stuck.expected == 2);
    diag::Trace mismatch;
    mismatch.record("write", 0, 0x43, 5, 0);
    assert(mismatch.record("read", 0, 0x43, 5, mismatch.expected, 1) == 0);
    assert(!std::strcmp(mismatch.failure, "READBACK_MISMATCH"));
    assert(mismatch.record("later", -1) == -1);
    assert(mismatch.step == 2 && mismatch.address == 0x43 && mismatch.reg == 5 &&
           mismatch.expected == 0 && mismatch.actual == 1 && mismatch.error == 0);
    diag::Trace timeout;
    timeout.record("read", 263, 0x18, 0x31, 0x60, 0);
    assert(!std::strcmp(timeout.failure, "read") && timeout.actual == -1 && timeout.error == 263);
    diag::Trace enable;
    enable.record("RX_ENABLE", 0);
    enable.record("TX_ENABLE", -1);
    assert(!std::strcmp(enable.failure, "TX_ENABLE") && enable.address == -1);
    using mic::Result;
    auto go = [](Fake& bus, unsigned limit = 400, bool on_time = true) {
        auto report = mic::run(bus, [&]{ return bus.writes >= limit; }, [&]{ return on_time; });
        assert(report.received == bus.writes);
        assert(bus.cleared == (limit != 0));
        return report.result;
    };
    Fake ok;
    ok.input[1] = 0.25f;
    assert(go(ok) == Result::complete && ok.writes == 375);
    Fake flat, held, cancel, gap, late, cleanup, clipped;
    flat.input.fill(0.125f);
    assert(go(flat) == Result::flat);
    assert(go(held, 0) == Result::aborted && !held.stopped);
    assert(go(cancel, 5) == Result::aborted && cancel.writes == 5);
    gap.gap = true;
    assert(go(gap) == Result::fault && !gap.writes);
    assert(go(late, 400, false) == Result::fault && !late.writes);
    cleanup.clean = false;
    assert(go(cleanup, 1) == Result::cleanup);
    clipped.input[0] = -1;
    assert(go(clipped) == Result::fault && !clipped.writes);

    Fake init, disabled, rail, end, timed, overrun, missed, settling;
    init.ready = false;
    assert(go(init) == Result::fault && !init.writes);
    disabled.can_stop = false;
    const auto failed = mic::run(disabled, []{ return false; }, []{ return true; });
    assert(failed.result == Result::cleanup && failed.reason == audio::Reason::cleanup);
    rail.input[2] = 32767.f/32768;
    assert(go(rail) == Result::fault && rail.writes == 1);
    end.input[2] = .4f;
    assert(go(end, mic::blocks) == Result::aborted);

    auto collect = [](Fake& bus, auto wait) {
        bus.input[1] = .12f;
        return mic::collect<55, mic::hum_settle>(bus, []{ return false; }, wait,
            [&](unsigned n, const audio::Block&) {
                if (n == 49) bus.input.fill(0);
            });
    };
    assert(collect(settling, []{ return true; }).result == Result::flat);
    const auto delay = collect(timed, [&]{ return timed.writes < 55; });
    assert(delay.received == 55 && delay.result == Result::fault && delay.reason == audio::Reason::timeout);
    const auto late_gap = collect(overrun, [&]{ overrun.overflow = overrun.writes == 55; return true; });
    assert(late_gap.result == Result::fault && late_gap.reason == audio::Reason::gap);
    bool cancel_after_wait = false;
    const auto cancelled = mic::run(missed, [&]{ return cancel_after_wait; }, [&]{
        // Stop requested between the final observation and the deadline.
        if (missed.writes == mic::blocks) cancel_after_wait = true;
        return true;
    });
    assert(cancelled.result == Result::aborted && missed.cleared);
}
