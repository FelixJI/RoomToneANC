#include "../../firmware/runtime/scheduler.h"
#include <cassert>
#include <cstring>
#include <string>

using namespace runtime;
using namespace runtime::sched;

struct Virtual {
    Sample us = (1ULL << 32) - 4000;
    unsigned step{}, fail{}, confirmations{}, sequence{};
    std::string events;
    Guard<ui::Adv> guard;
    Worker worker;
    int corrupt{};
    Sample now() { return us; }
    void* allocate(size_t n) {
        return ++step == fail ? nullptr : ::operator new(n);
    }
    void erase_free(void* p, size_t n) {
        events += n == sizeof(Slot<Request>) ? 'q' : 'r';
        std::memset(p, 0, n);
        ::operator delete(p);
    }
    bool spawn(unsigned i, unsigned stack) {
        assert(stack == (i ? 24576 : 8192));
        return ++step != fail;
    }
    void join(unsigned i) { events += i ? '1' : '0'; }
    void revoke() { events += '!'; }
    void clear() {
        events += 'c';
        guard = {};
        worker = {};
        sequence = 0;
    }
    bool boot(bool ok) {
        if (!ok || ++step == fail) return false;
        ++confirmations;
        return true;
    }
    void protect(Sample n, const Signals& s, const Result* r, Dispatch& d) {
        guard.tick(n, s, r, d);
    }
    void compute(const Ticket& t, Result& r, const Request* job) {
        assert(job && job->permit.first == t.first && job->permit.session == t.session);
        assert(job->permit.deadline == job->deadline);
        assert(!job->permit.active && job->output == audio::Block{});
        Input in{};
        in.session = t.session;
        in.requested_at = t.first;
        in.sequence = sequence++;
        in.first = in.sequence * block;
        if (corrupt == 1) ++in.sequence;
        r = worker.process(t, in);
        if (corrupt == 2) --r.session;
        if (corrupt == 3) r.first -= block;
        if (corrupt == 4) r.first += block;
    }
};

int main() {
    const char* cleanup[] = {"", "", "!cq", "!crq", "!0crq", "!10crq"};
    for (unsigned failure = 1; failure <= 5; ++failure) {
        Virtual p;
        Scheduler<Virtual> s(p);
        p.fail = failure;
        assert(!s.start() && !s.active() && !p.confirmations && !s.process());
        s.stop();
        assert(p.events == cleanup[failure]);
    }
    Slot<Request> queue;
    Request copy{};
    assert(queue.send({{}, 1, {}, {}}) && !queue.send({{}, 2, {}, {}}));
    assert(queue.receive(copy) && copy.deadline == 1 && !queue.receive(copy));

    // Bad block, old session, early/late block, deadline equality and overrun,
    // missing work, clock jump, proof loss, manual stop, and simultaneous stops.
    const char* causes[] = {"", "sequence", "stale", "sequence", "sequence", "deadline", "deadline",
                            "deadline", "clock", "output", "stop", "deadline", "stale", "panel",
                            "sequence", "sequence"};
    for (int fault = 0; fault <= 15; ++fault) {
        Virtual p;
        Scheduler<Virtual> s(p);
        Signals in{{Board::Adv, 1, audio::rate, 1, 1, 0}};
        Dispatch out{};
        assert(s.start() && !s.start());
        assert(s.tick(in, out) && out.ticket.mode == Mode::Muted && !s.process());
        in.ready = true;
        p.us += period;
        assert(s.tick(in, out) && out.ticket.mode == Mode::Listening);
        const auto first = out.ticket;
        p.us += period - 1;
        assert(!s.tick(in, out));
        p.corrupt = fault == 12 ? 2 : fault;
        if (fault == 14 || fault == 15) p.corrupt = 1; // Completed input fault on the stop tick.
        if (fault == 10 || fault == 11 || fault == 14) in.command = Command::Stop;
        if (fault == 12 || fault == 15) in.stop = true;
        if (fault == 13) in.panel_ok = false;
        if (fault == 5 || fault == 11 || fault == 13) ++p.us;
        if (fault == 6) p.us += 2;
        if (fault != 7) assert(s.process() && !s.process());
        if (fault == 8) p.us += period;
        if (fault == 9) in.ready = false;
        ++p.us;
        assert(s.tick(in, out));
        if (!fault) {
            assert(out.ticket.mode == Mode::Listening && out.ticket.session == first.session);
            assert(out.ticket.first == first.first + block);
            for (unsigned i = 0; i < 128; ++i) {
                assert(s.process());
                p.us += period;
                assert(s.tick(in, out) && out.ticket.mode == Mode::Listening);
            }
        } else {
            assert(out.ticket.mode == Mode::Locked && out.output == audio::Block{});
            auto evidence = [&] {
                const auto stats = p.guard.summary();
                assert(std::string(p.guard.reason()) == causes[fault]);
                assert(stats.faults == unsigned(fault != 10));
                assert(stats.drops == unsigned(fault != 9 && fault != 10 && fault != 13));
                assert(!p.guard.calibrated() && !out.ticket.enable && out.output == audio::Block{});
            };
            evidence();
            if (fault == 7) assert(s.process()); // old request finally completes
            in.ready = in.panel_ok = true;
            in.stop = false;
            in.command = Command::Stop; // A later manual stop cannot erase the recorded fault.
            p.us += period;
            assert(s.tick(in, out) && out.ticket.mode == Mode::Locked && !s.process());
            evidence();
            in.command = Command::None;
            // A physical reset requires the current menu's display receipt.
            in.key = 128 + 21;
            p.us += period;
            assert(s.tick(in, out));
            in.key = 21;
            for (unsigned i = 0; i < 64 && !out.draw; ++i) {
                p.us += period;
                assert(s.tick(in, out) && out.ticket.mode == Mode::Locked);
            }
            assert(out.draw);
            evidence();
            assert(std::string(out.frame.status.reason) == causes[fault]);
            assert(out.frame.status.summary.faults == p.guard.summary().faults);
            assert(out.frame.status.summary.drops == p.guard.summary().drops);
            in.displayed = out.frame.revision;
            in.key = 128 + 67;
            p.us += period;
            assert(s.tick(in, out) && out.ticket.mode == Mode::Muted);
            assert(!p.guard.summary().faults && !p.guard.summary().drops);
            in.key = 67;
            in.displayed = 0;
        }
        s.stop();
        s.stop();
        assert(p.events == "!10crq" && !s.tick(in, out) && !s.process());
        assert(s.start() && s.tick(in, out) && out.ticket.mode == Mode::Listening);
        assert(out.ticket.first == 0 && out.output == audio::Block{} && !p.guard.calibrated());
        s.stop();
    }
}
