#pragma once
#include <cstdint>
#include <limits>
#include <array>

namespace audio {
// Permit for exactly one block, built by the protection owner from the ticket
// it produced for that block. All times are on the Guard's absolute clock:
// `first` is the first output sample index, `deadline` the latest serial
// completion. The transport binds `first` to its own relative capture index
// once per session and re-checks everything before every TX commit.
struct Permit {
    std::uint64_t session{};   // Guard session that opened this port (0 = never)
    std::uint64_t first{};     // absolute first sample of this block on the Guard clock
    std::uint64_t deadline{};  // absolute microseconds by which the write must complete
    bool active{};             // ui::active(mode): calibration or control only
    std::uint64_t epoch{};     // transport authorization generation when this permit was issued
};
constexpr Permit revoked{};

// Full scale 1.0 maps to 0x7fffffff. Outside (-1, 1) saturates, never wraps.
// Invalid offers are rejected upstream. Non-finite input here fails silent too.
inline constexpr std::int32_t full_scale = 0x7fffffff;
inline constexpr std::int32_t to_i32(float x) {
    constexpr auto limit = std::numeric_limits<float>::max();
    if (!(x >= -limit && x <= limit)) return 0;
    if (x <= -1.0f) return -full_scale;
    if (!(x < 1.0f)) return full_scale;
    return static_cast<std::int32_t>(x * static_cast<float>(full_scale));
}
template<std::size_t N>
void stereo(const std::array<float, N>& block, std::array<std::int32_t, N * 2>& slots) {
    for (std::size_t i = 0; i < N; ++i)
        slots[2 * i] = slots[2 * i + 1] = to_i32(block[i]);
}
template<class Block>
bool finite(const Block& b) {
    for (float x : b) if (!(x == x && x <= 1 && x >= -1)) return false;
    return true;
}
}  // namespace audio
