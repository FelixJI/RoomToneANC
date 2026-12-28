#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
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

// A display-only decision at zero seconds, never a control request.
enum class DeadlineCheck : std::uint8_t { Unmatched, Checking, Late };

struct Status {
    Mode mode = Mode::Muted;
    float hz = 0, prominence_db = 0, confidence = 0;
    float relative_db = 0, output_fraction = 0;
    std::uint32_t drops = 0;
    const char* reason = "";  // static string, including rejection or stop cause
    bool single{}, calibrated{}, candidate{}, valid{}, external{}, verifying{}, after_quiet{};
    DeadlineCheck deadline_check{};
    unsigned remaining{}, age{};
    Summary summary{};
    Point past{};
    float reference_hz{};  // This mismatch only. Never a control input.
    const char* notice{};
};

enum class Reference { None, Calibration, Previous };

inline Reference comparison(const Status& s) {
    if (!s.valid || !s.candidate || !s.calibrated || s.external || s.verifying ||
        s.output_fraction != 0 || !s.reason) return Reference::None;
    const std::string_view why = s.reason;
    if ((s.mode == Mode::Listening || s.mode == Mode::Waiting) && why == "frequency")
        return Reference::Calibration;
    if ((s.mode == Mode::Waiting || s.mode == Mode::Recur) && why == "low_cal")
        return Reference::Calibration;
    if (s.mode == Mode::Recur) {
        if (why == "cal_frequency") return Reference::Calibration;
        if (why == "event_frequency" || why == "low_event") return Reference::Previous;
    }
    return Reference::None;
}

// The tracker reports whole mHz. Reject contradictory display data, never
// re-evaluate the guard. Two peaks compatible with one calibration can
// differ by at most 100 mHz.
inline Reference reference(const Status& s) {
    if (!roomtone::in_band(s.reference_hz) || !roomtone::in_band(s.hz)) return Reference::None;
    const auto source = comparison(s);
    const auto gap = std::abs(std::lround(1000.0 * s.hz) - std::lround(1000.0 * s.reference_hz));
    if (gap <= 50 || (source == Reference::Previous && gap > 100)) return Reference::None;
    return source;
}

// The last action is a display hint, never a command or a live detector result.
enum class Feedback : std::uint8_t { None, NoPeak, NoCal, Frequency, Cancelled, Expired };
constexpr unsigned feedback_span = 3 * 16000;

struct Frame {
    Status status;
    Choice choice;
    bool lit;
    bool button{}, repeat{};
    Feedback feedback{};
    Sample revision;
    Sample sampled{};
    std::uint16_t feedback_age{};  // elapsed samples since the action, not the draw
};

// Format only in the display task. Keep lines short for the smaller LCD.
// Use short ASCII reason codes for this view, full reasons on serial.
struct Text {
    char lines[256]{};
};

// Keep room for the ADV diagnostic footer and the Atom pairing line.
struct DisplayCount {
    char text[9]{};
    explicit DisplayCount(std::uint64_t value) {
        if (value > 9999999) std::snprintf(text, sizeof text, "9999999+");
        else std::snprintf(text, sizeof text, "%u", unsigned(value));
    }
};

// Eight characters leave room for the history footer. One 8 ms block
// displays as 0.01 s. Long runs use whole seconds and the same count cap.
struct DisplaySeconds {
    char text[9]{};
    explicit DisplaySeconds(Sample samples) {
        if (samples / 16000 >= 99999)
            std::snprintf(text, sizeof text, "%s", DisplayCount(samples / 16000).text);
        else
            std::snprintf(text, sizeof text, "%.2f", double(samples) / 16000);
    }
};

// Match the station's three-decimal report before omitting a trailing
// zero. Rounding the same float to two places can disagree with the phone.
struct DisplayReading {
    char text[8]{};  // longest report is 110.000
    explicit DisplayReading(float value) {
        const int n = std::snprintf(text, sizeof text, "%.3f", value);
        if (n <= 0 || unsigned(n) >= sizeof text || !std::isfinite(value)) text[0] = 0;
        else if (text[n-1] == '0') text[n-1] = 0;
    }
};

inline const char* outcome(const Frame& f, bool comparing) {
    // Keep the rejection, but do not suggest retrying against a live mismatch.
    if (comparing) {
        if (f.feedback == Feedback::NoPeak) return "Cal blocked\nNo lock at confirm";
        if (f.feedback == Feedback::NoCal)
            return f.repeat ? "Repeat blocked\nWas verifying" : "Single blocked\nWas verifying";
        if (f.feedback == Feedback::Frequency)
            return f.repeat ? "Repeat blocked\nHz changed" : "Single blocked\nHz changed";
    }
    switch (f.feedback) {
    case Feedback::NoPeak: return f.status.valid ? "Cal blocked\nNo lock at confirm\nCheck peak, retry"
                                                : "Cal blocked\nWait for stable peak";
    case Feedback::NoCal:
        if (f.status.calibrated)
            return f.repeat ? "Repeat blocked\nWas verifying\nCal ready, reselect"
                            : "Single blocked\nWas verifying\nCal ready, reselect";
        if (f.status.verifying)
            return f.repeat ? "Repeat blocked\nWait for cal check" : "Single blocked\nWait for cal check";
        return f.repeat ? "Repeat blocked\nCalibrate first" : "Single blocked\nCalibrate first";
    case Feedback::Frequency: return f.repeat ? "Repeat blocked\nHz changed, check cal" : "Single blocked\nHz changed, check cal";
    case Feedback::Cancelled: return "Wait cancelled";
    case Feedback::Expired: return "Single expired";
    default: return nullptr;
    }
}

inline const char* next_step(const Frame& f) {
    const auto& s = f.status;
    switch (s.mode) {
    case Mode::Controlling: case Mode::Calibrating: case Mode::Withdraw:
        return f.button ? "\nScreen key to stop" : "\nEsc to stop";
    case Mode::Waiting: case Mode::Recur:
#if ROOMTONE_LAUNCHER
        if (!f.button) return "\nEsc to stop and lock";
#endif
        return f.button ? "\nScreen key to cancel" : "\nEsc to cancel";
    case Mode::Locked:
        if (f.choice == Choice::History) return "\n4 selects reset";
        if (f.choice == Choice::Status) {
            if (f.button) return "\nCheck cause first\nTap for reset menu";
#if ROOMTONE_LAUNCHER
            return "\nCheck cause first\n4 selects reset\n9 selects exit";
#else
            return "\nCheck cause first\n4 selects reset";
#endif
        }
        break;
    case Mode::Listening:
        if (f.choice == Choice::Status) {
            if (f.button) return "\nTap screen key";
#if ROOMTONE_LAUNCHER
            return "\n2 Cal 3 Once 6 Repeat\nEsc to stop and lock";
#else
            return "\n2 Cal 3 Once 6 Repeat";
#endif
        }
        if (s.verifying && (f.choice == Choice::Enable || f.choice == Choice::Continuous ||
                            f.choice == Choice::Calibrate))
            return "\nWait for cal check";
        if (f.choice == Choice::Calibrate && !s.valid)
            return "\nWait for stable peak\nProbe may sound";
        if ((f.choice == Choice::Enable || f.choice == Choice::Continuous) && !s.calibrated)
            return "\nCalibrate first";
        break;
    case Mode::Muted: break;
    }
    if (f.choice == Choice::Status || f.choice == Choice::History) return "";
    if (f.choice == Choice::Calibrate)
        return f.button ? "\nProbe may sound\nHold 0.8s to confirm" : "\nProbe may sound\nEnter to confirm";
    return f.button ? "\nHold 0.8s to confirm" : "\nEnter to confirm";
}

// The station can already be closed by the time this reaches the LCD.
// Describe the observation, never infer a physical cause or an all-clear.
inline const char* lockout_hint(std::string_view why) {
    if (why == "stop") return "Stop requested\nVerify speaker mute";
    if (why == "weak_path")
        return "Cal gain out of range\nCheck mic + speaker\nDo not raise volume";
    if (why == "unstable_probe") return "Cal not stable\nCheck for changes\nin sound or setup";
    if (why == "background") return "Background changed\nCheck nearby sounds";
    if (why == "mismatch") return "Signal mismatch\nCheck hum and path\nVerify speaker mute";
    if (why == "lost_lock") return "Tone check failed\nCheck hum stability\nCheck for two peaks";
    if (why == "frequency") return "Freq check failed\nCheck hum and cal";
    if (why == "amplification") return "Level increased\nKeep speaker muted\nCheck mic + speaker";
    if (why == "clipping") return "Mic input clipped\nCheck input gain\nDo not raise volume";
    if (why == "transport") return "Audio link fault\nCheck audio link\nVerify speaker mute";
    if (why == "deadline" || why == "clock") return "Timing fault\nCheck timing and load";
    if (why == "stale" || why == "sequence" || why == "gap")
        return "Audio out of sync\nCheck stream order";
    if (why == "panel") return "Panel not ready\nCheck keys + display";
    if (why == "output" || why == "changed" || why == "config")
        return "Check audio setup\nand output permission";
    return "Keep test stopped\nCheck code and setup";
}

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
    case Mode::Controlling: mode = frame.status.single ? "Control once" : "Control repeat"; break;
    case Mode::Locked: mode = "Lockout"; break;
    case Mode::Waiting: mode = frame.status.single ? "Wait once" : "Wait repeat"; break;
    case Mode::Withdraw: mode = frame.status.single ? "Withdraw once" : "Withdraw repeat"; break;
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
    const auto reason = s.reason ? s.reason : "";
    const DisplayCount events(a.events), drops(a.drops), faults(a.faults);
    if (frame.choice == Choice::History) {
        // History points are confirmed peaks (90–110 Hz). The range, drift
        // and mic level (-200 dBFS floor) each fit on two short lines.
        char point[40] = "--";
        if (s.past.valid)
            std::snprintf(point, sizeof point, "%s %s Hz\nMic %.1f dBFS",
                          s.past.external ? "Ext" : "Mic", DisplayReading(s.past.hz).text, s.past.mic_db);
        char range[40] = "--";
        if (a.total)
            std::snprintf(range, sizeof range, "%s..%s Hz\nDrift %+.3f Hz",
                          DisplayReading(a.low).text, DisplayReading(a.high).text, a.drift);
        std::snprintf(text.lines, sizeof text.lines,
                      "%s%s%.16s%s\nHistory -%u/%u\n%s\n%s\nLock runs %s\nNow %ss\nSum %ss\nCand only %ss\nDrop %s Fault %s",
                      mode, s.mode == Mode::Locked ? " " : "", s.mode == Mode::Locked ? reason : "", next_step(frame),
                      s.age, unsigned(a.count), point, range, events.text,
                      DisplaySeconds(a.current).text, DisplaySeconds(a.total).text,
                      DisplaySeconds(a.candidate_only).text, drops.text, faults.text);
        return text;
    }
    if (s.mode == Mode::Locked) {
        const bool menu = frame.choice != Choice::Status;
        // A 128 px screen fits 21 glyphs. Split before Fault rather than
        // wrapping the number or the label on long runs.
        const bool split = frame.button && std::strlen(drops.text) + std::strlen(faults.text) > 9;
        std::snprintf(text.lines, sizeof text.lines,
                      "%s\nCode %.16s\n%s%s\n%s\n\nCal N  No auto-start\nLock runs %s\nDrop %s%sFault %s\n%s",
                      mode, *reason ? reason : "--", menu ? "> " : "", menu ? action : "",
                      lockout_hint(reason), events.text, drops.text, split ? "\n" : " ", faults.text, next_step(frame));
        return text;
    }
    // Leave room for the exit key and pairing line even with a reference.
    const auto source = reference(s);
    char data[80];
    int used = 0;
    if (s.valid) {
        const DisplayReading hz(s.hz), confidence(s.confidence);
        char compare[20]{};
        if (source != Reference::None)
            std::snprintf(compare, sizeof compare, "\n%s %s Hz",
                          source == Reference::Calibration ? "Cal" : "Prior", DisplayReading(s.reference_hz).text);
        if (hz.text[0] && confidence.text[0])
            used = std::snprintf(data, sizeof data, "%s Hz %s%s\nMic %.1f dBFS\nPeak %.1f dB\nConf %s",
                                 hz.text, s.external ? "Ext" : "Mic", compare,
                                 s.relative_db, s.prominence_db, confidence.text);
    }
    const bool shown = used > 0 && unsigned(used) < sizeof data;
    char window[24] = "";
    if (s.mode == Mode::Recur) std::snprintf(window, sizeof window, " %us once", s.remaining);
    const char* message = outcome(frame, shown && source != Reference::None);
    if (frame.choice == Choice::Status) {
        if (s.after_quiet) message = "Control paused\nSignal was low\nMay auto-resume";
        else if (!message && s.mode == Mode::Waiting) message = "May auto-start";
        else if (!message && s.mode == Mode::Recur && s.remaining) message = "May auto-resume";
        else if (s.mode == Mode::Recur && !s.remaining)
            message = s.deadline_check == DeadlineCheck::Checking ? "Still checking\nMay auto-resume" :
                      s.deadline_check == DeadlineCheck::Late ? "Recheck too late\nNo auto-resume" :
                      "Window ended\nNo auto-resume";
    }
    const bool waiting = s.mode == Mode::Waiting || s.mode == Mode::Recur;
    const std::string_view why = reason;
    const bool below = waiting && (why == "low_level" || why == "low_cal" || why == "low_event" ||
                                    why == "low_check" || why == "low_peaks");
    const bool mismatch = s.calibrated && (why == "frequency" || why == "cal_frequency" || why == "low_cal");
    const bool check_cal = s.calibrated && s.mode == Mode::Listening &&
                           (why == "expired" || why == "cancel" || why == "listen");
    const char* cause = reason;
    if (why == "ok") cause = "Tone detected";
    else if (why == "peak_check") cause = "Checking peaks";
    else if (why == "ambiguous") cause = "Unclear peak";
    else if (below) cause = "Below trigger";
    else if (mismatch) cause = "Cal Hz mismatch";
    else if (why == "event_frequency") cause = "Prior Hz differ";
    else if (waiting) {
        if (why == "warmup") cause = "Need samples";
        else if (why == "retry_level") cause = "Level was low";
        else if (why == "retry_peak") cause = "Peak was unclear";
        else if (why == "retry_range") cause = "Was out of band";
        else if (why == "retry_unstable") cause = "Was unstable";
        else if (why == "retry_ambiguous") cause = "Was ambiguous";
        else if (why == "weak_tone") cause = "Weak in band";
        else if (why == "low_prominence") cause = "Peak not clear";
        else if (why == "unstable") cause = "Peak unstable";
        else if (why == "out_of_band") cause = "Peak out of band";
        else if (why == "stabilizing") cause = "Checking lock";
        else if (why == "silence") cause = "No band signal";
    }
    const char* peak = shown ? "Peak locked" : s.valid ? "Check reading" : s.candidate ? "Candidate" : "--";
    if (shown && below && why == "low_cal") peak = "Hz mismatch";
    if (shown && below && why == "low_event") peak = "Not prior Hz";
    if (waiting && s.candidate && !s.valid) {
        if (why == "low_peaks") peak = "Checking peaks";
        else if (why == "low_check") peak = "Checking lock";
        else if (why.substr(0,6) == "retry_") peak = "Sampling again";
        else if (why == "warmup" || why == "weak_tone" || why == "silence") peak = "Level only";
        else if (why == "low_prominence" || why == "unstable" || why == "out_of_band" || why == "ambiguous")
            peak = "No lock";
        else peak = "Candidate only";
    }
    char candidates[24] = "";
    if (s.mode == Mode::Listening && frame.choice == Choice::Status && !message)
        std::snprintf(candidates, sizeof candidates, "\nCand only %ss", DisplaySeconds(a.candidate_only).text);
    std::snprintf(text.lines, sizeof text.lines,
                  "%s%s\n%s%s\n%.16s\n%s\nCal %s %s\nLock runs %s%s\nDrop %s Fault %s%s",
                  mode, window, message ? "" : "> ", message ? message : action,
                  cause, shown ? data : "-- Hz\nMic -- dBFS\nPeak -- dB\nConf --",
                  mismatch || check_cal ? "set" : s.calibrated ? "Y" : "N", peak,
                  events.text, candidates,
                  drops.text, faults.text, next_step(frame));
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
    Panel() = default;
    explicit Panel(bool button) : button_(button) {}

    bool frame(Sample now, Status status, Frame& out) {
        const bool ended = armed(mode_) && status.mode == Mode::Listening;
        sync(status.mode);
        // Observe the result on the confirmation tick, even if it is not a
        // draw tick. A new mode or selection invalidates the old hint.
        if (confirmed_ != Request::None || ended) {
            const char* why = status.reason ? status.reason : "";
            feedback_at_ = now;
            repeat_ = confirmed_ == Request::Continuous;
            if (ended && !std::strcmp(why, "expired")) feedback_ = Feedback::Expired;
            else if (ended && !std::strcmp(why, "cancel")) feedback_ = Feedback::Cancelled;
            else if (confirmed_ == Request::Calibrate) {
                if (!status.valid && std::strcmp(why, "cancel")) feedback_ = Feedback::NoPeak;
            } else if (confirmed_ != Request::None) {
                if (!std::strcmp(why, "uncalibrated")) feedback_ = Feedback::NoCal;
                if (!std::strcmp(why, "frequency")) feedback_ = Feedback::Frequency;
            }
            confirmed_ = Request::None;
        }
        const bool draw = !sent_ || now - last_frame_ >= 8000;
        // An action can finish between two LCD frames. Supply its snapshot
        // immediately without scheduling a draw or acknowledging a selection.
        if (!draw && (feedback_ == Feedback::None || now != feedback_at_)) return false;
        if (draw) {
            sent_ = true;
            last_frame_ = now;
        }
        if (now - feedback_at_ >= feedback_span || status.notice) feedback_ = Feedback::None;
        out = {status, choice_, lit_, button_, repeat_, feedback_, revision_, now};
        if (feedback_ != Feedback::None) out.feedback_age = std::uint16_t(now - feedback_at_);
        return draw;
    }

    bool offered() const { return choice_ == Choice::Maintain || choice_ == Choice::WebOnce || choice_ == Choice::WebRepeat; }
    bool offer(unsigned id) {
        if (!lit_ || choice_ != Choice::Status || mode_ != Mode::Listening) return false;
        select((id & 2) ? Choice::Maintain : (id & 1) ? Choice::WebOnce : Choice::WebRepeat);
        return true;
    }
    void invalidate() { select(Choice::Status, lit_); }
    bool current_selection(Sample revision) const { return revision == revision_; }
    bool showing(Sample revision) const { return lit_ && current_selection(revision); }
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
        feedback_ = Feedback::None;
        confirmed_ = Request::None;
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

    // A physical Esc on ADV also requests the next status frame. Atom
    // keeps its screen setting. Neither action waits for a draw or receipt.
    Event stop(Sample now) {
        select(Choice::Status, lit_ || !button_);
        return {Request::Stop, now};
    }

    Event cancel(Sample now) {
        select(Choice::Status, lit_ || !button_);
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
        if (result == Request::Calibrate || result == Request::Enable || result == Request::Continuous)
            confirmed_ = result;
        return {result, now};
    }

private:
    bool sent_{}, button_{}, repeat_{};
    Feedback feedback_{};
    Request confirmed_{};
    Sample last_frame_{}, feedback_at_{};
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
    Atom() : Panel(true) {}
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
