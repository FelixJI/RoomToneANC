#pragma once
#include <cstdint>

namespace cardputer_adv {
enum class Fifo { Empty, Pending, Fault };

// Recheck after draining. A new key can arrive before the status read.
// Even when events are pending, a failed read or overflow takes precedence.
template<class Read>
Fifo recheck(Read read) {
    std::uint8_t count{}, status{};
    if (!read(0x03, count) || !read(0x02, status) ||
        (count & 15) > 10 || (status & 8)) return Fifo::Fault;
    return (count & 15) || (status & 1) ? Fifo::Pending : Fifo::Empty;
}
}
