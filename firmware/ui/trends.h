#pragma once
#include "../../dsp/tracker/band.h"
#include <cmath>
#include <cstdint>

namespace ui {
struct Point {
    bool valid{}, external{};
    float hz{}, mic_db{};
};

// The same block cannot contribute to both clocks.
enum class PeakState { None, Candidate, Confirmed };

struct Summary {
    std::uint64_t events{}, current{}, total{}, candidate_only{}, on{}, off{}, faults{}, evicted{}, ended{};
    std::uint32_t drops{}, count{};
    float low{}, high{}, drift{};
};

// Owned by the guard. Never expose pointers into the ring to another task.
class Trends {
    using Clock = std::uint64_t;
    static constexpr unsigned capacity = 16;
    Point ring_[capacity]{};
    Summary s_{};
    Clock epoch_{}, prev_{}, saved_{};
    unsigned head_{};
    std::uint32_t baseline_{};
    float first_{};
    bool initialized_{}, seen_{}, locked_{};

    void finish(Clock now) {
        if (s_.current) {
            s_.off = now - epoch_;
            ++s_.ended;
            s_.current = 0;
        }
    }

public:
    void clear(Clock now, std::uint32_t drops) {
        *this = {};
        initialized_ = true;
        epoch_ = now;
        baseline_ = drops;
    }
    void update(Clock now, PeakState peak, float hz, float mic_db, bool external,
                std::uint32_t drops, bool locked, bool manual = false) {
        if (!initialized_) clear(now, drops);
        if (seen_ && now - prev_ != 128) finish(prev_ + 128);
        prev_ = now;
        const bool fault = locked && !manual;
        if (fault && !locked_) ++s_.faults;
        locked_ = fault;
        s_.drops = drops - baseline_;
        if (peak == PeakState::Candidate && !locked) s_.candidate_only += 128;
        const bool valid = peak == PeakState::Confirmed && !locked &&
                           std::isfinite(mic_db) && roomtone::in_band(hz);
        if (valid) {
            if (!s_.current) {
                ++s_.events;
                s_.on = now - epoch_;
            }
            if (!s_.total) first_ = s_.low = s_.high = hz;
            if (hz < s_.low) s_.low = hz;
            if (hz > s_.high) s_.high = hz;
            s_.drift = hz - first_;
            s_.total += 128;
            s_.current += 128;
        } else finish(now);

        if (!locked && (!seen_ || now - saved_ >= 8000)) {
            saved_ = now;
            ring_[head_] = valid ? Point{true, external, hz, mic_db} : Point{};
            head_ = (head_ + 1) % capacity;
            if (s_.count < capacity) ++s_.count;
            else ++s_.evicted;
        }
        seen_ = true;
    }
    Summary summary() const { return s_; }
    Point recent(unsigned age) const {
        return age < s_.count ? ring_[(head_ + capacity - age - 1) % capacity] : Point{};
    }
};
static_assert(sizeof(Trends) <= 384);
} // namespace ui
