#pragma once
#include "history.h"
#include "hum.h"
#include "probe.h"
#include "../../../../firmware/ui/font5x7.h"
#include <cstdio>
#include <cstring>

namespace meter {
// At most two progress updates a second. The tenth interval ends
// with the result page, only after shutdown has been confirmed.
constexpr unsigned steps = 9, step_blocks = hum::total / (steps + 1);
static_assert(step_blocks * (steps + 1) == hum::total && step_blocks * audio::period_us >= 500000);

enum class Action { none, measure, latest, next, back };

class Key {
    bench::Button button;
    unsigned held{};
public:
    // Poll every 20 ms. Count a hold only after a debounced press.
    // Entering or leaving the log never starts a measurement.
    Action sample(bool pressed, bool log) {
        if (button.phase == 2 && pressed && held < 30) ++held;
        if (button.sample(pressed) != bench::Result::ready) return Action::none;
        const bool hold = held == 30;
        *this = {};
        if (log) return hold ? Action::back : Action::next;
        return hold ? Action::latest : Action::measure;
    }
};

enum class Saved { memory, stored, error };

template<class Store>
class Archive {
    Store backend;
    bool loaded{}, failed{};
public:
    history::Journal journal;
    const bool persistent = backend.declared();

    bool load() {
        if (failed) return false;
        if (persistent && !loaded && (!backend.open() || !journal.load(backend))) {
            failed = true;
            return false;
        }
        loaded = true;
        return true;
    }
    Saved save(const history::Reading& value) {
        if (load() && (persistent ? journal.save(backend, value) : journal.keep(value)))
            return persistent ? Saved::stored : Saved::memory;
        failed = true;
        return Saved::error;
    }
};

// Eight rows of ten 2x glyphs. A failed transfer aborts the entire page.
struct Page {
    char rows[8][11]{};
    bool alert{};
    unsigned values{};
    template<class Draw>
    bool paint(Draw draw) const {
        // RGB565 in SPI byte order. Keep window indices in a separate
        // column. All states use text as well as colour.
        constexpr std::uint16_t white=0xffff, cyan=0xff07, amber=0xc0fb, muted=0x74a4;
        constexpr std::uint16_t warning_bar=0x8130, action_bar=0x4401;
        for (unsigned r = 0; r < 8; ++r) {
            const bool window = r >= 2 && r < 2+values;
            unsigned length = 0;
            while (length <= 10 && rows[r][length]) ++length;
            if (length > 10) return false;
            const unsigned left = window ? 4 : 65 - 6*length;
            const bool warning = alert && (r <= 1 || r == 3 || r == 7);
            const std::uint16_t color = warning ? amber : r == 7 || (r == 1 && values) ? cyan :
                                        r == 0 || r == 6 ? muted : white;
            if (!ui::raster(rows[r], 60, 8, [&](unsigned y, const std::uint16_t* src, unsigned) {
                std::uint16_t line[128]{};
                if (r == 7) std::fill_n(line, 128, alert ? warning_bar : action_bar);
                for (unsigned x = 0; x < length*6; ++x) {
                    if (!src[x]) continue;
                    const bool label = window && (x < 6 || x >= 48);
                    line[left+2*x] = line[left+2*x+1] = label ? muted : color;
                }
                const unsigned start = r*16+y*2;
                return draw(start, line, 128) && draw(start+1, line, 128);
            })) return false;
        }
        return true;
    }
};

inline Page standby(bool persistent) {
    Page page{{"ROOMTONE", "RX/TX OFF", "", "90-110 HZ", "6.4 SEC", "", "HOLD LOG", "TAP TEST"}};
    std::strcpy(page.rows[5], persistent ? "LOCAL LOG" : "RAM ONLY");
    return page;
}

inline Page measuring() {
    // Leave row 5 empty for the progress segments.
    return {{"OUT OFF", "MIC TEST", "", "MEASURING", "6.4 SEC", "", "", "PRESS STOP"}};
}

inline Page stopped(const mic::Summary& report) {
    const bool fatal = report.result == mic::Result::cleanup;
    Page p{{"RX/TX OFF", "STOPPED", "", "", "", "NOT SAVED", "", "TAP RETRY"}, true};
    if (fatal) {
        std::strcpy(p.rows[0], "STOP FAIL");
        std::strcpy(p.rows[1], "CHECK MIC");
        std::strcpy(p.rows[7], "UNPLUG USB");
    } else {
        const char* reason = report.result == mic::Result::aborted ? "CANCELLED" :
                             report.result == mic::Result::flat ? "FLAT INPUT" :
                             report.reason == audio::Reason::timeout ? "TOO LATE" :
                             report.reason == audio::Reason::gap ? "DATA GAP" :
                             report.reason == audio::Reason::invalid ? "BAD INPUT" :
                             report.reason == audio::Reason::initialization ? "INIT FAIL" : "MIC ERROR";
        std::strcpy(p.rows[3], reason);
        std::strcpy(p.rows[6], "HOLD LOG");
    }
    return p;
}

inline history::Reading reading(const hum::Scan::Result& scan) {
    if (scan.beat.detected())
        return {{scan.beat.low100, scan.beat.high100, 0}, 0, scan.beat.period100};
    history::Reading out{};
    out.uncertain = scan.beat.uncertain;
    out.companions = scan.companions;
    for (unsigned i = 0; i < out.hz100.size(); ++i) {
        const auto& p = scan.peaks[i];
        if (p.candidate) out.hz100[i] = unsigned(std::lround(p.frequency * 100));
    }
    if (history::comparable(out))
        out.delta10 = int(std::lround((scan.peaks[2].level_db - scan.peaks[0].level_db)*10));
    return out;
}

inline Page result(const history::Reading& value, Saved saved) {
    Page p{{"RX/TX OFF", "", "", "", "", "RECHECK", "", "TAP TEST"}};
    const bool pair = history::valid_period(value.period100);
    p.values = pair ? 2 : 3;
    bool any = false;
    for (unsigned i = 0; i < value.hz100.size(); ++i) {
        if (i == p.values) break;
        const unsigned f = value.hz100[i];
        if (f >= 9000 && f <= 11000) {
            std::snprintf(p.rows[2+i], 11, "%u %3u.%02uHZ", i+1, f/100, f%100);
            any = true;
        } else std::snprintf(p.rows[2+i], 11, "%u    --", i+1);
    }
    if (pair) {
        std::strcpy(p.rows[1], "TWO PEAKS");
        std::strcpy(p.rows[4], "RISE-FALL");
        std::snprintf(p.rows[5], 11, "%u.%02u SEC", value.period100/100%10, value.period100%100);
    } else if (value.uncertain) {
        std::strcpy(p.rows[1], "UNCERTAIN");
    } else if (history::comparable(value)) {
        std::strcpy(p.rows[1], value.companions.label());
        std::snprintf(p.rows[5], 11, "%+.1f DB", value.delta10/10.);
    } else std::strcpy(p.rows[1], any ? "VARIABLE" : "UNCLEAR");
    std::strcpy(p.rows[6], saved == Saved::stored ? "SAVED" :
                           saved == Saved::memory ? "RAM ONLY" : "SAVE ERROR");
    if (saved == Saved::error) {
        p.alert = true;
        std::strcpy(p.rows[7], "UNPLUG USB");
    }
    return p;
}

inline Page record(const history::Journal& journal, unsigned ago) {
    const auto* entry = journal.at(ago);
    if (!entry) return {{"RX/TX OFF", "NO LOG", "", "", "", "", "", "TAP BACK"}};
    auto page = result(entry->value, Saved::memory);
    std::snprintf(page.rows[0], 11, "LOG%u/%u OFF", (ago+1)%10, journal.size()%10);
    std::strcpy(page.rows[6], "HOLD BACK");
    std::strcpy(page.rows[7], journal.at(ago+1) ? "TAP NEXT" : "TAP BACK");
    return page;
}
}
