#include "duplex.h"
#include "atoms3r.h"
#include "cardputer_adv/board.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
#include <string>
#include <type_traits>
using namespace audio;

void zero(const Block& block) {
    assert(std::all_of(block.begin(), block.end(), [](float x) { return x == 0; }));
}

struct Registers {
    unsigned address{}, writes{}, fail_at{};
    bool attach(int, unsigned device) {
        address = device;
        return true;
    }
    std::array<unsigned, 256> reg{};
    bool write(unsigned index, unsigned value) {
        assert(address);
        if (++writes == fail_at) return false;
        reg[index] = value;
        return true;
    }
    bool set(unsigned address, unsigned value) { return write(address, value); }
    void wait_reset() { assert(reg[0] == 0x1f); }
};

struct Clock {
    bool ok = true, enabled{};
    bool enable() {
        enabled = ok;
        return enabled;
    }
};

template<class Board>
struct FakeBus {
    Clock rx, tx;
    Registers amp, adc;
    std::string trace;
    bool init_ok = true, disable_ok = true, clear_ok = true;
    bool active{}, leased{};
    std::uint64_t generation{};
    Completion next{};
    Reason write_error{};
    unsigned acquired{}, released{};

    bool open(std::uint64_t id) {
        assert(!active && !leased && !rx.enabled && !tx.enabled);
        trace += 'O';
        generation = id;
        active = true;  // even a partial init must be stopped
        return init_ok && Board::prepare(0, amp, adc) && es8311::start(rx, tx, adc);
    }
    Completion read() {
        assert(active && !leased);
        trace += 'R';
        leased = next.input != nullptr;
        if (leased) ++acquired;
        return next;
    }
    Reason write(const Block& block) {
        assert(active && leased);
        trace += 'W';
        zero(block);
        return write_error;
    }
    void release(const Block* block) {
        assert(leased && block == next.input);
        trace += 'F';
        leased = false;
        ++released;
    }
    bool disable() {
        trace += 'D';
        if (disable_ok) active = rx.enabled = tx.enabled = false;
        return disable_ok;
    }
    bool clear() {
        assert(!active && !leased);
        trace += 'C';
        return clear_ok;
    }
};

template<class Board>
void codec() {
    Registers amp, adc;
    assert(Board::prepare(0, amp, adc));
    assert(adc.address == 0x18 && adc.reg[0x31] == 0x60 && adc.reg[0x32] == 0);
    assert(adc.reg[0x14] == 0x10 && adc.reg[0x17] == 0xbf);
    if constexpr (std::is_same_v<Board, cardputer_adv::Board>) {
        assert(!amp.address && !amp.writes);
        assert(adc.reg[1] == 0xba && adc.reg[0x12] == 2 && adc.reg[0x13] == 0x40);
    } else {
        assert(amp.address == 0x43 && amp.writes && amp.reg[5] == 0);
    }
    // Fail every register transaction in turn, including the post-clock write.
    for (unsigned i = 1; i <= adc.writes + 1; ++i) {
        FakeBus<Board> bus;
        Duplex<FakeBus<Board>> port(bus);
        bus.adc.fail_at = i;
        assert(!port.start() && bus.adc.writes == i);
        assert(port.status().reason == Reason::initialization && port.status().digital_clear);
        assert(!bus.rx.enabled && !bus.tx.enabled && !port.start());
        zero(port.frame().output);
    }
}

template<class Board>
void regression() {
    static_assert(rate == 16000 && period_us == 8000);
    FakeBus<Board> bus;
    Duplex<FakeBus<Board>> port(bus);
    Block signal{};
    signal.fill(0.25f);
    auto tick = [&](std::uint64_t sequence, const Block* mic, unsigned elapsed_us) {
        bus.next = {bus.generation, sequence, mic, Reason::none, elapsed_us};
        bus.trace.clear();
        return port.tick();
    };
    auto stopped = [&](Reason reason) {
        assert(!port.status().running && port.status().reason == reason);
        assert(port.status().digital_clear == (reason != Reason::cleanup));
        zero(port.frame().input);
        zero(port.frame().output);
        assert(!port.tick());
        if (reason != Reason::reset) assert(!port.start());
        assert(port.status().reason == reason);
        assert(bus.acquired == bus.released);
    };
    auto start = [&] {
        assert(port.reset());
        assert(port.start() && !port.start());
        assert(!port.status().digital_clear);
        assert(port.status().blocks == 0 && port.status().samples == 0);
        zero(port.frame().input);
        zero(port.frame().output);
        assert(tick(0, &signal, period_us));
        assert(bus.trace == "RWF");
        assert(port.frame().input == signal);
        zero(port.frame().output);
    };

    stopped(Reason::reset);
    start();
    const auto old = bus.next;
    assert(port.reset() && port.reset());
    assert(bus.trace == "RWFDC");
    stopped(Reason::reset);
    bus.init_ok = false;
    bus.trace.clear();
    assert(!port.start() && bus.trace == "ODC");
    stopped(Reason::initialization);
    bus.init_ok = true;

    // RX armed, but the TX clock never started. No frame can escape.
    bus.tx.ok = false;
    Snapshot status{};
    assert(run_muted(port, Action::reset, status));
    bus.trace.clear();
    assert(!run_muted(port, Action::start, status) && bus.trace == "ODC");
    assert(!bus.rx.enabled && !bus.tx.enabled && status.status.digital_clear);
    zero(status.frame->output);
    stopped(Reason::initialization);
    bus.tx.ok = true;

    assert(port.reset() && port.start());
    bus.next = old;  // sequence zero still matches, generation does not
    bus.trace.clear();
    assert(!port.tick() && bus.trace == "RDFC");
    stopped(Reason::gap);
    assert(port.status().blocks == 0);
    start();
    assert(!tick(2, &signal, 0));
    stopped(Reason::gap);
    start();
    assert(!tick(0, &signal, 0));
    stopped(Reason::gap);
    start();
    assert(!tick(1, &signal, period_us + 1) && bus.trace == "RDFC");
    stopped(Reason::timeout);
    start();
    assert(!tick(1, nullptr, 0) && bus.trace == "RDC");
    stopped(Reason::disconnected);
    Block bad = signal;
    bad.back() = std::numeric_limits<float>::quiet_NaN();
    start();
    assert(!tick(1, &bad, 0));
    stopped(Reason::invalid);
    start();
    bad.back() = -1;
    assert(!tick(1, &bad, 0));
    stopped(Reason::invalid);

    start();
    bus.write_error = Reason::disconnected;
    assert(!tick(1, &signal, 0) && bus.trace == "RWDFC");
    stopped(Reason::disconnected);
    assert(port.status().blocks == 1 && port.status().samples == 128);
    bus.write_error = Reason::none;
    start();
    bus.disable_ok = false;
    assert(!tick(1, nullptr, 0) && bus.trace == "RD");
    stopped(Reason::cleanup);
    bus.disable_ok = true;
    bus.clear_ok = false;
    assert(!port.reset() && bus.trace == "RDDC");
    stopped(Reason::cleanup);
    bus.clear_ok = true;
    assert(port.reset() && bus.trace == "RDDCDC");

    // No status consumer during the entire simulated minute.
    start();
    for (unsigned i = 1; i < 7500; ++i) {
        signal.front() = i / 8000.0f;
        assert(tick(i, &signal, period_us));
        const auto& f = port.frame();
        assert(f.sequence == i && f.first_sample == i * 128 && f.input == signal);
        zero(f.output);
    }
    assert(port.status().blocks == 7500 && port.status().samples == 960000);
    assert(port.reset() && bus.released == bus.acquired);
}

int main() {
    codec<atoms3r::Board>();
    regression<atoms3r::Board>();
    std::puts("atoms3r_v1b_a166: 7500 silent blocks, codec, clock, stale DMA, gaps and cleanup OK");
    codec<cardputer_adv::Board>();
    regression<cardputer_adv::Board>();
    std::puts("cardputer_adv: 7500 silent blocks, codec, clock, stale DMA, gaps and cleanup OK");
}
