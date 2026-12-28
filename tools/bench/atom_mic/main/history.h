#pragma once
#include "companions.h"
#include <algorithm>
#include <array>
#include <cstdint>

namespace history {
constexpr unsigned slots = 8;

inline bool valid_period(unsigned hundredths) {
    return hundredths >= 46 && hundredths <= 271;
}
using Words = std::array<std::uint32_t, 6>;
enum class Fetch { empty, found, error };

struct Reading {
    std::array<unsigned, 3> hz100{}; // Zero denotes a window with no candidate.
    int delta10{};
    unsigned period100{}; // For two peaks, hz100 holds low, high and zero.
    bool uncertain{};
    hum::Companions companions{};
};

inline bool comparable(const Reading& value) {
    if (value.period100 || value.uncertain) return false;
    const auto ends = std::minmax_element(value.hz100.begin(), value.hz100.end());
    return *ends.first >= 9000 && *ends.second <= 11000 && *ends.second - *ends.first <= 50;
}

struct Entry {
    std::uint32_t id{};
    Reading value{};
};

class Journal {
    // HUM3 on little-endian ESP32: format, id, three frequencies and
    // delta10 + 1800. Never persist object padding or signed representations.
    static constexpr std::uint32_t format = 0x334d5548;
    // PAIR uses the final word for the period. MIX1 preserves three
    // inconclusive windows with no delta. Never reinterpret HUM3.
    static constexpr std::uint32_t pair = 0x52494150, mixed = 0x3158494d;
    // HARM stores flags in bits 12 and 13 above the biased delta (0..3600).
    static constexpr std::uint32_t related = 0x4d524148, half = 1u<<12, twice = 1u<<13;
    std::array<Entry, slots> entries{};
    std::uint32_t latest{};

    static bool valid(const Reading& value) {
        for (unsigned f : value.hz100)
            if (f && (f < 9000 || f > 11000)) return false;
        if ((value.companions.half || value.companions.twice) && !comparable(value)) return false;
        const unsigned period = value.period100;
        if (period) {
            const auto& hz = value.hz100;
            if (value.delta10 || value.uncertain || !hz[0] || hz[0] >= hz[1] || hz[2] ||
                !valid_period(period)) return false;
            // Check agreement of gap and inverse period, allowing for
            // fit tolerance and rounding both frequencies and duration.
            const unsigned gap = hz[1] - hz[0];
            return gap >= 36 && gap <= 211 && (gap-9)*period <= 10000 && (gap+9)*period >= 10000;
        }
        return value.delta10 == 0 ||
               (value.delta10 >= -1800 && value.delta10 <= 1800 && comparable(value));
    }

    void append(const Reading& value) {
        ++latest;
        entries[latest % slots] = {latest, value};
    }

public:
    unsigned size() const { return latest < slots ? latest : slots; }

    const Entry* at(unsigned ago) const {
        return ago < size() ? &entries[(latest - ago) % slots] : nullptr;
    }

    template<class Store>
    bool load(Store& store) {
        Journal next;
        for (unsigned slot = 0; slot < slots; ++slot) {
            Words data{};
            const auto state = store.read(slot, data);
            if (state == Fetch::empty) continue;
            if (state != Fetch::found || !data[1] || data[1] % slots != slot) return false;
            Reading value{{data[2], data[3], data[4]}};
            if (data[0] == format && data[5] <= 3600) value.delta10 = int(data[5]) - 1800;
            else if (data[0] == pair && data[5]) value.period100 = data[5];
            else if (data[0] == mixed && !data[5]) value.uncertain = true;
            else if (data[0] == related && (data[5] & (half | twice))) {
                const auto delta = data[5] & ~(half | twice);
                if (delta > 3600) return false;
                value.delta10 = int(delta) - 1800;
                value.companions = {bool(data[5] & half), bool(data[5] & twice)};
            } else return false;
            if (!valid(value)) return false;
            next.entries[slot] = {data[1], value};
            if (data[1] > next.latest) next.latest = data[1];
        }
        // Until full the sequence must start at 1. After wrap every
        // slot must contain the corresponding member of the latest eight.
        for (unsigned ago = 0; ago < next.size(); ++ago)
            if (next.at(ago)->id != next.latest - ago) return false;
        *this = next;
        return true;
    }

    template<class Store>
    bool save(Store& store, const Reading& value) {
        if (latest == UINT32_MAX || !valid(value)) return false;
        const auto id = latest + 1;
        const unsigned slot = id % slots;
        const auto flags = (value.companions.half ? half : 0u) | (value.companions.twice ? twice : 0u);
        const auto tag = value.period100 ? pair : value.uncertain ? mixed : flags ? related : format;
        const auto payload = tag == pair || tag == mixed ? value.period100 :
                             flags | std::uint32_t(value.delta10 + 1800);
        const Words data{tag, id, value.hz100[0], value.hz100[1], value.hz100[2], payload};
        Words check{};
        if (!store.write(slot, data) || !store.commit() ||
            store.read(slot, check) != Fetch::found || check != data) return false;
        append(value);
        return true;
    }

    bool keep(const Reading& value) {
        if (latest == UINT32_MAX || !valid(value)) return false;
        append(value);
        return true;
    }
};
}
