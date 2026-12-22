#pragma once

#include <cstdint>
#include <cstdio>
#include "trends.h"

namespace ui {
using Sample = std::uint64_t;  // monotonic 16 kHz clock, independent of DMA resets
enum class Mode { Muted, Listening, Calibrating, Controlling, Locked, Waiting, Withdraw, Recur };
enum class Choice { Status, Calibrate, Enable, Continuous, Reset, Dark, History, Clear, Exit, WebOnce, WebRepeat, Maintain, Network, Forget };
enum class Request { None, Stop, Calibrate, Enable, Continuous, Cancel, Reset, Clear, Exit, Maintain, Network, Forget };

struct Event {
    Request request;
    Sample sample;
};

struct Status {
    Mode mode = Mode::Muted;
    float hz = 0, prominence_db = 0, confidence = 0;
    float relative_db = 0, output_fraction = 0;
    std::uint32_t drops = 0;
    const char* reason = "";  // static string, including rejection or stop cause
    bool single{}, calibrated{}, candidate{}, valid{}, external{};
    unsigned remaining{}, age{};
    Summary summary{};
    Point past{};
    const char* notice{};
};

struct Frame {
    Status status;
    Choice choice;
    bool lit;
    Sample revision;
    Sample sampled{};
};

// Format only in the display task. Keep lines short for the smaller LCD.
// Use short ASCII reason codes for this view, full reasons on serial.
struct Text {
    char lines[256]{};
};

inline Text render(const Frame& frame) {
    Text text;
    if (!frame.lit) return text;
    if (frame.status.notice) {
        std::snprintf(text.lines, sizeof text.lines, "%s", frame.status.notice);
        return text;
    }
    const char* mode = "Unknown";
    switch (frame.status.mode) {
    case Mode::Muted: mode = "Muted"; break;
    case Mode::Listening: mode = "Listening"; break;
    case Mode::Calibrating: mode = "Calibrating"; break;
    case Mode::Controlling: mode = "Controlling"; break;
    case Mode::Locked: mode = "Lockout"; break;
    case Mode::Waiting: mode = frame.status.single ? "Wait once" : "Wait repeat"; break;
    case Mode::Withdraw: mode = "Withdraw"; break;
    case Mode::Recur: mode = "Recur"; break;
    }
    const char* action = "Status";
    switch (frame.choice) {
    case Choice::Status: break;
    case Choice::Maintain: action = "OTA? Confirm"; break;
    case Choice::WebOnce: action = "Web: Single?"; break;
    case Choice::WebRepeat: action = "Web: Repeat?"; break;
    case Choice::Calibrate: action = "Calibrate"; break;
    case Choice::Enable: action = "Single"; break;
    case Choice::Continuous: action = "Continuous"; break;
    case Choice::Reset: action = "Reset"; break;
    case Choice::Dark: action = "Screen off"; break;
    case Choice::History: action = "History"; break;
    case Choice::Network: action = "USB setup?"; break;
    case Choice::Forget: action = "Clear network?"; break;
    case Choice::Clear: action = "Clear stats"; break;
#if ROOMTONE_LAUNCHER
    case Choice::Exit: action = "Exit? Enter"; break;
#else
    case Choice::Exit: break;
#endif
    }
    const auto& s = frame.status;
    const auto& a = s.summary;
    if (frame.choice == Choice::History) {
        char point[64] = "--";
        if (s.past.valid)
            std::snprintf(point, sizeof point, "%s %.2f Hz\nMic %.1f dBFS",
                          s.past.external ? "Ext" : "Mic", s.past.hz, s.past.mic_db);
        char range[64] = "--";
        if (a.total)
            std::snprintf(range, sizeof range, "%.2f..%.2f Hz\nDrift %+.3f Hz", a.low, a.high, a.drift);
        std::snprintf(text.lines, sizeof text.lines,
                      "History -%u/%u\n%s\n%s\nEvents %llu\nNow %.2f s\nSum %.2f s\nDrop %u Fault %llu",
                      s.age, unsigned(a.count), point, range, (unsigned long long)a.events,
                      double(a.current)/16000, double(a.total)/16000, unsigned(a.drops), (unsigned long long)a.faults);
        return text;
    }
    char data[112] = "-- Hz\nMic -- dBFS\nPeak -- dB\nConf --";
    if (s.valid)
        std::snprintf(data, sizeof data, "%.2f Hz %s\nMic %.1f dBFS\nPeak %.1f dB\nConf %.2f",
                      s.hz, s.external ? "Ext" : "Mic", s.relative_db, s.prominence_db, s.confidence);
    char window[24] = "";
    if (s.mode == Mode::Recur) std::snprintf(window, sizeof window, " %us", s.remaining);
    std::snprintf(text.lines, sizeof text.lines,
                  "%s%s\n> %s\n%.16s\n%s\nCal %s %s\nEvents %llu\nDrop %u Fault %llu", mode, window, action,
                  s.reason ? s.reason : "", data, s.calibrated ? "Y" : "N",
                  s.valid ? "Locked" : s.candidate ? "Candidate" : "--", (unsigned long long)a.events,
                  unsigned(a.drops), (unsigned long long)a.faults);
    return text;
}

// Delayed consumers must discard stale frames without acknowledging them.
inline Text render(const Frame& frame, Sample now) {
    if (!frame.lit || now - frame.sampled < 16000) return render(frame);
    return Text{"Stale"};
}

struct Capabilities {
    bool keyboard, serial_details, battery, sd;
    bool launcher_exit = false;
};

inline bool active(Mode mode) {
    return mode == Mode::Calibrating || mode == Mode::Controlling;
}

// Armed by a manual confirmation. Output stays zero until a fresh re-check.
inline bool armed(Mode mode) {
    return mode == Mode::Waiting || mode == Mode::Withdraw || mode == Mode::Recur;
}

// Owned by the protection task. Pass copies of frames to slow consumers.
// A confirmation requires feedback from a completed draw of this selection.
class Panel {
public:
    bool frame(Sample now, Status status, Frame& out) {
        sync(status.mode);
        if (sent_ && now - last_frame_ < 8000) return false;
        sent_ = true;
        last_frame_ = now;
        out = {status, choice_, lit_, revision_, now};
        return true;
    }

    bool offered() const { return choice_ == Choice::Maintain || choice_ == Choice::WebOnce || choice_ == Choice::WebRepeat; }
    bool offer(unsigned id) {
        if (!lit_ || choice_ != Choice::Status || mode_ != Mode::Listening) return false;
        select((id & 2) ? Choice::Maintain : (id & 1) ? Choice::WebOnce : Choice::WebRepeat);
        return true;
    }
    void invalidate() { select(Choice::Status, lit_); }
    bool showing(Sample revision) const { return lit_ && revision == revision_; }
    void displayed(Sample revision) {
        if (revision == revision_) visible_ = lit_;
    }

protected:
    Mode mode_ = Mode::Muted;
    Choice choice_ = Choice::Status;
    bool lit_ = true;
    bool visible_ = false;
    Sample revision_ = 1;

    void select(Choice choice, bool lit = true) {
        choice_ = choice;
        lit_ = lit;
        visible_ = false;
        ++revision_;
    }

    void sync(Mode mode) {
        if (mode != mode_) {
            mode_ = mode;
            select(Choice::Status, lit_);
        }
    }

    Event stop(Sample now) {
        select(Choice::Status, lit_);
        return {Request::Stop, now};
    }

    Event cancel(Sample now) {
        select(Choice::Status, lit_);
        return {Request::Cancel, now};
    }

    Event confirm(Sample now) {
        Request result = Request::None;
        if (visible_) {
            if (mode_ == Mode::Listening && choice_ == Choice::Calibrate)
                result = Request::Calibrate;
            if (mode_ == Mode::Listening && (choice_ == Choice::Enable || choice_ == Choice::WebOnce))
                result = Request::Enable;
            if (mode_ == Mode::Listening && (choice_ == Choice::Continuous || choice_ == Choice::WebRepeat))
                result = Request::Continuous;
            if (mode_ == Mode::Listening && choice_ == Choice::Maintain)
                result = Request::Maintain;
            if (mode_ == Mode::Listening && choice_ == Choice::Network) result = Request::Network;
            if (mode_ == Mode::Listening && choice_ == Choice::Forget) result = Request::Forget;
            if (mode_ == Mode::Listening && choice_ == Choice::Clear)
                result = Request::Clear;
#if ROOMTONE_LAUNCHER
            if (mode_ == Mode::Locked && choice_ == Choice::Exit) result = Request::Exit;
#endif
            if (mode_ == Mode::Locked && choice_ == Choice::Reset)
                result = Request::Reset;
        }
        select(Choice::Status, !(visible_ && choice_ == Choice::Dark));
        return {result, now};
    }

private:
    bool sent_{};
    Sample last_frame_{};
};

class Adv : public Panel {
public:
#if ROOMTONE_LAUNCHER
    static constexpr Capabilities capabilities{true, true, true, true, true};
#else
    static constexpr Capabilities capabilities{true, true, true, true};
#endif
    static constexpr int interrupt_gpio = 11;

    Sample history_revision() const { return lit_ && choice_==Choice::History ? revision_ : 0; }
    unsigned age() const { return age_; }

    // Raw TCA8418 FIFO, bit 7 = down. Track each physical key across mode
    // changes so another key's release never re-arms a held Enter or Esc.
    [[nodiscard]] Event key(Sample now, Mode mode, std::uint8_t raw) {
        sync(mode);
        const Event none{Request::None, now};
        const int code = raw & 127;
        if (code == 0 || code > 68 || (code - 1) % 10 >= 8) return none;
        if (!(raw & 128)) {
            down_[code] = false;
            return none;
        }
        if (down_[code]) return none;
        down_[code] = true;
        if (code == 1 && active(mode)) return stop(now);
        if (code == 1 && armed(mode)) return cancel(now);
        for (int other = 1; other <= 68; ++other) {
            if (other != code && down_[other]) {
                select(Choice::Status, lit_);
                return none;
            }
        }
        if (!lit_) {
            select(Choice::Status);
            return none;
        }
        switch (code) {
        case 1: case 5: select(Choice::Status); break;  // Esc, 1
        case 11: if (mode == Mode::Listening) select(Choice::Calibrate); break;
        case 15: if (mode == Mode::Listening) select(Choice::Enable); break;
        case 31: if (mode == Mode::Listening) select(Choice::Continuous); break;
        case 21: if (mode == Mode::Locked) select(Choice::Reset); break;
        case 25: select(Choice::Status, false); break;
        case 35:
            if (mode == Mode::Listening || mode == Mode::Controlling || mode == Mode::Locked) {
                age_ = choice_ == Choice::History ? (age_ + 1) % 16 : 0;
                select(Choice::History);
            }
            break;
        case 61: if (mode == Mode::Listening) select(Choice::Network); break;
        case 65: if (mode == Mode::Listening) select(Choice::Forget); break;
        case 41: if (mode == Mode::Listening) select(Choice::Clear); break;
#if ROOMTONE_LAUNCHER
        case 45: if (mode == Mode::Locked) select(Choice::Exit); break;
#endif
        case 67: return confirm(now);  // Enter
        }
        return none;
    }

private:
    unsigned age_{};
    bool down_[69]{};
};

class Atom : public Panel {
public:
    static constexpr Capabilities capabilities{false, true, false, false};
    static constexpr int button_gpio = 41;
    static constexpr Sample debounce = 480, hold = 12800, max_gap = 640;

    // GPIO level, active low. A stop never waits for debounce. At boot,
    // wait for stable idle before accepting any ordinary gesture.
    [[nodiscard]] Event poll(Sample now, Mode mode, bool high) {
        sync(mode);
        const Event none{Request::None, now};
        if (now - last_ > max_gap || revision_ != press_revision_) pending_ = false;
        last_ = now;
        if (high) {
            if (!releasing_) {
                released_ = now;
                releasing_ = true;
            }
            if (now - released_ >= debounce) {
                if (pending_ && released_ - pressed_ >= debounce &&
                    released_ - pressed_ < hold) advance();
                pending_ = down_ = false;
                ready_ = true;
            }
            return none;
        }
        // One observed high re-arms the stop edge. Ordinary gestures
        // still require a stable release before another press.
        const bool falling = !down_ || releasing_;
        if (releasing_ && down_) pending_ = false;
        releasing_ = false;
        if (falling && active(mode)) {
            down_ = true;
            return stop(now);
        }
        if (falling && armed(mode)) {
            down_ = true;
            return cancel(now);
        }
        if (!down_) {
            down_ = true;
            if (!ready_) return none;
            if (!lit_) {
                select(Choice::Status);
                return none;
            }
            pending_ = true;
            pressed_ = now;
            press_revision_ = revision_;
            seen_ = visible_;
        }
        if (pending_ && now - pressed_ >= hold) {
            pending_ = false;
            if (seen_) return confirm(now);
            select(Choice::Status);
        }
        return none;
    }

private:
    void advance() {
        if (choice_ == Choice::Status && mode_ == Mode::Listening)
            select(Choice::Calibrate);
        else if (choice_ == Choice::Calibrate)
            select(Choice::Enable);
        else if (choice_ == Choice::Enable)
            select(Choice::Continuous);
        else if (choice_ == Choice::Status && mode_ == Mode::Locked)
            select(Choice::Reset);
        else if (choice_ == Choice::Dark)
            select(mode_ == Mode::Listening ? Choice::Clear : Choice::Status);
        else if (choice_ == Choice::Clear)
            select(Choice::Network);
        else if (choice_ == Choice::Network)
            select(Choice::Forget);
        else if (choice_ == Choice::Forget)
            select(Choice::Status);
        else
            select(Choice::Dark);
    }

    Sample pressed_ = 0, released_ = 0, last_ = 0, press_revision_ = 0;
    bool down_ = false, pending_ = false, releasing_ = false;
    bool ready_ = false, seen_ = false;
};
}  // namespace ui
