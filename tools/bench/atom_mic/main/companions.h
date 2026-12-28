#pragma once

namespace hum {
// A frequency relationship, with no inference about a shared source.
struct Companions {
    bool half{}, twice{};

    const char* label() const {
        if (half && twice) return "0.5X + 2X";
        if (half) return "ALSO 0.5X";
        if (twice) return "ALSO 2X";
        return "REPEATED";
    }
};
}
