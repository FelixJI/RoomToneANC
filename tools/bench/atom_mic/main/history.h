#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace history {
constexpr unsigned slots = 8;
using Words = std::array<std::uint32_t, 6>;
enum class Fetch { empty, found, error };

struct Reading {
    std::array<unsigned, 3> hz100{}; // Zero denotes a window with no candidate.
    int delta10{};
};

inline bool comparable(const Reading& value) {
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
    std::array<Entry, slots> entries{};
    std::uint32_t latest{};

    static bool valid(const Reading& value) {
        for (unsigned f : value.hz100)
            if (f && (f < 9000 || f > 11000)) return false;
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
            if (state != Fetch::found || data[0] != format || !data[1] ||
                data[1] % slots != slot || data[5] > 3600) return false;
            Reading value{{data[2], data[3], data[4]}, int(data[5]) - 1800};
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
        const Words data{format, id, value.hz100[0], value.hz100[1], value.hz100[2],
                         std::uint32_t(value.delta10 + 1800)};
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
