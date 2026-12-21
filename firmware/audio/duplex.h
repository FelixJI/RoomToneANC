#pragma once
#include <array>
#include <cstdint>

namespace audio {
constexpr unsigned rate = 16000;
using Block = std::array<float, 128>;
constexpr unsigned period_us = static_cast<unsigned>(Block{}.size()) * 1000000 / rate;

enum class Reason { none, reset, initialization, gap, timeout, disconnected, invalid };
struct Status {
    bool running;
    Reason reason;
    std::uint64_t blocks;
    std::uint64_t samples;
};

// One owner, one borrowed frame at a time. No callbacks into UI or serial.
// A returned reference is valid only until the next operation on this port.
struct Frame {
    std::uint64_t sequence{};
    std::uint64_t first_sample{};
    Block input{};
    Block output{};
};

class SilentDuplex {
public:
    bool start(bool initialized) {
        reset();
        if (!initialized) return stop(Reason::initialization);
        state_ = {true, Reason::none, 0, 0};
        return true;
    }

    void reset() {
        stop(Reason::reset);
        state_.blocks = state_.samples = 0;
    }

    // Simulated shared RX/TX clock. A missing block is reported explicitly
    // by the clock owner, even when the microphone never completes its read.
    bool tick(std::uint64_t sequence, const Block* mic, unsigned elapsed_us) {
        if (!state_.running) return false;
        if (elapsed_us > period_us) return stop(Reason::timeout);
        if (!mic) return stop(Reason::disconnected);
        if (sequence != state_.blocks) return stop(Reason::gap);
        for (float x : *mic)
            if (!(x > -1 && x < 1)) return stop(Reason::invalid);

        frame_.sequence = sequence;
        frame_.first_sample = state_.samples;
        frame_.input = *mic;
        frame_.output.fill(0);
        ++state_.blocks;
        state_.samples += mic->size();
        return true;
    }

    const Frame& frame() const { return frame_; }
    Status status() const { return state_; }

private:
    bool stop(Reason why) {
        frame_ = {};
        state_.running = false;
        state_.reason = why;
        return false;
    }

    Status state_{false, Reason::reset, 0, 0};
    Frame frame_{};
};
}  // namespace audio
