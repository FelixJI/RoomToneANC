#pragma once
#include "../runtime/runtime.h"
#include <cstring>
#include <algorithm>
#include <string_view>

namespace web {
using Clock = ui::Sample;
using Str = std::string_view;
constexpr unsigned second = audio::rate;
struct Report {
    Clock at{};
    ui::Status state{};
    ui::Point history[16]{};
};

// No acquisition loop, allocation, formatting, transport or credential on the guard.
class Port {
    std::atomic_flag copying_ = ATOMIC_FLAG_INIT;
    Report latest_{};
    bool available_{};
    unsigned serial_{};
    std::atomic<unsigned> command_{}, offer_{}, expires_{};
public:
    std::atomic<bool> enabled{};
    std::atomic<unsigned> generation{};
    void withdraw() { offer_ = 0; }
    void shutdown() { if (enabled.exchange(false)) ++generation; withdraw(); }
    bool request(bool single, Clock deadline) {
        if (offer_ || command_ || !enabled || serial_ >= 0x7ffffffe) return false;
        expires_ = unsigned(deadline);
        offer_ = (++serial_ << 1) | unsigned(single);
        return true;
    }
    unsigned pending() const { return offer_.load(); }
    void lost(unsigned id) { if (id) offer_.compare_exchange_strong(id,0); }
    void revoke(bool stop) {
        withdraw();
        command_.fetch_or(stop ? 2u : 1u);
    }
    void receive(Clock now, runtime::Signals& s) {
        if (s.reboot) shutdown();
        const auto cmd = command_.exchange(0);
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
        if (!enabled || !out.draw || copying_.test_and_set()) return;
        latest_.at = now;
        latest_.state = out.frame.status;
        for (unsigned i=0; i<16; ++i) latest_.history[i] = guard.recent(i);
        available_ = true;
        copying_.clear();
    }
    bool copy(Clock now, Report& value) {
        if (copying_.test_and_set()) return false;
        const bool fresh = available_ && now - latest_.at < second;
        if (fresh) value = latest_;
        copying_.clear();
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
    unsigned generation_{};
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
};
enum class Action { Start, Pair, Revoke, Disconnect, Address, Close };
extern "C" const char* roomtone_web(Action action, const Local* config);
} // namespace web
