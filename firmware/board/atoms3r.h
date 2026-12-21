#pragma once

// C126-V1B + A166. Documentation only until the bench checks in docs/board.md.
namespace atoms3r {
constexpr int sda = 38, scl = 39;
constexpr int din = 7, ws = 6, dout = 5, bck = 8;
constexpr int codec_address = 0x18;
constexpr int expander_address = 0x43;
}  // namespace atoms3r
