#pragma once
#include "probe.h"
#include "duplex.h"

namespace mic {
struct MutedBoard : bench::Board {
    template<class Bus, class Device>
    static bool prepare(Bus bus, Device& amp, Device& codec) {
        // After the expander mute and DAC volume checks, explicitly keep
        // the DAC powered down and the output switch at reset defaults.
        return bench::Board::prepare(bus, amp, codec) &&
               codec.set(0x12, 0x02) && codec.set(0x13, 0x40);
    }
};

constexpr unsigned vmid_reads = 3;
template<class Channel, class Registers, class Pause, class Stop>
bool clocked(Channel& rx, Channel& tx, Registers& codec, Pause pause, Stop stop) {
    if (stop() || !rx.enable() || stop() || !tx.enable() || stop() ||
        !codec.write(0x0d, 1)) return false;
    // ES8311 p.18: 01 is charging, 10 is normal. A different upper
    // power bit or a failed read invalidates the entire attempt.
    for (unsigned i = 0; i < vmid_reads; ++i) {
        std::uint8_t actual{};
        if (stop() || !codec.read(0x0d, actual)) return false;
        if (actual == 0x02) return true;
        if (actual != 0x01) return false;
        if (i+1 < vmid_reads) pause();
    }
    return false;
}

// Only the zero-session operations are exposed. Check the actual buffer
// as well as the permit at the last interface before the DMA driver.
template<class Link>
class ZeroOnly : private Link {
public:
    using Link::open;
    using Link::read;
    using Link::release;
    using Link::overflowed;
    using Link::disable;
    using Link::clear;
    audio::Reason write_checked(const audio::Block& data, const audio::Permit* permit,
                                const std::atomic<unsigned>& epoch) {
        if (permit || data != audio::Block{}) return audio::Reason::invalid;
        return Link::write_checked({}, nullptr, epoch);
    }
};
}
