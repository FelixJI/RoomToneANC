#pragma once
#include <cstdint>

// C126-V1B + A166. See docs/board.md for clock derivation and bench gaps.
namespace atoms3r {
constexpr int sda = 38, scl = 39;
constexpr int din = 7, ws = 6, dout = 5, bck = 8;
constexpr int codec_address = 0x18;
constexpr int expander_address = 0x43;

// M5Atomic-EchoBase 0d4e074, pi4ioe_init + mute. Set the mute latch
// BEFORE making outputs active. Never write the example's all-high latch.
template<class Registers>
bool mute_amp(Registers& io) {
    return io.set(0x05, 0) && io.set(0x03, 0x6f) && io.set(0x07, 0);
}

// M5Atomic-EchoBase src/es8311.cpp, SCK = 16000 * 2 * 32.
// Configure ADC only. Omit DAC power-up and headphone enable.
template<class Registers>
bool configure_adc(Registers& codec) {
    if (!codec.write(0x00, 0x1f)) return false;
    codec.wait_reset();
    if (!codec.write(0x00, 0) || !codec.write(0x00, 0x80)) return false;
    constexpr std::uint8_t settings[][2] = {
        {0x31, 0x60}, {0x32, 0},             // both DAC mute bits, minimum volume
        {0x01, 0xbf}, {0x02, 0x10},         // SCK, pre-div 1 and multiplier x4
        {0x03, 0x10}, {0x04, 0x10}, {0x05, 0},
        {0x06, 3}, {0x07, 0}, {0x08, 0xff}, // BCLK /4, LRCK /256
        {0x09, 0x10}, {0x0a, 0x10},         // I2S, 32 bits, normal WS
        {0x0d, 1}, {0x0e, 2}, {0x1c, 0x6a},
        {0x14, 0x10}, {0x16, 0}, {0x17, 0xbf}, // analog MIC, unity PGA and scale
    };
    for (const auto& pair : settings)
        if (!codec.set(pair[0], pair[1])) return false;
    return true;
}
}  // namespace atoms3r
