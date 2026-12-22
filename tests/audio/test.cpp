#include "duplex.h"
#include "../../firmware/main/audio_start.h"
#include "atoms3r.h"
#include "cardputer_adv/board.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <functional>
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
    unsigned acquired{}, released{}, nonzero_writes{};
    Block written{};  // final values handed to TX, for timeline checks
    bool short_write{};
    std::uint64_t us{};                 // Guard clock for deadline checks
    std::function<void()> on_open;
    std::function<void()> on_read;       // inject revocation while read blocks

    bool open(std::uint64_t id) {
        assert(!active && !leased && !rx.enabled && !tx.enabled);
        trace += 'O';
        generation = id;
        active = true;  // even a partial init must be stopped
        if (on_open) on_open();
        return init_ok && Board::prepare(0, amp, adc) && es8311::start(rx, tx, adc);
    }
    Completion read() {
        assert(active && !leased);
        trace += 'R';
        if (on_read) on_read();
        leased = next.input != nullptr;
        if (leased) ++acquired;
        return next;
    }
    std::uint64_t now() const { return us; }
    Reason write(const Block& block) {
        assert(active && leased);
        trace += 'W';
        written = block;
        const Reason error = short_write ? Reason::disconnected : write_error;
        // Count only blocks the bus actually accepted.
        if (error == Reason::none && block != Block{}) ++nonzero_writes;
        return error;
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

// #45: only the current block's authorized Dispatch output may reach TX, and
// only after session, absolute-time, epoch and deadline re-checks.
// A bus without a clock can never confirm a deadline: zero, refused, running.
struct NoClockBus {
    Block in{};
    std::uint64_t count{};
    bool open(std::uint64_t) { return true; }
    Completion read() { return {1, count++, &in, Reason::none, 0}; }
    Reason write(const Block&) { return Reason::none; }
    void release(const Block*) {}
    bool disable() { return true; }
    bool clear() { return true; }
};
static_assert(!has_clock<NoClockBus>::value && has_clock<FakeBus<atoms3r::Board>>::value);
void no_clock() {
    NoClockBus bus;
    Duplex<NoClockBus> port(bus);
    Block offer{};
    offer.fill(0.5f);
    assert(port.start(3) && port.tick(Permit{3, 0, ~0ULL, true, 0}, offer));
    assert(port.status().running && port.status().denied && port.status().refusal == Refusal::late);
    assert(port.status().applied_blocks == 0 && port.frame().output == Block{});
    assert(port.tick(Permit{3, 128, 0, false, 0}, Block{}) && !port.status().denied);
    assert(port.reset() && port.status().digital_clear);
}
template<class Board>
void authorized() {
    static_assert(to_i32(0.5f) == 0x40000000 && to_i32(-0.5f) == -0x40000000);
    static_assert(to_i32(2) == full_scale && to_i32(-2) == -full_scale);
    Block wave{};
    std::array<std::int32_t, 256> slots{};
    for (int i = 0; i < 128; ++i) wave[i] = (i - 64) / 128.0f;
    stereo(wave, slots);
    for (int i = 0; i < 128; ++i) {
        assert(slots[2*i] == (i - 64) * (1 << 24));
        assert(slots[2*i+1] == slots[2*i]);
    }
    assert(to_i32(std::numeric_limits<float>::quiet_NaN()) == 0);
    assert(to_i32(std::numeric_limits<float>::infinity()) == 0);
    assert(to_i32(-0.0f) == 0 && to_i32(1.0f - 1e-5f) < full_scale);
    FakeBus<Board> bus;
    Duplex<FakeBus<Board>> port(bus);
    Block offer{};
    for (unsigned i = 0; i < offer.size(); ++i) offer[i] = 0.25f * float(int(i % 7) - 3);
    const Block zero_block{};
    const auto granted = [&](std::uint64_t session, std::uint64_t first, bool active = true) {
        return Permit{session, first, bus.us + 8000, active, port.epoch()};
    };
    auto tick = [&](const Permit& p, const Block& o, std::uint64_t seq) {
        bus.next = {bus.generation, seq, &offer, Reason::none, 0};
        bus.trace.clear();
        return port.tick(p, o);
    };
    auto locked = [&](Reason reason, Refusal refusal) {
        assert(!port.status().running && port.status().reason == reason);
        assert(port.status().digital_clear && port.status().denied && port.status().refusal == refusal);
        assert(!port.bound() && bus.acquired == bus.released);
        zero(port.frame().output);
    };
    // Default start: session 0 can never carry a non-zero block, whatever the permit.
    assert(port.reset() && port.start() && !port.start(1));
    assert(tick(granted(0, 0), offer, 0) && bus.written == zero_block);
    assert(tick(granted(1, 128), offer, 1) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::session && port.status().applied_blocks == 0 && !port.bound());
    assert(port.reset());
    // Authorized open. Listening begins at absolute sample 1000, not zero.
    assert(port.start(7) && port.status().session == 7 && !port.bound());
    assert(tick(Permit{7, 1000, 8000, false, 0}, offer, 0) && bus.trace == "RWF");
    assert(bus.written == zero_block && port.bound() && port.origin() == 1000);
    assert(port.status().refusal == Refusal::inactive);
    // Relative frame 1 is absolute 1128. This is the only permit that fits.
    assert(tick(granted(7, 1128), offer, 1) && bus.written == offer && bus.trace == "RWF");
    assert(!port.status().denied && port.status().applied_blocks == 1 && port.status().applied_first == 128);
    assert(port.frame().output == offer && port.status().applied_peak == 0.75f);
    // Stale (previous block), other session, and naive relative==absolute all write zero.
    assert(tick(granted(7, 1000), offer, 2) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::time && port.status().applied_blocks == 1);
    assert(tick(granted(8, 1384), offer, 3) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::session);
    assert(tick(granted(7, 512), offer, 4) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::time);
    assert(tick(granted(7, 0), offer, 5) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::time);
    // Zero offers are never "denied" and never check the deadline.
    bus.us = 1'000'000;
    assert(tick(Permit{7, 777, 0, false, 0}, zero_block, 6) && bus.written == zero_block);
    assert(!port.status().denied && port.status().refusal == Refusal::none);
    bus.us = 0;
    // Non-finite offer never reaches TX and does not stop the port.
    Block bad = offer;
    bad[5] = std::numeric_limits<float>::quiet_NaN();
    assert(tick(granted(7, 1000 + 7 * 128), bad, 7) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::value && port.status().running);
    bad[5] = std::numeric_limits<float>::infinity();
    assert(tick(granted(7, 1000 + 8 * 128), bad, 8) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::value && port.status().applied_blocks == 1);
    // Late non-zero block: the read returned after the deadline. Lock, never write.
    bus.us = 8000;
    assert(!tick(Permit{7, 1000 + 9 * 128, 8000, true, port.epoch()}, offer, 9) && bus.trace == "RDFC");
    locked(Reason::timeout, Refusal::late);
    bus.us = 0;
    assert(bus.nonzero_writes == 1);
    // Revocation while the read blocks (protection locked after compute, before
    // commit): epoch changed, the old block is never written, port locks.
    assert(port.reset() && port.start(7));
    assert(tick(Permit{7, 3000, 8000, false, 0}, offer, 0) && port.origin() == 3000);
    bus.on_read = [&] { port.revoke(); };
    assert(!tick(granted(7, 3128), offer, 1) && bus.trace == "RDFC");
    locked(Reason::gap, Refusal::revoked);
    bus.on_read = nullptr;
    // Revocation landed before this tick began: the queued request's permit was
    // issued under the previous epoch. Lock, never write.
    const auto previous = port.epoch();
    assert(port.reset() && port.start(7) && port.epoch() != previous);
    assert(tick(Permit{7, 5000, 8000, false, port.epoch()}, offer, 0) && port.origin() == 5000);
    port.revoke();  // protection locked while the request sat in the slot
    assert(!tick(Permit{7, 5128, 8000, true, port.epoch() - 1}, offer, 1) && bus.trace == "RDFC");
    locked(Reason::gap, Refusal::revoked);
    // A revoke between ticks with no read in flight is harmless: the next
    // reset invalidates the epoch and a fresh binding is required.
    assert(bus.nonzero_writes == 1);
    // Submit failure after a valid permit: reported as not applied.
    assert(port.reset() && port.start(7));
    bus.write_error = Reason::disconnected;
    assert(!tick(granted(7, 0), offer, 0) && bus.trace == "RWDFC");
    locked(Reason::disconnected, Refusal::written);
    assert(port.status().applied_blocks == 0 && port.status().applied_first == 0);
    bus.write_error = Reason::none;
    // Short write (fewer bytes than one block) is a transport fault, not a partial frame.
    assert(port.reset() && port.start(7));
    bus.short_write = true;
    assert(!tick(granted(7, 0), offer, 0) && bus.trace == "RWDFC");
    assert(port.status().reason == Reason::disconnected && bus.acquired == bus.released);
    bus.short_write = false;
    // No pre-play: an offer is consumed in its own tick only, and a denied
    // offer leaves nothing behind for the next granted one to replay.
    assert(port.reset() && port.start(7));
    assert(tick(granted(7, 40, false), offer, 0) && bus.written == zero_block);
    assert(tick(revoked, offer, 1) && bus.written == zero_block);
    assert(port.status().refusal == Refusal::inactive);
    assert(tick(granted(7, 40 + 256), zero_block, 2) && bus.written == zero_block);
    assert(tick(granted(7, 40 + 384), offer, 3) && bus.written == offer);
    assert(port.status().applied_blocks == 1 && port.status().applied_first == 384);
    assert(bus.nonzero_writes == 2);
    assert(port.reset() && bus.released == bus.acquired);
    // run_output binds the session on start and feeds the same checks.
    Snapshot s{};
    assert(run_output(port, Action::start, Permit{9, 0, 0, true, port.epoch()}, offer, s) && s.status.running);
    bus.next = {bus.generation, 0, &offer, Reason::none, 0};
    assert(run_output(port, Action::tick, granted(9, 0), offer, s) && bus.written == offer);
    assert(s.status.applied_blocks == 1 && s.frame->output == offer && s.status.session == 9);
    bus.next.sequence = 1;
    assert(run_output(port, Action::tick, granted(9, 999), offer, s) && bus.written == zero_block);
    assert(s.status.denied && s.status.refusal == Refusal::time);
    assert(run_output(port, Action::reset, revoked, offer, s) && s.status.digital_clear);
    zero(s.frame->output);
}

void commit_race() {
    struct Executor {
        std::atomic<unsigned> epoch{0};
        bool deferred{}, pending{}, full{};
        unsigned writes{};
        bool enter() { deferred = true; return true; }
        void revoke() { if (deferred) pending = true; else ++epoch; }
        void leave() { deferred = false; if (pending) { pending = false; ++epoch; } }
        bool overflowed() const { return full; }
        unsigned clock{4};
        unsigned now() const { return clock; }
    } e;
    Permit p{1, 0, 8, true, 0};
    auto send = [&] {
        e.revoke(); // protection becomes runnable immediately before the copy
        assert(e.epoch == p.epoch && e.deferred);
        ++e.writes;
        return Reason::none;
    };
    assert(submit_current(e, &p, e.epoch, send) == Reason::gap);
    assert(!e.deferred && e.writes == 1 && e.epoch == 1);
    // A withdrawal which won the race cannot result in a copy.
    assert(submit_current(e, &p, e.epoch, send) == Reason::gap && e.writes == 1);
    p.epoch = e.epoch;
    e.full = true;
    assert(submit_current(e, &p, e.epoch, send) == Reason::gap && e.writes == 1);
    e.full = false;
    p.deadline = 4;
    assert(submit_current(e, &p, e.epoch, send) == Reason::timeout && e.writes == 1);
    p.deadline = 8;
    for (unsigned finish : {7u, 8u, 9u}) {
        e.clock = 7;
        auto copy = [&] { e.clock = finish; return Reason::none; };
        assert(submit_current(e, &p, e.epoch, copy) ==
               (finish < p.deadline ? Reason::none : Reason::timeout));
        assert(!e.deferred);
    }
}

template<class Board>
void startup() {
    FakeBus<Board> bus;
    Duplex<FakeBus<Board>> port(bus);
    runtime::AudioStart owner;
    auto backend = [&](Action a, const Permit& p, const Block& b, Snapshot& s) {
        return run_output(port, a, p, b, s);
    };
    auto service = [&] { owner.service(backend, [&] { return port.epoch(); }); };
    auto withdraw = [&] { owner.cancel(); port.revoke(); };
    runtime::Ticket t{1, 0, ui::Mode::Muted};
    runtime::StartEvidence proof{1, true, true};
    auto request = [&] { return owner.request(t, proof, port.epoch()); };
    auto ready = [&] { return owner.ready(t.session, proof, port.epoch()); };
    for (runtime::StartEvidence missing : {runtime::StartEvidence{}, {1, true, false},
                                           {1, false, true}, {2, true, true}}) {
        assert(!owner.request(t, missing, port.epoch()));
        service();
        assert(bus.trace.empty() && !ready());
    }
    assert(request() && request() && bus.trace.empty());
    withdraw();
    service();
    assert(bus.trace.empty() && !request());

    auto renew = [&] {
        t.mode = ui::Mode::Muted;
        ++t.session;
        assert(!request()); // previous proof cannot authorize this session
        proof.session = t.session;
        assert(request());
    };
    renew();
    bus.on_open = [&] {
        assert(!ready() && request());
        withdraw(); // protection wins while the driver owns partial resources
    };
    service();
    assert(bus.trace == "ODC" && !request() && !ready() && !bus.active);

    renew();
    bus.on_open = [&] { port.revoke(); }; // lifecycle revocation during open
    service();
    assert(owner.failed() && !ready() && !bus.active && port.status().digital_clear);
    withdraw();
    service();

    renew();
    bus.on_open = {};
    bus.tx.ok = false;
    service();
    assert(owner.failed() && !bus.rx.enabled && !bus.tx.enabled && !bus.active);
    const auto failed = bus.trace;
    bus.tx.ok = true;
    service();
    assert(!request() && !ready() && bus.trace == failed);
    withdraw();
    service();

    renew();
    bus.on_open = [&] {
        for (unsigned i = 0; i < 5; ++i) {
            runtime::Signals signals{};
            runtime::Snapshot guard{};
            guard.session = t.session;
            signals.ready = true;
            owner.gate(guard, proof, port.epoch(), signals);
            assert(!signals.ready && !signals.stop && request());
        }
    };
    service();
    bus.on_open = {};
    assert(ready() && request() && !owner.failed());
    runtime::Signals denied{};
    runtime::Snapshot snapshot{};
    snapshot.session = t.session;
    runtime::Signals allowed{};
    allowed.ready = true;
#if ROOMTONE_LAUNCHER
    allowed.path_verified = true;
#endif
    owner.gate(snapshot, proof, port.epoch(), allowed);
    assert(allowed.ready && !allowed.stop);
    owner.gate(snapshot, {}, port.epoch(), allowed);
    assert(!allowed.ready && allowed.stop);
    owner.gate(snapshot, proof, port.epoch(), denied);
    assert(!denied.ready && denied.stop);
    const auto started = bus.trace;
    service();
    assert(started == bus.trace && bus.active && !bus.acquired && !bus.nonzero_writes);

    runtime::Input in{};
    Block mic{};
    t.mode = ui::Mode::Listening;
    Permit p{t.session, t.first, period_us, false, port.epoch()};
    auto read = [&] { return owner.capture(backend, t, p, {}, port.epoch(), in); };
    bus.next = {bus.generation, 0, &mic, Reason::none};
    assert(read() && !read() && bus.acquired == 1 && bus.released == 1);
    t.first = p.first = runtime::block;
    bus.next = {bus.generation, 1, &mic, Reason::disconnected};
    assert(!read() && in.error == Reason::disconnected && !ready());
    service();
    t.mode = ui::Mode::Muted;
    assert(!request() && !bus.active && port.status().digital_clear);
    renew();
    service();
    assert(ready());
    t.mode = ui::Mode::Listening;
    const auto before = bus.trace;
    assert(!read() && bus.trace == before); // old permit, fresh Guard session
    const auto current = t.session;
    t.session = p.session;
    p.epoch = port.epoch();
    assert(!read() && bus.trace == before); // old ticket with current epoch
    t.session = current;
    p = {t.session, t.first, period_us, false, port.epoch()};
    withdraw();
    assert(!read() && bus.trace == before);
    service();
    assert(port.status().digital_clear && !bus.active && !bus.nonzero_writes);
    t.mode = ui::Mode::Muted;
    assert(!request());

    renew();
    bus.init_ok = bus.clear_ok = false;
    service();
    withdraw();
    service();
    ++t.session;
    proof.session = t.session;
    assert(owner.failed() && !port.status().digital_clear && !request());
}

int main() {
    startup<atoms3r::Board>();
    startup<cardputer_adv::Board>();
    commit_race();
    no_clock();
    codec<atoms3r::Board>();
    regression<atoms3r::Board>();
    authorized<atoms3r::Board>();
    std::puts("atoms3r_v1b_a166: 7500 silent blocks, codec, clock, stale DMA, gaps, cleanup and permitted output OK");
    codec<cardputer_adv::Board>();
    regression<cardputer_adv::Board>();
    authorized<cardputer_adv::Board>();
    std::puts("cardputer_adv: 7500 silent blocks, codec, clock, stale DMA, gaps, cleanup and permitted output OK");
}
