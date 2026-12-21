#pragma once
#include "es8311.h"
#include "port.h"

namespace cardputer_adv {
// M5CardputerAdv v1.0, sheet 3. HP_DET gates NS4150B in hardware.
// No external amp expander. U8 analog MEMS feeds MIC1P/MIC1N.
struct Board {
    static constexpr int sda = 8, scl = 9;
    static constexpr int bck = 41, din = 46, ws = 43, dout = 42;
    static constexpr int codec_address = 0x18;

    // Local panel, provenance only. The keyboard shares the codec's I2C0
    // (SDA 8 / SCL 9) and never creates a second bus: docs/ui.md and
    // docs/launcher.md, both citing the vendor CardputerADV table.
    struct Keyboard {
        static constexpr int address = 0x34, interrupt = 11;
        static constexpr bool verified = true;
    };
    // Vendor Cardputer-Adv pin table checked; not verified against
    // the schematic in this offline session, so the display stays disabled.
    struct Display {
        static constexpr int backlight = 38, reset = 33, dc = 34, mosi = 35, sclk = 36, cs = 37;
        static constexpr unsigned width = 240, height = 135, hz = 40000000;
        static constexpr bool verified = false;
    };

    template<class Bus, class Device>
    static bool prepare(Bus bus, Device&, Device& codec) {
        // M5Unified::_microphone_enabled_cb_cardputer_adv. ADC clocks only,
        // analog MIC with minimum PGA, unity ADC volume. Keep DAC and HP off.
        return codec.attach(bus, codec_address) &&
               es8311::configure_adc(codec, {0xba, 0x10, 0xbf}) &&
               codec.set(0x12, 0x02) && codec.set(0x13, 0x40);
    }
};

extern "C" bool cardputer_adv_run_muted(audio::Action action, audio::Snapshot& result);
}  // namespace cardputer_adv
