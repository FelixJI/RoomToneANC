#pragma once
#include <array>
#include <cstdint>

namespace audio {
constexpr unsigned rate = 16000;
using Block = std::array<float, 128>;
constexpr unsigned period_us = static_cast<unsigned>(Block{}.size()) * 1000000 / rate;

enum class Reason { none, reset, initialization, gap, timeout, disconnected, invalid, cleanup };
struct Status {
    bool running{};
    Reason reason{Reason::reset};
    std::uint64_t blocks{};
    std::uint64_t samples{};
    bool digital_clear{true};  // No outstanding DMA or retained frame. Never acoustic evidence.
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
// read/write are synchronous. Nothing in the driver calls back into Duplex.
template<class Bus>
class Duplex {
public:
    explicit Duplex(Bus& bus) : bus_(bus) {}
    Duplex(const Duplex&) = delete;
    Duplex& operator=(const Duplex&) = delete;

    bool start() {
        if (state_.reason != Reason::reset || state_.running) return false;
        state_.digital_clear = false;
        if (!bus_.open(++generation_)) return stop(Reason::initialization);
        state_.running = true;
        state_.reason = Reason::none;
        return true;
    }

    bool reset() {
        if (!state_.digital_clear) stop(Reason::reset);
        if (!state_.digital_clear) return false;
        state_ = {};
        return true;
    }

    bool tick() {
        if (!state_.running) return false;
        const Completion rx = bus_.read();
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
        const auto error = bus_.write(frame_.output);
        if (error != Reason::none) return stop(error, rx.input);
        bus_.release(rx.input);
        ++state_.blocks;
        state_.samples += frame_.input.size();
        return true;
    }

    // Borrowed only until the next operation. Status is a value snapshot.
    const Frame& frame() const { return frame_; }
    Status status() const { return state_; }

private:
    bool stop(Reason why, const Block* lease = nullptr) {
        state_.running = false;
        const bool disabled = bus_.disable();
        if (lease) bus_.release(lease);
        frame_ = {};
        state_.digital_clear = disabled && bus_.clear();
        state_.reason = state_.digital_clear ? why : Reason::cleanup;
        return false;
    }

    Bus& bus_;
    Status state_{};
    Frame frame_{};
    std::uint64_t generation_{};
};
}  // namespace audio
