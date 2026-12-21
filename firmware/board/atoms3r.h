#pragma once
#include "es8311.h"

namespace atoms3r {
struct Board {
    static constexpr int sda = 38, scl = 39;
    static constexpr int din = 7, ws = 6, dout = 5, bck = 8;
    static constexpr int codec_address = 0x18, expander_address = 0x43;

    // Local panel, provenance only. The user button (GPIO41, idle high) is
    // the AtomS3R+Echo Base documentation; display pins follow the M5Stack table.
    // Panel initialization and backlight control are not bench verified.
    struct Keyboard {
        static constexpr int button = 41;
        static constexpr bool verified = true;
    };
    struct Display {
        static constexpr int reset = 48, dc = 42, mosi = 21, sclk = 15, cs = 14;
        static constexpr int backlight = -1;  // LP5562_W: address unchecked
        static constexpr unsigned width = 128, height = 128, hz = 40000000;
        static constexpr bool verified = false;
    };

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
