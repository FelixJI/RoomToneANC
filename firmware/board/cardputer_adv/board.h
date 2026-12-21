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
