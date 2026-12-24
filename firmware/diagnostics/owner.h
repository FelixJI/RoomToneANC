#pragma once
// ADV-only owner around diagnostics.cpp (unchanged). The protection task copies
// one anonymous Snapshot per block after its decision; the display and SD
// consumers each hold one independent in-flight job and never block it.
// Everything is off until the platform supplies verified inputs. Atom must not
// include this header; the Launcher revokes before it stops ticking.
#include "diagnostics.h"
#include "../audio/port.h"
#include <atomic>
#include <cstring>
#include <type_traits>
#include <utility>
#if defined(ROOMTONE_cardputer_adv) && !ROOMTONE_cardputer_adv
#error "Diagnostics owner is ADV-only"
#endif

namespace diagnostics {
// Identity of the current mount supplied by the platform. Zero means none.
// It must change on every mount so a job dispatched before a removal can
// never reach a later card, even the same card remounted.
using Mount = std::uint64_t;

// Platform inputs copied once per block. Defaults are off or unknown; a value
// that was not measured or verified keeps its default.
struct Peripherals {
    bool reboot = false;           // protection signals.reboot
    bool show = false;             // detail view selected and the screen lit
    bool mounted = false;          // filesystem mounted and verified
    Mount mount = 0;               // instance of the current mount, 0 = none
    bool removed = false;          // card removed since the last tick, even if remounted
    int battery = -1;              // 0..100 percent, anything else shows unknown
    Record record = Record::None;  // user one-shot; Start is honored only as an edge
};

struct Counters {
    bool recording{};
    unsigned display_drops{}, sd_drops{}, undelivered{};
};

namespace detail {
template <class Job>
struct Envelope {           // dispatch context; never serialized
    Job job{};              // formatted by roomtone_screen / roomtone_summary
    ui::Sample offered{};   // owner clock at dispatch
    Mount mount{};          // SD only: instance the job was dispatched under
    bool fresh{};           // SD only: first job of a new recording
};

// Single slot, single producer (owner) and single consumer (one task).
// try_push overwrites nothing; try_pop takes the whole envelope.
template <class Job>
struct Mailbox {
    bool try_push(const Envelope<Job>& in) {
        if (full_.load(std::memory_order_acquire)) return false;
        slot_ = in;
        full_.store(true, std::memory_order_release);
        return true;
    }
    bool try_pop(Envelope<Job>& out) {
        if (!full_.load(std::memory_order_acquire)) return false;
        out = slot_;
        full_.store(false, std::memory_order_release);
        return true;
    }
    bool pending() const { return full_.load(std::memory_order_acquire); }
private:
    Envelope<Job> slot_{};
    std::atomic<bool> full_{false};
};

// Only one outstanding job per channel. The owner cannot post a new
// job until it has consumed this completion.
struct CompletionSlot {
    void report(Completion c) { value_ = c; ready_.store(true); }
    Completion take() {
        if (!ready_.load()) return {};
        const auto c = value_;
        ready_.store(false);
        return c;
    }
private:
    Completion value_{};
    std::atomic<bool> ready_{false};
};
} // namespace detail

enum class LogState : unsigned { Off, Unavailable, Denied, Pending, Writing, Stopped, Interrupted };
static_assert(std::atomic<LogState>::is_always_lock_free);

class Owner {
public:
    // Protection task, once per block, after the protection decision. Never
    // waits. Returns the counters after this tick for the status view.
    Counters tick(ui::Sample now, Snapshot state, const Peripherals& p) {
        Events e;
        e.reboot = revoked_.load(std::memory_order_acquire) || p.reboot;
        e.show = p.show;
        e.mounted = p.mounted && p.mount != 0;
        e.removed = p.removed;
        e.battery = p.battery >= 0 && p.battery <= 100 ? p.battery : -1;
        e.record = p.record;
        if (p.record == Record::Start && (start_held_ || e.reboot)) e.record = Record::None;
        start_held_ = p.record == Record::Start;
        // A real completion wins; an undelivered offer is reported as a failed
        // dispatch on the next tick.
        if (Completion c = display_done_.take(); c.id) e.display = c;
        else { e.display = undelivered_.display; undelivered_.display = {}; }
        if (Completion c = sd_done_.take(); c.id) e.sd = c;
        else { e.sd = undelivered_.sd; undelivered_.sd = {}; }
        const bool interrupted = was_recording_ && (p.mount != mount_ ||
                (pending_ && now - sent_ >= audio::rate));
        if (interrupted) e.record = Record::Stop;
        mount_ = p.mount;
        if (e.sd.id) pending_ = false;
        Offers jobs;
        roomtone_diagnostics(now, state, e, jobs);
        if (jobs.display.id && !display_.try_push({jobs.display, now, 0, false})) {
            undelivered_.display = {jobs.display.id, false};
            ++undelivered_count_;
        }
        update_log(e, jobs, interrupted);
        if (jobs.recording && !was_recording_) fresh_ = true;
        was_recording_ = jobs.recording;
        if (jobs.sd.id) {
            pending_ = true;
            sent_ = now;
            if (sd_.try_push({jobs.sd, now, p.mount, fresh_})) fresh_ = false;
            else {
                undelivered_.sd = {jobs.sd.id, false};
                ++undelivered_count_;
            }
        }
        return {jobs.recording, jobs.display_drops, jobs.sd_drops, undelivered_count_};
    }

    // Launcher exit or teardown. Permanent for this instance: every later tick
    // behaves like a reboot and consumers discard before any I/O. Reconstruct to
    // start over.
    void revoke() { revoked_.store(true, std::memory_order_release); }
    bool revoked() const { return revoked_.load(std::memory_order_acquire); }

    LogState log_state() const {
        const auto state = log_.load();
        return revoked() ? LogState::Off : state;
    }

    detail::Mailbox<Screen> display_;
    detail::Mailbox<Summary> sd_;
    detail::CompletionSlot display_done_, sd_done_;

private:
    // A cancelled ticket can occupy the slot after a fresh Start.
    // Only a matching receipt from this grant can confirm a row.
    void update_log(const Events& e, const Offers& jobs, bool interrupted) {
        const auto previous = log_.load();
        auto state = previous;
        const bool receipt = log_ticket_ && e.sd.id == log_ticket_;
        if (receipt || !jobs.recording) log_ticket_ = 0;
        if (e.reboot) state = LogState::Off;
        else if (jobs.recording) {
            if (!was_recording_) state = LogState::Pending;
            else if (receipt && e.sd.ok) state = LogState::Writing;
            if (jobs.sd.id) log_ticket_ = jobs.sd.id;
        } else if (was_recording_) {
            // A simultaneous Stop must not hide a lost or failed write.
            const bool failed = interrupted || !e.mounted || e.removed || (receipt && !e.sd.ok);
            state = e.record == Record::Stop && !failed ? LogState::Stopped : LogState::Interrupted;
        } else if (e.record == Record::Start) state = LogState::Denied;
        else if (state == LogState::Off || state == LogState::Unavailable)
            state = e.mounted ? LogState::Off : LogState::Unavailable;
        if (state != previous) log_.store(state);
    }

    std::atomic<LogState> log_{LogState::Off};
    Id log_ticket_{};
    struct { Completion display{}, sd{}; } undelivered_;
    std::atomic<bool> revoked_{false};
    bool start_held_{}, was_recording_{}, fresh_{};
    unsigned undelivered_count_{};
    Mount mount_{};
    ui::Sample sent_{};
    bool pending_{};
};

// Platform filesystem, used only from the SD task. Every call receives the
// mount instance the job was dispatched under and must refuse (return false or
// zero) when writes would reach a different instance. create opens a new file
// exclusively; an existing file is never opened for writing.
//   using Handle = ...;                     0 is invalid
//   bool current(Mount);
//   Handle create(Mount, unsigned slot);    a new file for this slot
//   bool write(Mount, Handle, const char*, unsigned size);
//   void close(Mount, Handle);             best effort, never blocks protection
// Job ids are already checked by the formatter; the filesystem must never see
// a ticket, envelope, spectrum, battery or absolute time.
template <class FileSystem>
class Consumers {
public:
    using Handle = std::decay_t<decltype(std::declval<FileSystem&>().create(Mount{}, 0u))>;
    explicit Consumers(Owner& owner, FileSystem& fs) : owner_(owner), fs_(fs) {}

    const char* log_status() const {
        switch (owner_.log_state()) {
        case LogState::Unavailable: return "SD unavailable";
        case LogState::Denied: return "SD start denied";
        case LogState::Pending: return "SD pending";
        case LogState::Writing: return "SD on, row written";
        case LogState::Stopped: return "SD stopped";
        case LogState::Interrupted: return "SD interrupted";
        default: return "SD off";
        }
    }

    // Display task. Handles at most one job; `draw` performs the physical draw
    // of the formatted text and returns false on failure. `lit` is the task's
    // own view of the backlight. Returns true if a job was handled.
    template <class Draw>
    bool display(ui::Sample now, bool lit, Draw&& draw) {
        detail::Envelope<Screen> in;
        if (!owner_.display_.try_pop(in)) return false;
        ui::Text text;
        bool ok = true;
        if (roomtone_screen(in.job, text)) {
            // Ticket current: anything short of a completed draw is a drop.
            ok = lit && !owner_.revoked() && now >= in.offered && now - in.offered < audio::rate &&
                 draw(text);
        } // else the owner already expired or cancelled this job: acknowledge
        owner_.display_done_.report({in.job.id, ok});
        return true;
    }

    // SD task. Handles at most one job; may block on the bus, never the owner.
    // Returns true if a job was handled.
    bool sd() {
        detail::Envelope<Summary> in;
        if (!owner_.sd_.try_pop(in)) return false;
        ui::Text text;
        bool ok = true;
        if (roomtone_summary(in.job, text)) ok = write(in, text.lines);
        // else: the owner already expired or cancelled this job; nothing is written
        owner_.sd_done_.report({in.job.id, ok});
        return true;
    }

    // Drop any open file without touching the card. For a platform that has
    // already unmounted or torn down the bus.
    void forget() { open_ = Handle{}; }

private:
    static bool whitelisted(const char* line) {
        unsigned field = 0, commas = 0;
        for (const char* p = line; *p; ++p) {
            if (*p >= '0' && *p <= '9') { ++field; continue; }
            if (*p == ',' && field) { field = 0; ++commas; continue; }
            if (*p == '\n' && field && commas == 2 && p[1] == 0) return true;
            return false;
        }
        return false;
    }

    bool write(const detail::Envelope<Summary>& in, const char* line) {
        if (owner_.revoked() || !fs_.current(in.mount)) return false;
        const auto size = unsigned(std::strlen(line));
        if (size >= sizeof ui::Text::lines || !whitelisted(line)) return false;
        if (open_ && (in.fresh || open_mount_ != in.mount)) {
            fs_.close(open_mount_, open_);
            open_ = Handle{};
        }
        if (!open_) {
            // Bounded exclusive search; an existing file is never reopened.
            for (unsigned attempt = 0; attempt < 16; ++attempt) {
                const auto slot = next_slot_;
                next_slot_ = (next_slot_ + 1) & 255;
                if (owner_.revoked() || !fs_.current(in.mount)) return false;
                open_ = fs_.create(in.mount, slot);
                if (open_) { open_mount_ = in.mount; break; }
            }
            if (!open_) return false;
        }
        // Exclusive creation may have stalled across a withdrawal.
        ui::Text current{};
        if (owner_.revoked() || !roomtone_summary(in.job,current) || !fs_.current(in.mount)) return false;
        if (!fs_.write(in.mount, open_, line, size)) {
            fs_.close(open_mount_, open_);
            open_ = Handle{};
            return false;
        }
        return true;
    }

    Owner& owner_;
    FileSystem& fs_;
    Handle open_{};
    Mount open_mount_{};
    unsigned next_slot_{};
};
// Display-task state. A cached line belongs only to this revision.
struct HistoryDisplay {
    char last[40]{};  // frequency bins and battery only, never the write receipt
    ui::Sample revision{}, sampled{};
    template<class IO,class Paint>
    bool draw(IO& io,const ui::Frame& frame,ui::Text& text,Paint paint) {
        const bool show=frame.lit && frame.choice==ui::Choice::History;
        if(!show || frame.revision!=revision || frame.sampled-sampled>=audio::rate)
            last[0]=0;
        bool painted=false, success=false;
        auto render=[&] {
            if (!show) return paint(text.lines,frame.lit);
            // The diagnostic preview is cached for one second. Read the
            // current SD result on every normal frame, even with no preview.
            char combined[sizeof text.lines + sizeof last + 32];
            const int n=std::snprintf(combined,sizeof combined,"%s\n%s%s%s",
                                      text.lines,io.log_status(),last[0] ? "\n" : "",last);
            return n>=0 && unsigned(n)<sizeof combined && paint(combined,true);
        };
        io.display(frame.sampled,show,[&](const ui::Text& detail) {
            const auto size=std::strlen(detail.lines);
            if (size>=sizeof last) return false;
            std::memcpy(last,detail.lines,size+1);
            sampled=frame.sampled;
            revision=frame.revision;
            painted=true;
            success=render();
            if(!success) last[0]=0;
            return success;
        });
        return painted ? success : render();
    }
};
} // namespace diagnostics
