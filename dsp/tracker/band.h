#pragma once

namespace roomtone {
inline constexpr int band_low_hz = 90;
inline constexpr int band_high_hz = 110;

constexpr bool in_band(double hz) {
    return hz >= band_low_hz && hz <= band_high_hz;
}
}  // namespace roomtone
