#pragma once
#include "es8311.h"

namespace atoms3r {
struct Board {
    static constexpr int sda = 38, scl = 39;
    static constexpr int din = 7, ws = 6, dout = 5, bck = 8;
    static constexpr int codec_address = 0x18, expander_address = 0x43;

    template<class Bus, class Device>
    static bool prepare(Bus bus, Device& amp, Device& codec) {
        // M5Atomic-EchoBase 0d4e074: latch mute before enabling outputs.
        return amp.attach(bus, expander_address) &&
               amp.set(0x05, 0) && amp.set(0x03, 0x6f) && amp.set(0x07, 0) &&
               codec.attach(bus, codec_address) &&
               es8311::configure_adc(codec, {0xbf, 0x10, 0xbf});
    }
};
}  // namespace atoms3r
