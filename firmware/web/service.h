#pragma once
#include "../runtime/runtime.h"
#include <cstring>
#include <algorithm>
#include <string_view>

namespace web {
using Clock = ui::Sample;
using Str = std::string_view;
constexpr unsigned second = audio::rate;
constexpr Clock pair_window = 60*second;
enum class StationView : unsigned char { Off, Reading, Starting, Online, Closing, Unavailable, Failed, Lost };
struct Report {
    Clock at{};
    ui::Status state{};
    ui::Point history[16]{};
    unsigned view{};
    ui::Feedback feedback{};
    bool repeat{};
    std::uint16_t feedback_age{};
};

// No acquisition loop, allocation, formatting, transport or credential on the guard.
class Port {
    std::atomic_flag copying_ = ATOMIC_FLAG_INIT;
    Report latest_{};
    bool available_{};
    unsigned serial_{};
    std::atomic<unsigned> command_{}, offer_{}, expires_{};
    // Crossing a pairing or command boundary invalidates both the cached
    // report's hint and actions that happened before the next draw.
    std::atomic<unsigned> view_{};
    unsigned observed_{};
    Clock since_{}, hint_revision_{};
public:
    std::atomic<bool> enabled{};
    // Local display only. The service owns the invitation deadline, the
    // station owner publishes lifecycle changes. Neither authorizes actions.
    std::atomic<StationView> station{StationView::Off};
    std::atomic<unsigned> invitation_end{}; // exclusive, in station clock blocks
    bool inviting(Clock now) const {
        const Clock end = Clock(invitation_end.load()) * runtime::block;
        return now < end && end-now <= pair_window && enabled && !exclusive;
    }
    std::atomic<unsigned> exclusive{}, users{};
    enum class Stage { Waiting, Uploading, Restart, Recovery };
    std::atomic<Stage> stage{Stage::Waiting};
    const char* notice() const {
        switch (stage.load()) {
        case Stage::Restart: return "OTA verified\nRestart manually";
        case Stage::Recovery: return "Muted: recovery\nCheck USB backup";
        case Stage::Uploading: return "Muted: updating\nDo not power off";
        default: return enabled ? "Muted: maintenance\nUpload or restart" : "Muted\nRestart manually";
        }
    }
    struct Lease {
        Port& port;
        explicit Lease(Port& p) : port(p) { ++port.users; }
        ~Lease() { --port.users; }
        Lease(const Lease&) = delete;
    };
    std::atomic<unsigned> generation{};
    void withdraw() { offer_ = 0; }
    void shutdown() { if (enabled.exchange(false)) ++generation; withdraw(); }
    unsigned request(bool single, Clock deadline, bool maintenance=false) {
        if (offer_ || command_ || exclusive || !enabled || serial_ >= 0x3ffffffe) return 0;
        expires_ = unsigned(deadline);
        const unsigned id = (++serial_ << 2) | (maintenance ? 2u : unsigned(single));
        offer_ = id;
        return id;
    }
    unsigned pending() const { return offer_.load(); }
    void lost(unsigned id) { if (id) offer_.compare_exchange_strong(id,0); }
    void revoke(bool stop) {
        withdraw();
        command_.fetch_or(stop ? 2u : 1u);
    }
    void clear_feedback() { ++view_; }
    void receive(Clock now, runtime::Signals& s) {
        if (s.reboot) shutdown();
        const auto cmd = command_.exchange(0);
        const auto view = view_.load();
        if (observed_ != view) {
            observed_ = view;
            since_ = now;
        }
        if (cmd & 2) s.command = runtime::Command::Stop;
        else if (cmd && s.command == runtime::Command::None) s.command = runtime::Command::Cancel;
        auto id = offer_.load();
        if (id && (!enabled || unsigned(now) - expires_.load() < 0x80000000u)) {
            offer_.compare_exchange_strong(id, 0);
            id = 0;
        }
        s.offer = &offer_;
        s.offer_id = id;
    }
    template<class Guard>
    void publish(Clock now, const Guard& guard, const runtime::Dispatch& out) {
        if (out.maintenance) exclusive = out.maintenance;
        if (!enabled) return;
        // A local selection or lock can change before the next display frame.
        if (hint_revision_ && !guard.current_selection(hint_revision_)) {
            hint_revision_ = 0;
            clear_feedback();
        }
        if ((!out.draw && out.frame.feedback == ui::Feedback::None) || copying_.test_and_set()) return;
        latest_.at = now;
        latest_.state = out.frame.status;
        latest_.view = observed_;
        latest_.feedback_age = out.frame.feedback_age;
        latest_.repeat = out.frame.repeat;
        const bool current = now - since_ >= out.frame.feedback_age && !out.frame.status.notice &&
                             out.frame.choice == ui::Choice::Status;
        latest_.feedback = current ? out.frame.feedback : ui::Feedback::None;
        hint_revision_ = latest_.feedback == ui::Feedback::None ? 0 : out.frame.revision;
        for (unsigned i=0; i<16; ++i) latest_.history[i] = guard.recent(i);
        available_ = true;
        copying_.clear();
    }
    bool copy(Clock now, Report& value) {
        if (copying_.test_and_set()) return false;
        const bool fresh = available_ && now - latest_.at < second;
        if (fresh) value = latest_;
        copying_.clear();
        if (fresh && value.view != view_.load()) {
            value.feedback = ui::Feedback::None;
            // If the action coincided with a draw, its transient reason is
            // also part of the old view. Keep detector and lock reasons intact.
            const Str why = value.state.reason;
            if (value.state.mode == ui::Mode::Listening &&
                (why=="cancel" || why=="expired" || why=="uncalibrated"))
                value.state.reason = "listen";
        }
        return fresh;
    }
};

struct Request {
    Str method, path, origin, auth, sequence, body;
    bool encrypted{};
};
struct Response {
    int code{};
    char body[2048]{};
};
struct Model {
    const char* board;
    const char* version;
    bool launcher;
    const char* allowed{}; // exact version supplied by the trusted local release policy
};
struct Network {
    // Trusted local station owner. Consume transient credentials in RAM only.
    bool (*join)(Str ssid, Str password);
    void (*leave)();
    bool (*random)(void*, unsigned);
};

// One serialized HTTPS handler and local lifecycle owner. No persistent state.
class Service {
    Port& port_;
    Model model_;
    Network net_;
    char origin_[96]{}, token_[49]{}, code_[9]{};
    Clock pair_end_{}, session_end_{}, next_read_{};
    unsigned tries_{}, seq_{};
    bool joined_{};
    unsigned generation_{}, maintenance_{};
    Clock upload_end_{};
    bool same(Str value, Str secret) const;
    bool encode(Response& out, Clock now);
public:
    Service(Port& port, Model model, Network net) : port_(port), model_(model), net_(net) {}
    Service(const Service&) = delete;
    bool configure(Str ssid, Str password);
    bool online(Str origin, bool identity_verified, unsigned free_internal);
    const char* address() const { return port_.enabled ? origin_ : ""; }
    const char* pair(Clock now);
    void revoke();
    void disconnected() { port_.withdraw(); }
    void close();
    const char* authorize_upload(const Request& request, Clock now);
    void handle(const Request& request, Clock now, Response& out);
};
// Local station owner only. Certificate and key live in volatile storage until stop.
struct Local {
    Network net;
    Str ssid, password, origin;
    const unsigned char *cert, *key;
    unsigned cert_len, key_len;
    Clock (*now)();
    bool verified;
    const char* allowed{};
};
enum class Action { Start, Pair, Revoke, Disconnect, Address, Close };
extern "C" const char* roomtone_web(Action action, const Local* config);
} // namespace web
