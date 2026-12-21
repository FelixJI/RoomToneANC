#pragma once
#include "panel.h"
#include <atomic>
#include <array>

namespace ui::local {
// Value-only exchange between the keyboard task, the display task and the
// protection task. Nothing here blocks, formats or touches hardware. Every
// loop here is bounded and every atomic is 32 bits or narrower.

using Stamp = std::uint32_t;  // shared monotonic microseconds, truncated
inline bool before(Stamp a, Stamp b) { return a - b > 0x7fffffffu; }

// ADV raw TCA8418 bytes in FIFO order with their production stamp. One
// producer, one consumer. Esc presses use a bypass lane so an emergency stop
// never waits behind queued events; everything else keeps its order.
class Keys {
public:
    struct Event { std::uint8_t raw; Stamp stamp; };
    static constexpr unsigned size = 64;
    static constexpr std::uint8_t esc = 128 + 1, enter = 128 + 67;
private:
    std::atomic<unsigned> head_{0}, tail_{0};
    std::array<Event, size> ring_{};
    std::atomic<bool> lost_{false};
    std::atomic<Stamp> mark_{0}, esc_{0};
public:
    bool push(std::uint8_t raw, Stamp stamp) {
        if (raw == esc) { esc_.store(stamp ? stamp : 1, std::memory_order_release); return true; }
        const auto t = tail_.load(std::memory_order_relaxed);
        if (t - head_.load(std::memory_order_acquire) >= size) {
            lost_.store(true, std::memory_order_release);
            return false;
        }
        ring_[t % size] = {raw, stamp};
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
    bool pop(Event& event) {
        const auto h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire)) return false;
        event = ring_[h % size];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }
    bool lost() const { return lost_.load(std::memory_order_acquire); }
    // Consumer: takes the pending Esc press, whatever its age.
    bool take_esc(Stamp& stamp) {
        const Stamp pending = esc_.exchange(0, std::memory_order_acq_rel);
        if (!pending) return false;
        stamp = pending;
        return true;
    }
    // Producer only, after its self-test passed and the hardware FIFO drained.
    // The consumer drops everything stamped before the mark.
    void resync(Stamp stamp) {
        mark_.store(stamp, std::memory_order_relaxed);
        lost_.store(false, std::memory_order_release);
    }
    Stamp mark() const { return mark_.load(std::memory_order_consume); }
};

// Atom GPIO41 level, idle high. Every poll advances the sequence whatever the
// level, so a stalled keyboard task cannot pass as a measured hold.
class Level {
    std::atomic<bool> high_{true};
    std::atomic<unsigned> sequence_{0};
public:
    void publish(bool high) {
        high_.store(high, std::memory_order_relaxed);
        sequence_.fetch_add(1, std::memory_order_release);
    }
    bool read(unsigned& sequence) const {
        sequence = sequence_.load(std::memory_order_acquire);
        return high_.load(std::memory_order_relaxed);
    }
};

// Display mailbox and receipt, both guarded by one try-flag. The protection
// task never waits: a busy display means the frame is dropped and the last
// receipt is reused. Revision and stamp are therefore always read as a pair.
class Screen {
    mutable std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
    bool fresh_ = false;
    Frame frame_{};
    Sample revision_ = 0;
    Stamp stamp_ = 0;
public:
    static constexpr unsigned retries = 64;  // display task only, bounded
    void offer(const Frame& frame) {  // protection task
        if (flag_.test_and_set(std::memory_order_acquire)) return;
        frame_ = frame;
        fresh_ = true;
        flag_.clear(std::memory_order_release);
    }
    bool take(Frame& frame) {  // display task; false when nothing is waiting
        for (unsigned i = 0; i < retries; ++i) {
            if (flag_.test_and_set(std::memory_order_acquire)) continue;
            const bool ok = fresh_;
            if (ok) { frame = frame_; fresh_ = false; }
            flag_.clear(std::memory_order_release);
            return ok;
        }
        return false;
    }
    void displayed(Sample revision, Stamp stamp) {  // display task, after the whole draw
        for (unsigned i = 0; i < retries; ++i) {
            if (flag_.test_and_set(std::memory_order_acquire)) continue;
            revision_ = revision;
            stamp_ = stamp;
            flag_.clear(std::memory_order_release);
            return;
        }
    }
    void receipt(Sample& revision, Stamp& stamp) const {  // protection task, one try
        if (flag_.test_and_set(std::memory_order_acquire)) return;
        revision = revision_;
        stamp = stamp_;
        flag_.clear(std::memory_order_release);
    }
};

// Owned by the integration. The keyboard task publishes; resync() follows a
// passed self-test only. Boot and every fault start untrusted; the generation
// counter makes a fault that is repaired within one tick still lock the guard.
struct Exchange {
    Keys keys;
    Level level;
    std::atomic<bool> fault{true};
    std::atomic<unsigned> generation{0};
    void fail() {
        generation.fetch_add(1, std::memory_order_acq_rel);
        fault.store(true, std::memory_order_release);
    }
    void beat(bool high) { level.publish(high); }
    void resync(Stamp stamp, bool high) {
        keys.resync(stamp);
        level.publish(high);
        fault.store(false, std::memory_order_release);
    }
};

constexpr Sample stale = 1280;  // 80 ms without a keyboard poll: input unknown

// Protection task only, one call per tick before the guard reads the panel.
// Untrusted input reports panel_ok=false so the guard locks instead of
// acting. Esc passes first at any age. A queued Enter only passes once it is
// younger than the completed draw of the revision it would confirm, so an old
// FIFO entry never confirms a new selection. After a fault or a stale
// heartbeat the ring is drained for 68 ticks (every key released) before
// input is trusted again.
class Input {
    Exchange& x_;
    const bool keyboard_;
    bool dropping_ = true, trusted_ = false, shown_ = false;
    unsigned releasing_ = 0, beat_ = 0, generation_ = 0;
    Sample seen_ = 0, revision_ = 0, acked_ = 0;
    Stamp shown_at_ = 0, acked_at_ = 0;
public:
    struct Tick { bool panel_ok; std::uint8_t key; bool high; Sample displayed; };
    Input(Exchange& x, bool keyboard) : x_(x), keyboard_(keyboard) {}
    // The glue reports every offered revision so receipts can be matched.
    void offered(Sample revision) { if (revision) revision_ = revision; }
    Tick take(Sample now, const Screen& screen) {
        Tick t{false, 0, true, acked_};
        unsigned sequence;
        t.high = x_.level.read(sequence);
        if (sequence != beat_) { beat_ = sequence; seen_ = now; }
        const bool live = now - seen_ <= stale;
        const bool fault = x_.fault.load(std::memory_order_acquire) || x_.keys.lost();
        const unsigned generation = x_.generation.load(std::memory_order_acquire);
        if (fault || generation != generation_ || !live) {
            dropping_ = true; trusted_ = false; releasing_ = 0;
        }
        generation_ = generation;
        screen.receipt(acked_, acked_at_);
        t.displayed = acked_;
        if (keyboard_) {
            if (acked_ && acked_ == revision_) { shown_ = true; shown_at_ = acked_at_; }
            Keys::Event event;
            if (x_.keys.take_esc(event.stamp)) t.key = Keys::esc;
            else if (live && !fault && dropping_) { dropping_ = false; releasing_ = 72; }
            if (!t.key) {
                if (releasing_) {
                    t.key = static_cast<std::uint8_t>(releasing_ - 4);  // release codes 68..1
                    trusted_ = releasing_ == 5;
                    releasing_ = trusted_ ? 0 : releasing_ - 1;
                    for (unsigned i = 0; i < Keys::size; ++i) if (!x_.keys.pop(event)) break;
                } else if (x_.keys.pop(event) && !dropping_ && !before(event.stamp, x_.keys.mark()) &&
                           !(event.raw == Keys::enter && shown_ && before(event.stamp, shown_at_))) {
                    t.key = event.raw;
                }
            }
            t.panel_ok = trusted_ && live && !fault;
        } else {
            if (live && !fault && dropping_ && t.high) dropping_ = false;  // a held button never confirms
            t.panel_ok = live && !fault && !dropping_;
        }
        return t;
    }
};
}
