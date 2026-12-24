#pragma once
#include "../ui/panel.h"
#include "../../dsp/tracker/tracker.h"

namespace diagnostics {
using Id = std::uint32_t;
enum class Record { None, Start, Stop }; // one-shot user actions

struct Completion {
    Id id{}; // zero means no event
    bool ok{};
};

struct Events {
    bool reboot{}, show{}, mounted{}, removed{}; // latch removal even if already remounted
    int battery = -1;
    Record record{};
    Completion display{}, sd{};
};

struct Snapshot {
    ui::Mode mode;
    roomtone::Spectrum bands;
    double locked_hz;
};

inline Snapshot snapshot(ui::Mode mode, const roomtone::Estimate& estimate) {
    return {mode, estimate.bands, estimate.confirmed() ? estimate.hz : 0};
}

struct Screen {
    Id id{};
    roomtone::Spectrum bands{};
    int battery{};
};

struct Summary {
    Id id{}; // internal completion ticket, never serialized
    unsigned seconds{}, decihz{};
    ui::Mode mode{};
};

struct Offers {
    Screen display{};
    Summary sd{};
    bool recording{};
    unsigned display_drops{}, sd_drops{};
};

// One owner per device. Send each nonzero offer by value to its own
// consumer. Report even failed dispatches as completions on the next tick.
extern "C" void roomtone_diagnostics(ui::Sample now, Snapshot state, Events events, Offers& out);
// Consumer tasks format locally, immediately before I/O. False discards
// the job. Never pass the job structure or the ticket to the filesystem.
extern "C" bool roomtone_screen(Screen job, ui::Text& text);
extern "C" bool roomtone_summary(Summary job, ui::Text& text);
} // namespace diagnostics
