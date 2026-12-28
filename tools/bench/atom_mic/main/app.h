#pragma once
#include "meter.h"

namespace meter {
// The same owner runs on the LCD target and in the synthetic key replay.
// A false return is terminal, including an unconfirmed shutdown.
template<class Store>
class App {
    Archive<Store> archive;
    Key key;
    hum::Scan scan;
    unsigned ago{};
    bool browsing{}, locked{};

    template<class Screen>
    bool paint(Screen& screen, const Page& page, bool cleared = true) {
        if (!screen.show(page)) {
            screen.blank(cleared);
            locked = true;
        }
        return !locked;
    }
public:
    template<class Screen>
    bool start(Screen& screen, bool key_ready) {
        if (locked) return false;
        if (!key_ready) {
            locked = true;
            return paint(screen, {{"RX/TX OFF", "KEY ERROR", "", "", "", "", "", "UNPLUG USB"}, true});
        }
        return paint(screen, standby(archive.persistent));
    }

    template<class Screen, class Bus, class Level, class Wait>
    bool poll(Screen& screen, Bus& bus, mic::StopLatch& cancel, Level level, Wait wait) {
        if (locked) return false;
        cancel.begin_poll();
        auto pressed = [&] { return cancel.active(level()); };
        const auto action = key.sample(pressed(), browsing);
        if (action == Action::none) return true;
        if (action == Action::latest) {
            if (!archive.load()) {
                locked = true;
                return paint(screen, {{"RX/TX OFF", "LOG ERROR", "", "", "", "", "", "UNPLUG USB"}, true});
            }
            ago = 0;
            browsing = true;
            return paint(screen, record(archive.journal, ago));
        }
        if (action == Action::next || action == Action::back) {
            if (action == Action::next && archive.journal.at(++ago))
                return paint(screen, record(archive.journal, ago));
            browsing = false;
            return paint(screen, standby(archive.persistent));
        }

        if (!paint(screen, measuring())) return false;
        bool visible = true;
        static_assert(hum::settle == mic::hum_settle);
        const auto report = mic::collect<hum::total, hum::settle>(bus,
            [&] { return !visible || pressed(); }, wait,
            [&](unsigned i, const audio::Block& input) {
                scan.add(i, input);
                if (i+1 < hum::total && (i+1) % step_blocks == 0)
                    visible = screen.progress(i / step_blocks);
            });
        // Always consume/reset the partial scan before another press.
        const auto result = scan.finish();
        const bool cleared = report.result != mic::Result::cleanup;
        if (!visible) {
            screen.blank(cleared);
            locked = true;
            return false;
        }
        if (report.result != mic::Result::complete) {
            locked = !cleared;
            return paint(screen, stopped(report), cleared);
        }
        // Remove PRESS STOP before crossing the storage boundary. A
        // press during a slow transfer still discards this measurement.
        if (!paint(screen, {{"RX/TX OFF", "CHECKING", "", "", "", "", "", "WAIT"}})) return false;
        if (pressed()) return paint(screen, stopped({mic::Result::aborted}));
        const auto summary = reading(result);
        const auto saved = archive.save(summary);
        locked = saved == Saved::error;
        return paint(screen, meter::result(summary, saved));
    }
};
}
