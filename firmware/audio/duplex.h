#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <type_traits>
#include "output.h"

namespace audio {
// A bus without a monotonic clock can never confirm a deadline, so it never
// carries a non-zero block.
template<class B, class = void> struct has_clock : std::false_type {};
template<class B> struct has_clock<B, std::void_t<decltype(std::declval<const B&>().now())>> : std::true_type {};
constexpr unsigned rate = 16000;
using Block = std::array<float, 128>;
constexpr unsigned period_us = static_cast<unsigned>(Block{}.size()) * 1000000 / rate;

enum class Reason { none, reset, initialization, gap, timeout, disconnected, invalid, cleanup };

// All writers and revokers must run on the same executor. Prepare buffers
// outside this interval. submit() is a single zero-wait transfer.
template<class Executor, class Submit>
Reason submit_current(Executor& executor, const Permit* permit,
                      const std::atomic<unsigned>& epoch, Submit submit) {
    if (!executor.enter()) return Reason::invalid;
    Reason result = Reason::none;
    if (permit && executor.now() >= permit->deadline) result = Reason::timeout;
    else if (executor.overflowed() || (permit && epoch.load() != permit->epoch)) result = Reason::gap;
    else {
        result = submit();
        if (result == Reason::none && permit && executor.now() >= permit->deadline)
            result = Reason::timeout;
    }
    executor.leave();
    if (permit && epoch.load() != permit->epoch) return Reason::gap;
    return result;
}
// Why the last non-zero offer did not reach TX. Digital evidence only.
enum class Refusal { none, inactive, session, time, value, revoked, late, written };
struct Status {
    bool running{};
    Reason reason{Reason::reset};
    std::uint64_t blocks{};   // frames fully read and written
    std::uint64_t samples{};  // first relative sample of the next frame
    bool digital_clear{true};  // No outstanding DMA or retained frame. Never acoustic evidence.
    std::uint64_t applied_blocks{};  // non-zero offers actually written to TX
    float applied_peak{};            // largest |sample| written (digital)
    std::uint64_t applied_first{};   // relative first sample of the last applied offer
    bool denied{};                   // last non-zero offer was refused (zero written)
    Refusal refusal{Refusal::none};
    std::uint64_t session{};         // Guard session bound at start (0 = muted only)
    std::uint64_t origin{};          // Guard absolute first sample of relative frame 0
    bool bound{};                    // origin known
};

struct Frame {
    std::uint64_t sequence{};
    std::uint64_t first_sample{};
    Block input{};
    Block output{};
};

struct Completion {
    std::uint64_t generation;
    std::uint64_t sequence;
    const Block* input;  // Non-null transfers one lease, including on error.
    Reason error;
    unsigned processing_us{};  // Excludes blocking for the shared clock.
};

// Bus owns the transport. One task owns both Bus and Duplex for their lifetime.
// read/write are synchronous. now() is the Guard clock in microseconds.
// Nothing in the driver calls back into Duplex.
template<class Bus>
class Duplex {
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    static constexpr Block zero_{};

public:
    explicit Duplex(Bus& bus) : bus_(bus) {}
    Duplex(const Duplex&) = delete;
    Duplex& operator=(const Duplex&) = delete;

    // session 0 (default, run_muted) can never carry a non-zero block.
    bool start(std::uint64_t session = 0) {
        if (state_.reason != Reason::reset || state_.running) return false;
        state_.digital_clear = false;
        state_.session = session;
        if (!bus_.open(++generation_)) return stop(Reason::initialization);
        state_.running = true;
        state_.reason = Reason::none;
        // The epoch is monotonic for the lifetime of the port: a permit issued
        // before any revocation never becomes valid again after a re-open.
        return true;
    }

    bool reset() {
        if (state_.session) revoke();
        if (!state_.digital_clear) stop(Reason::reset);
        if (!state_.digital_clear) return false;
        state_ = {};
        bound_ = false;
        origin_ = 0;
        return true;
    }

    // Protection owner, any task: atomically withdraw every outstanding permit.
    // The serial owner re-checks the epoch after the blocking read and before
    // TX commit. A changed epoch locks the port; the old block is never written.
    void revoke() { epoch_.fetch_add(1, std::memory_order_acq_rel); }
    std::uint64_t epoch() const { return epoch_.load(std::memory_order_acquire); }
    bool bound() const { return bound_; }
    std::uint64_t origin() const { return origin_; }

    bool tick() { return tick(revoked, zero_); }

    // Serial owner only. Exactly one frame is read and one block written per
    // call. The offer is consumed here, never queued. Any of: inactive permit,
    // session mismatch, unbound or mismatched time, non-finite value, epoch
    // change during the read, or a late write of a non-zero block -> digital
    // zero for this frame (and a lockout where listed).
    bool tick(const Permit& permit, const Block& offer) {
        if (!state_.running) return false;
        const auto before = epoch();
        const Completion rx = bus_.read();
        // The protection owner may have revoked while read blocked.
        if (epoch_.load(std::memory_order_acquire) != before) return refuse(Refusal::revoked, Reason::gap, rx.input);
        if (rx.error != Reason::none) return stop(rx.error, rx.input);
        if (rx.processing_us > period_us) return stop(Reason::timeout, rx.input);
        if (!rx.input) return stop(Reason::disconnected);
        if (rx.generation != generation_ || rx.sequence != state_.blocks)
            return stop(Reason::gap, rx.input);
        for (float x : *rx.input)
            if (!(x > -1 && x < 1)) return stop(Reason::invalid, rx.input);

        frame_.sequence = rx.sequence;
        frame_.first_sample = state_.samples;
        frame_.input = *rx.input;
        frame_.output.fill(0);
        // Bind the relative capture index to the Guard clock exactly once per
        // session: frame 0 is served by the request whose ticket.first is now.
        if (!bound_ && rx.sequence == 0 && state_.session && permit.session == state_.session) {
            origin_ = permit.first;
            bound_ = true;
        }
        state_.denied = false;
        state_.refusal = Refusal::none;
        bool granted = false;
        Refusal why = Refusal::none;
        if (offer != zero_) {
            why = !permit.active ? Refusal::inactive
                 : !(state_.session && permit.session == state_.session) ? Refusal::session
                 : !bound_ ? Refusal::time
                 : permit.first != origin_ + frame_.first_sample ? Refusal::time
                 : !finite(offer) ? Refusal::value : Refusal::none;
            if (why == Refusal::none) {
                // Issued before a revocation that already happened (request still
                // queued when protection locked): stale, lock, never write.
                if (permit.epoch != before) return refuse(Refusal::revoked, Reason::gap, rx.input);
                if constexpr (has_clock<Bus>::value) {
                    // Late non-zero output would be a stale block. Do not write it.
                    if (bus_.now() >= permit.deadline) return refuse(Refusal::late, Reason::timeout, rx.input);
                } else why = Refusal::late;
            }
            granted = why == Refusal::none;
        }
        state_.denied = !granted && why != Refusal::none;
        state_.refusal = why;
        if (granted) frame_.output = offer;
        if (granted && epoch() != before)
            return refuse(Refusal::revoked, Reason::gap, rx.input);
        const auto error = commit(bus_, frame_.output, granted ? &permit : nullptr, 0);
        if (error != Reason::none) {
            // Disable before releasing: a failed write never frees the frame first.
            if (granted) { state_.refusal = Refusal::written; state_.denied = true; }
            return stop(error, rx.input);
        }
        bus_.release(rx.input);
        if (granted) {
            ++state_.applied_blocks;
            state_.applied_first = frame_.first_sample;
            for (float x : offer) state_.applied_peak = std::max(state_.applied_peak, std::abs(x));
        }
        ++state_.blocks;
        state_.samples += frame_.input.size();
        return true;
    }

    // Borrowed only until the next operation. Status is a value snapshot.
    const Frame& frame() const { return frame_; }
    Status status() const {
        auto s = state_;
        s.bound = bound_;
        s.origin = origin_;
        return s;
    }

private:
    // Drivers with a separate conversion stage recheck at the DMA boundary.
    template<class B>
    auto commit(B& b, const Block& data, const Permit* p, int)
        -> decltype(b.write_checked(data, p, std::declval<const std::atomic<unsigned>&>())) {
        return b.write_checked(data, p, epoch_);
    }
    Reason commit(Bus& b, const Block& data, const Permit*, long) { return b.write(data); }

    bool refuse(Refusal why, Reason reason, const Block* lease) {
        state_.refusal = why;
        state_.denied = true;
        return stop(reason, lease);
    }
    bool stop(Reason why, const Block* lease = nullptr) {
        state_.running = false;
        const bool disabled = bus_.disable();
        if (lease) bus_.release(lease);
        frame_ = {};
        state_.digital_clear = disabled && bus_.clear();
        state_.reason = state_.digital_clear ? why : Reason::cleanup;
        bound_ = false;
        origin_ = 0;
        return false;
    }

    Bus& bus_;
    Status state_{};
    Frame frame_{};
    std::uint64_t generation_{}, origin_{};
    bool bound_{false};
    std::atomic<unsigned> epoch_{0};
};
}  // namespace audio
