#pragma once
#include "duplex.h"

namespace mic {
constexpr unsigned blocks = unsigned(3 * audio::rate / audio::Block{}.size());
static_assert(blocks * audio::period_us == 3000000);
constexpr unsigned hum_settle = 50; // 400 ms for both range and spectrum

enum class Result { fault, aborted, flat, complete, cleanup };
struct Summary {
    Result result = Result::fault;
    audio::Reason reason = audio::Reason::none;
    unsigned received = 0;
    float low = 1, high = -1;
};

// One serial owner and one GPIO interrupt. Rearm before sampling an
// idle gesture, never between accepting a tap and leaving PRESS STOP.
// Keep the live level as well: a key held across a poll is still down.
class StopLatch {
    static_assert(std::atomic<bool>::is_always_lock_free);
    std::atomic<bool> pending{false};
public:
    void note() { pending.store(true); }
    void begin_poll() { pending.store(false); }
    bool active(bool down) const { return down || pending.load(); }
};

// At 1 kHz a timely call to delay-until only proves the task blocked.
// Check the tick it actually resumed on as well, including the final
// wait where there is no subsequent frame to expose a late wake-up.
template<class Clock>
struct Cadence {
    Clock clock{};
    decltype(clock.now()) next{};
    bool first = true;

    bool operator()() {
        static_assert(audio::period_us % 1000 == 0);
        if (first) {
            next = clock.now();
            first = false;
            return true;
        }
        return clock.delay_until(next, audio::period_us / 1000) && clock.now() == next;
    }
};

// wait() anchors the schedule on its first call, then checks every 8 ms
// deadline, including the work on the last block. No output offers.
template<unsigned total, unsigned settle, class Bus, class Stop, class Wait, class Observe>
Summary collect(Bus& bus, Stop stop, Wait wait, Observe observe) {
    static_assert(settle < total);
    audio::Duplex<Bus> port(bus);
    Summary report;
    if (stop()) {
        report.result = Result::aborted;
        return report;
    }
    if (port.start()) {
        if (!wait()) report.reason = audio::Reason::timeout;
        for (unsigned i = 0; report.reason == audio::Reason::none && i < total; ++i) {
            if (stop()) {
                report.result = Result::aborted;
                break;
            }
            if (!port.tick()) break;
            ++report.received;
            const auto& frame = port.frame();
            if (port.status().applied_blocks || frame.output != audio::Block{}) {
                report.reason = audio::Reason::invalid;
                break;
            }
            for (float x : frame.input) {
                // Include the positive full-scale code of a 16-bit ADC.
                if (std::abs(x) >= 32767.f/32768.f) {
                    report.reason = audio::Reason::invalid;
                    break;
                }
                if (i >= settle) {
                    if (x < report.low) report.low = x;
                    if (x > report.high) report.high = x;
                }
            }
            if (report.reason != audio::Reason::none) break;
            observe(i, frame.input);
            if (stop()) {
                report.result = Result::aborted;
                break;
            }
            if (!wait()) report.reason = audio::Reason::timeout;
            else if (bus.overflowed()) report.reason = audio::Reason::gap;
            else if (stop()) {
                report.result = Result::aborted;
                break;
            } else if (report.received == total) {
                report.result = report.high > report.low ? Result::complete : Result::flat;
            }
        }
    }
    if (report.reason == audio::Reason::none) report.reason = port.status().reason;
    if (report.reason == audio::Reason::initialization && stop())
        report.result = Result::aborted;
    if (report.reason == audio::Reason::cleanup || !port.reset() || !port.status().digital_clear) {
        report.reason = audio::Reason::cleanup;
        report.result = Result::cleanup;
    } else if (report.result == Result::complete && stop()) {
        report.result = Result::aborted;
    }
    return report;
}

template<class Bus, class Stop, class Wait>
Summary run(Bus& bus, Stop stop, Wait wait) {
    return collect<blocks, 25>(bus, stop, wait, [](unsigned, const audio::Block&) {});
}
}
