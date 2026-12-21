#pragma once
#include <cstdint>

namespace es8311 {
struct Input {
    std::uint8_t clocks;
    std::uint8_t mic_pga;
    std::uint8_t volume;
};

// M5Atomic-EchoBase src/es8311.cpp, SCK = 16000 * 2 * 32.
// Configure ADC only. Omit DAC power-up and headphone enable.
template<class Registers>
bool configure_adc(Registers& codec, Input input) {
    if (!codec.write(0x00, 0x1f)) return false;
    codec.wait_reset();
    if (!codec.write(0x00, 0) || !codec.write(0x00, 0x80)) return false;
    const std::uint8_t settings[][2] = {
        {0x31, 0x60}, {0x32, 0},             // both DAC mute bits, minimum volume
        {0x01, input.clocks}, {0x02, 0x10},         // SCK, pre-div 1 and multiplier x4
        {0x03, 0x10}, {0x04, 0x10}, {0x05, 0},
        {0x06, 3}, {0x07, 0}, {0x08, 0xff}, // BCLK /4, LRCK /256
        {0x09, 0x10}, {0x0a, 0x10},         // I2S, 32 bits, normal WS
        {0x0d, 1}, {0x0e, 2}, {0x1c, 0x6a},
        {0x14, input.mic_pga}, {0x16, 0}, {0x17, input.volume},
    };
    for (const auto& pair : settings)
        if (!codec.set(pair[0], pair[1])) return false;
    return true;
}
// With a fresh zero-filled ring, arm RX before starting BCLK.
// Reassert analog power with SCK running before exposing a frame.
template<class Channel, class Registers>
bool start(Channel& rx, Channel& tx, Registers& codec) {
    return rx.enable() && tx.enable() && codec.set(0x0d, 1);
}
}  // namespace es8311
