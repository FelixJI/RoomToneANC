#include "../../tools/bench/atom_mic/main/hum.h"
#include <cassert>
#include "../../tools/bench/atom_mic/main/meter.h"

int main() {
    auto run = [](float hz, unsigned windows, float second = 0.f) {
        hum::Scan scan;
        for (unsigned n = 0; n < hum::total; ++n) {
            audio::Block block{};
            for (unsigned i = 0; i < block.size(); ++i) {
                const auto t = (n * block.size() + i) * 6.283185307179586 / audio::rate;
                if (n < hum::settle) block[i] = float(.5 * std::sin(100*t));
                else if (n < hum::settle + windows*hum::segment)
                    block[i] = float(.0001 * (std::sin(hz*t) + std::sin(second*t)));
            }
            scan.add(n, block);
        }
        return scan.finish();
    };
    for (float f : {90.f, 93.f, 95.f, 99.08f, 99.65f, 100.f, 105.f, 110.f}) {
        auto r = run(f, 3);
        assert(r.stable && r.hits == 3);
        for (const auto& p : r.peaks) assert(std::abs(p.frequency - f) <= .02f);
    }
    assert(run(100, 0).hits == 0);
    assert(run(100, 1).hits == 1);
    assert(run(89.75f, 3).hits == 0 && run(110.25f, 3).hits == 0);
    assert(run(98, 3, 102).hits == 0);
    hum::Scan scan;
    for (unsigned n = 0; n < hum::total; ++n) {
        audio::Block block{};
        const unsigned w = n < hum::settle ? 0 : (n-hum::settle)/hum::segment;
        for (unsigned i = 0; i < block.size(); ++i) {
            const double t = (n*block.size()+i)*6.283185307179586/audio::rate;
            block[i] = float(.0001 * (1+.1*w) * std::sin((99.0+.04*w)*t));
        }
        scan.add(n, block);
    }
    const auto result = scan.finish();
    assert(result.stable);
    for (unsigned i = 0; i < 3; ++i) {
        assert(std::abs(result.peaks[i].frequency - (99+.04*i)) < .02);
        const double change = result.peaks[i].level_db - result.peaks[0].level_db;
        assert(std::abs(change - 20*std::log10(1+.1*i)) < .08);
    }
    assert(scan.finish().hits == 0);

    const auto reading = meter::reading(result);
    assert(history::comparable(reading) && reading.delta10 == 16);
    const auto page = meter::result(reading, meter::Saved::stored);
    assert(!std::strcmp(page.rows[1], "REPEATED") && !std::strcmp(page.rows[6], "SAVED"));
    assert(!std::strcmp(page.rows[5], "+1.6 DB"));
    unsigned lines = 0;
    assert(page.paint([&](unsigned y, const auto*, unsigned width) {
        return y == lines++ && width == 128;
    }) && lines == 128);
    assert(!meter::standby(true).paint([](unsigned y, const auto*, unsigned) { return y != 80; }));
    auto failed = meter::result(reading, meter::Saved::error);
    assert(!std::strcmp(failed.rows[6], "SAVE ERROR"));
    assert(!std::strcmp(failed.rows[7], "UNPLUG USB"));
    auto cancelled = meter::stopped({mic::Result::aborted});
    assert(!std::strcmp(cancelled.rows[3], "CANCELLED") && !cancelled.rows[2][0]);
    const auto variable = meter::reading(run(93, 1));
    assert(!history::comparable(variable) && !variable.delta10);
    const auto view = meter::result(variable, meter::Saved::memory);
    assert(!std::strcmp(view.rows[1], "VARIABLE") && !std::strcmp(view.rows[5], "RECHECK"));
    const auto quiet = meter::result(meter::reading(run(90, 0)), meter::Saved::memory);
    assert(!std::strcmp(quiet.rows[1], "UNCLEAR"));
}
