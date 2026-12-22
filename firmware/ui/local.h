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
    std::atomic<Stamp> esc_{0};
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
    bool empty() const { return !esc_.load() && head_.load()==tail_.load(); }
    bool lost() const { return lost_.load(std::memory_order_acquire); }
    // Consumer: takes the pending Esc press, whatever its age.
    bool take_esc(Stamp& stamp) {
        const Stamp pending = esc_.exchange(0, std::memory_order_acq_rel);
        if (!pending) return false;
        stamp = pending;
        return true;
    }
    // Producer only, after its self-test passed and the hardware FIFO drained.
    // The consumer drains the ring during the release sequence. A permanent
    // boot timestamp would reject fresh keys after half a clock wrap.
    void resync() {
        lost_.store(false, std::memory_order_release);
    }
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
    unsigned round_{};
    // Single display owner. Bind completion to exactly the frame taken,
    // including the round before a protection reset during a slow paint.
    unsigned drawing_round_{};
    Sample drawing_revision_{}, drawing_sample_{};
    bool drawing_lit_{};
public:
    struct Receipt {
        unsigned round{};
        Sample revision{}, sampled{};
        Stamp stamp{};
        bool lit{};
    };
private:
    Receipt receipt_{};
public:
    static constexpr unsigned retries = 64;  // display task only, bounded
    void offer(const Frame& frame, unsigned round = 0) {  // protection task
        if (flag_.test_and_set(std::memory_order_acquire)) return;
        frame_ = frame;
        round_ = round;
        fresh_ = true;
        flag_.clear(std::memory_order_release);
    }
    bool take(Frame& frame) {  // display task; false when nothing is waiting
        for (unsigned i = 0; i < retries; ++i) {
            if (flag_.test_and_set(std::memory_order_acquire)) continue;
            const bool ok = fresh_;
            if (ok) {
                frame = frame_;
                fresh_ = false;
                drawing_round_ = round_;
                drawing_revision_ = frame.revision;
                drawing_sample_ = frame.sampled;
                drawing_lit_ = frame.lit;
            }
            flag_.clear(std::memory_order_release);
            return ok;
        }
        return false;
    }
    void finish(bool complete, Stamp stamp) {  // display owner only
        const Receipt result{drawing_round_, drawing_revision_, drawing_sample_, stamp, drawing_lit_};
        drawing_revision_ = 0;
        if (!result.revision) return;
        for (unsigned i = 0; i < retries; ++i) {
            if (flag_.test_and_set(std::memory_order_acquire)) continue;
            receipt_ = complete ? result : Receipt{};
            flag_.clear(std::memory_order_release);
            return;
        }
    }
    void displayed(Sample revision, Stamp stamp) {  // legacy replay, no round
        finish(!drawing_round_ && revision == drawing_revision_, stamp);
    }
    void receipt(Receipt& result) const {  // protection task, one try
        if (flag_.test_and_set(std::memory_order_acquire)) return;
        result = receipt_;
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
    void resync(bool high) {
        keys.resync();
        level.publish(high);
        fault.store(false, std::memory_order_release);
    }
};

constexpr Sample stale = Atom::max_gap;  // 40 ms without a physical poll: input unknown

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
    Screen::Receipt receipt_{};
    Sample seen_ = 0, revision_ = 0, acked_ = 0;
    Stamp shown_at_ = 0, acked_at_ = 0;
public:
    struct Tick { bool panel_ok; std::uint8_t key; bool high; Sample displayed; bool drawn; };
    Input(Exchange& x, bool keyboard) : x_(x), keyboard_(keyboard) {}
    // The glue reports every offered revision so receipts can be matched.
    void offered(Sample revision) { if (revision) revision_ = revision; }
    Tick take(Sample now, const Screen& screen, unsigned round = 0) {
        Tick t{false, 0, true, 0, false};
        unsigned sequence;
        t.high = x_.level.read(sequence);
        if (sequence != beat_) { beat_ = sequence; seen_ = now; }
        const bool live = now - seen_ <= stale;
        const bool fault = x_.fault.load(std::memory_order_acquire) || x_.keys.lost();
        const unsigned generation = x_.generation.load(std::memory_order_acquire);
        const bool repaired = generation != generation_;
        if (fault || repaired || !live) {
            dropping_ = true; trusted_ = false; releasing_ = 0;
        }
        generation_ = generation;
        // Atom only publishes a new receipt to the guard on idle. A low
        // already observed in this tick must not confirm a concurrent draw.
        screen.receipt(receipt_);
        t.drawn = receipt_.revision && receipt_.round == round &&
                  (!round || now - receipt_.sampled < 16000);
        if (!t.drawn || !receipt_.lit) acked_ = 0;
        else if (keyboard_ || t.high) {
            acked_ = receipt_.revision;
            acked_at_ = receipt_.stamp;
        }
        t.displayed = !round || acked_ == revision_ ? acked_ : 0;
        if (keyboard_) {
            if (acked_ && acked_ == revision_) { shown_ = true; shown_at_ = acked_at_; }
            Keys::Event event;
            if (x_.keys.take_esc(event.stamp)) t.key = Keys::esc;
            else if (live && !fault && dropping_) { dropping_ = false; releasing_ = 68; }
            if (!t.key) {
                if (releasing_) {
                    t.key = static_cast<std::uint8_t>(releasing_--);  // release codes 68..1
                    trusted_ = releasing_ == 0;
                    for (unsigned i = 0; i < Keys::size; ++i) if (!x_.keys.pop(event)) break;
                } else if (x_.keys.pop(event) && !dropping_ &&
                           !((event.raw == Keys::enter || event.raw == 128+51) && shown_ && !before(shown_at_, event.stamp))) {
                    t.key = event.raw;
                }
            }
            t.panel_ok = trusted_ && live && !fault;
        } else {
            if (live && !fault && !repaired && dropping_ && t.high) dropping_ = false;  // a held button never confirms
            t.panel_ok = live && !fault && !dropping_;
        }
        return t;
    }
};
}
