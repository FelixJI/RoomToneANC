#include "diagnostics.h"
#include "../audio/port.h"
#include <atomic>

namespace diagnostics {
namespace {
static_assert(std::atomic<Id>::is_always_lock_free);

// Only the owner mutates the channels. Workers can check cancellation
// without touching any owner data besides the published ticket.
struct Channel {
    std::atomic<Id> live{0};
    Id serial{};
    enum State { Idle, Pending, Cancelled } state{};
    unsigned drops{};
    ui::Sample next{};

    bool current(Id id) const { return id && live.load() == id; }

    void expire() {
        if (live.load()) {
            ++drops;
            live.store(0);
        }
    }

    void cancel() {
        expire();
        if (state == Pending) state = Cancelled;
        next = 0;
    }

    bool failed(Completion done) {
        if (state == Idle || done.id != serial) return false;
        const bool failed = state == Pending && !done.ok;
        state = Idle;
        if (!done.ok && live.load()) ++drops;
        live.store(0);
        return failed;
    }

    Id offer(ui::Sample now) {
        if (now < next) return 0;
        next = now + audio::rate;
        if (state != Idle || serial == UINT32_MAX) {
            // Expire the old snapshot, but keep the channel occupied
            // until delivery is acknowledged, even across cancellation.
            expire();
            ++drops;
            return 0;
        }
        state = Pending;
        live.store(++serial);
        return serial;
    }
};

Channel display, sd;
bool recording{};
ui::Sample origin{};
} // namespace

void roomtone_diagnostics(ui::Sample now, Snapshot state, Events events, Offers& out) {
    out = {};
    display.failed(events.display);
    if (events.reboot || !events.show) display.cancel();
    else if (Id id = display.offer(now)) out.display = {id, state.bands, events.battery};

    const bool failed = sd.failed(events.sd);
    const bool unavailable = !events.mounted || events.removed;
    if (events.reboot || events.record == Record::Stop || unavailable || failed) {
        if (unavailable && sd.state != Channel::Pending && !failed &&
            (recording || events.record == Record::Start)) ++sd.drops;
        sd.cancel();
        recording = false;
    } else if (!recording && events.record == Record::Start) {
        recording = true;
        origin = now;
    }
    if (recording) {
        if (Id id = sd.offer(now)) {
            const double hz = state.locked_hz;
            const auto decihz = roomtone::in_band(hz) ? unsigned(hz * 10 + 0.5) : 0;
            out.sd = {id, unsigned((now - origin) / audio::rate), decihz, state.mode};
        }
    }
    out.recording = recording;
    out.display_drops = display.drops;
    out.sd_drops = sd.drops;
}

bool roomtone_screen(Screen job, ui::Text& text) {
    text = {};
    if (!display.current(job.id)) return false;
    char bars[12]{}, percent[12] = "unknown";
    bool known = false;
    for (unsigned i = 0; i < job.bands.size(); ++i) {
        bars[i] = ".123456789"[job.bands[i] <= 9 ? job.bands[i] : 0];
        known |= bars[i] != '.';
    }
    if (job.battery >= 0 && job.battery <= 100)
        std::snprintf(percent, sizeof percent, "%d%%", job.battery);
    std::snprintf(text.lines, sizeof text.lines, "90-110 Hz\n%s\nBattery %s",
                  known ? bars : "unknown", percent);
    return display.current(job.id);
}

bool roomtone_summary(Summary job, ui::Text& text) {
    text = {};
    if (!sd.current(job.id)) return false;
    std::snprintf(text.lines, sizeof text.lines, "%u,%u,%u\n",
                  job.seconds, job.decihz, unsigned(job.mode));
    return sd.current(job.id);
}
} // namespace diagnostics
