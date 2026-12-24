#pragma once
#include "runtime.h"
#include "../audio/output.h"
#include <new>
#include <type_traits>

namespace runtime::sched {
// Ports with a transport expose its authorization generation; the permit
// carries it so a revoke that lands before the serial read is still detected.
template<class P, class = void> struct has_epoch : std::false_type {};
template<class P> struct has_epoch<P, std::void_t<decltype(std::declval<const P&>().epoch())>> : std::true_type {};
template<class Port>
std::uint64_t epoch_of(const Port& port) {
    if constexpr (has_epoch<Port>::value) return port.epoch();
    return 0;
}
constexpr Sample period = 8000;
static_assert(block * 1000000ULL == audio::rate * period);
constexpr unsigned protection_stack = 8192, serial_stack = 24576;

// Exactly one producer and one consumer. Clear only after both tasks join.
template<class T> class Slot {
    std::atomic<bool> full_{false};
    T value_{};
public:
    bool full() const { return full_.load(std::memory_order_acquire); }
    bool send(const T& value) {
        if (full()) return false;
        value_ = value;
        full_.store(true, std::memory_order_release);
        return true;
    }
    bool receive(T& value) {
        if (!full()) return false;
        value = value_;
        full_.store(false, std::memory_order_release);
        return true;
    }
};
static_assert(std::atomic<bool>::is_always_lock_free);
// Value copy of the protection owner's decision. The serial owner re-checks the
// permit against the frame it actually reads; nothing is queued for later.
struct Request { Ticket ticket; Sample deadline; audio::Permit permit; audio::Block output; };
struct Reply { Result result; Sample deadline, finished; };

template<class Port> class Scheduler {
    Port& port;
    Slot<Request>* requests{};
    Slot<Reply>* replies{};
    unsigned tasks{};
    std::atomic<bool> running{}, overflow{};
    Sample due{}, sample{};
    bool pending{};
    Ticket expected{};

    template<class T> bool create(T*& slot) {
        auto p = port.allocate(sizeof(T));
        if (p) slot = new (p) T{};
        return slot != nullptr;
    }
    template<class T> void release(T*& slot) {
        if (!slot) return;
        slot->~T();
        port.erase_free(slot, sizeof(T));
        slot = nullptr;
    }

public:
    explicit Scheduler(Port& p) : port(p) {}
    bool active() const { return running.load(); }
    // Lifecycle owner only. Tasks wait behind running until boot checks finish.
    bool start() {
        if (active()) return false;
        bool ok = create(requests) && create(replies);
        while (ok && tasks < 2) {
            ok = port.spawn(tasks, tasks ? serial_stack : protection_stack);
            if (ok) ++tasks;
        }
        if (!port.boot(ok) || !ok) {
            stop();
            return false;
        }
        due = port.now();
        running.store(true);
        return true;
    }
    void stop() {
        if (!running.exchange(false) && !tasks && !requests && !replies) return;
        port.revoke();
        while (tasks) port.join(--tasks);
        port.clear();
        release(replies);
        release(requests);
        pending = false;
        expected = {};
        overflow = false;
        due = sample = 0;
    }
    // Protection owner. Never catch up by emitting multiple blocks.
    bool tick(Signals signals, Dispatch& out) {
        out = {};
        if (!active()) return false;
        const auto now = port.now();
        if (now < due) return false;
        Reply reply{};
        bool got = replies->receive(reply);
        const bool late = now - due >= period;
        const bool lost = overflow.exchange(false);
        if (late) signals.stop.trip(StopSignal::Clock);
        else if (lost || requests->full() || (pending && !got)) signals.stop.trip(StopSignal::Deadline);
        else if (got && (!pending || reply.result.session != expected.session))
            signals.stop.trip(StopSignal::Stale);
        else if (got && (reply.deadline != due || reply.finished >= due))
            signals.stop.trip(StopSignal::Deadline);
        else if (got && reply.result.first != expected.first) signals.stop.trip(StopSignal::Sequence);
        if (signals.stop.automatic()) got = false;
        // A readiness loss forbids the next output. The previous, timely
        // reply may still prove a failed block. Guard reads only its fault.
        if (pending && !signals.ready) signals.stop.trip(StopSignal::Output);
        port.protect(sample, signals, got ? &reply.result : nullptr, out);
        due = (late ? now : due) + period;
        sample += block;
        expected = out.ticket;
        pending = expected.mode != Mode::Muted && expected.mode != Mode::Locked;
        // Only this task can fill requests. A full slot above forces Guard to lock.
        if (pending && !requests->send({expected, due,
                                        {expected.session, expected.first, due,
                                         ui::active(expected.mode), epoch_of(port)},
                                        out.output})) {
            overflow = true;
            out = {};
            out.ticket.mode = Mode::Locked;
        }
        return true;
    }
    // Serial owner. A stalled capture cannot hold a lock needed by tick().
    bool process() {
        Request job{};
        if (!active() || !requests->receive(job)) return false;
        Result result{};
        port.compute(job.ticket, result, &job);
        if (active() && !replies->send({result, job.deadline, port.now()})) overflow = true;
        return true;
    }
};
} // namespace runtime::sched
