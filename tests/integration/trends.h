#pragma once
#include "../../firmware/ui/trends.h"
#include <stdexcept>

inline void test_trends() {
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("trend accounting"); };
    ui::Trends stats;
    const std::uint64_t start = ~std::uint64_t(0) - 255;
    for (unsigned i = 0; i < 256; ++i) {
        bool valid = i < 64 || (i >= 126 && i < 200);
        stats.update(start + 128*i, valid, i < 64 ? 99.5f : 100.25f,
                     i < 64 ? -12.f : -36.f, i >= 126, 12 + i/64, i >= 210);
    }
    auto s = stats.summary();
    check(s.events == 2 && s.ended == 2 && !s.current && s.total == (64+74)*128);
    check(s.on == 126*128 && s.off == 200*128 && s.low == 99.5f && s.high == 100.25f);
    check(s.drift == .75f && s.drops == 3 && s.faults == 1 && s.count == 4);
    check(stats.recent(0).valid && stats.recent(1).external && stats.recent(1).mic_db == -36);
    check(!stats.recent(3).external && stats.recent(3).mic_db == -12 && !stats.recent(4).valid);
    for (unsigned i = 256; i < 1600; ++i) stats.update(start + 128*i, false, 0, 0, false, 15, true);
    check(stats.recent(0).valid && stats.summary().count == 4 && stats.summary().faults == 1);
    stats.clear(90000, 20);
    check(!stats.summary().events && !stats.recent(2).valid);
    for (unsigned i = 0; i < 630000; ++i)
        stats.update(90000 + 128*i, false, 0, 0, false, 20, false);
    s = stats.summary();
    check(!s.events && !s.total && !s.drops && !s.faults && s.count == 16 && s.evicted == 9984);
    for (unsigned i : {0u, 1u, 4u}) stats.update(90000000 + i*128, true, 100, -19, false, 21, false);
    s = stats.summary();
    check(s.events == 2 && s.current == 128 && s.total == 384 && s.off == 90000000 - 90000 + 256);
}
