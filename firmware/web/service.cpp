#include "service.h"
#include <cstdio>
#include <algorithm>

namespace web {
bool Service::same(Str value, Str secret) const {
    if (secret.empty() || value.size() != secret.size()) return false;
    volatile unsigned diff = 0;
    for (unsigned i = 0; i < secret.size(); ++i)
        diff = diff | unsigned(value[i] ^ secret[i]);
    return diff == 0;
}

bool Service::configure(Str ssid, Str password) {
    close();
    if (ssid.empty() || ssid.size() > 32 || password.size() < 8 || password.size() > 63 ||
        ssid.find(char(0)) != Str::npos || password.find(char(0)) != Str::npos ||
        !net_.join || !net_.leave || !net_.random) return false;
    joined_ = net_.join(ssid, password);
    if (!joined_) net_.leave();
    return joined_;
}

bool Service::online(Str origin, bool identity_verified, unsigned free_internal) {
    if (!joined_ || port_.enabled || !identity_verified || free_internal < 128*1024 ||
        origin.size() <= 8 || origin.size() >= sizeof origin_ || origin.substr(0,8) != "https://" ||
        origin.substr(8).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != Str::npos)
        return false;
    revoke();
    std::memcpy(origin_, origin.data(), origin.size());
    origin_[origin.size()] = 0;
    generation_ = port_.generation.load();
    port_.enabled = true;
    return true;
}

void Service::revoke() {
    port_.invitation_end = 0;
    port_.withdraw();
    std::memset(token_, 0, sizeof token_);
    std::memset(code_, 0, sizeof code_);
    pair_end_ = session_end_ = next_read_ = 0;
    seq_ = tries_ = maintenance_ = 0;
    upload_end_ = 0;
}
void Service::close() {
    port_.shutdown();
    revoke();
    if (joined_) net_.leave();
    joined_ = false;
    origin_[0] = 0;
}
const char* Service::pair(Clock now) {
    revoke();
    unsigned random{};
    if (port_.exclusive || !port_.enabled || !net_.random(&random, sizeof random)) return nullptr;
    std::snprintf(code_, sizeof code_, "%08u", random % 100000000);
    tries_ = 5;
    pair_end_ = now + pair_window;
    // The station clock advances in whole blocks. Suppress an invitation
    // that cannot be represented instead of publishing a wrapped deadline.
    const auto end = pair_end_ / runtime::block;
    port_.invitation_end = end <= UINT32_MAX ? unsigned(end) : 0;
    return code_;
}

static const char* outcome(const Report& report) {
    switch (report.feedback) {
    case ui::Feedback::NoPeak: return "cal_no_peak";
    case ui::Feedback::NoCal: return report.repeat ? "continuous_no_cal" : "single_no_cal";
    case ui::Feedback::Frequency: return report.repeat ? "continuous_frequency" : "single_frequency";
    case ui::Feedback::Cancelled: return "cancelled";
    case ui::Feedback::Expired: return "expired";
    default: return nullptr;
    }
}

bool Service::encode(Response& out, Clock now) {
    Report report{};
    if (!port_.copy(now, report)) return false;
    const auto& s = report.state;
    const auto& a = s.summary;
    const bool pending = port_.pending();
    const char* prefix = "";
    if (s.mode == ui::Mode::Recur && !s.remaining)
        prefix = s.deadline_check == ui::DeadlineCheck::Checking ? R"("deadlineCheck":"checking",)" :
                 s.deadline_check == ui::DeadlineCheck::Late ? R"("deadlineCheck":"late",)" :
                 R"("deadlineCheck":"unmatched",)";
    char reference[32]{};
    if (s.reference_hz != 0) {
        const auto source = ui::reference(s);
        if (source == ui::Reference::None) return false;
        const int n = std::snprintf(reference, sizeof reference, R"("%s":%.3f,)",
                                    source == ui::Reference::Previous ? "previousHz" : "calibrationHz",
                                    s.reference_hz);
        if (n < 0 || unsigned(n) >= sizeof reference) return false;
    }
    const char* modes[] = {"muted","listen","calibrate","control","locked","wait","withdraw","recur"};
    int used = std::snprintf(out.body, sizeof out.body,
        R"({"board":"%s","variant":"%s","version":"%s","mode":"%s","single":%s,"output":%s,)"
        R"("cal":%s,"valid":%s,"hz":%.3f,"db":%.1f,"confidence":%.3f,"events":%llu,"duration":%.3f,)"
        R"("external":%s,"candidate":%s,"prominence":%.1f,"remaining":%u,)"
        R"("candidateOnly":%.3f,"current":%.3f,"drops":%u,"faults":%llu,"limit":%.4f,"reason":"%.24s","pending":%s,"next":%u,"target":"%s",)"
        R"("verifying":%s,"afterQuiet":%s,%s%s"history":[)",
        model_.board, model_.launcher ? "Launcher" : "Standalone", model_.version, modes[unsigned(s.mode)],
        s.single?"true":"false", s.output_fraction>0?"true":"false", s.calibrated?"true":"false",
        s.valid?"true":"false", s.hz, s.relative_db, s.confidence, (unsigned long long)a.events,
        double(a.total)/second, s.external?"true":"false", s.candidate?"true":"false",
        s.prominence_db, s.remaining, double(a.candidate_only)/second, double(a.current)/second,
        unsigned(a.drops), (unsigned long long)a.faults,
        s.output_fraction, s.reason, pending?"true":"false",seq_+1,model_.allowed && !model_.launcher ? model_.allowed : "",
        s.verifying?"true":"false", s.after_quiet?"true":"false", prefix, reference);
    if (used < 0 || unsigned(used) >= sizeof out.body) return false;
    for (unsigned i = a.count; i > 0; --i) {
        auto p = report.history[i-1];
        int n = p.valid ? std::snprintf(out.body+used, sizeof out.body-used, "[%.3f,%.1f,%u]%s",
                                      p.hz, p.mic_db, unsigned(p.external), i==1?"":",")
                        : std::snprintf(out.body+used, sizeof out.body-used, "null%s", i==1?"":",");
        if (n < 0 || unsigned(n) >= sizeof out.body-used) return false;
        used += n;
    }
    const auto age = now - report.at + report.feedback_age;
    const auto hint = outcome(report);
    if (!pending && s.mode == ui::Mode::Listening && hint && age < ui::feedback_span) {
        const auto ms = unsigned((ui::feedback_span - age) * 1000 / second);
        const int n = std::snprintf(out.body+used, sizeof out.body-used,
                                    R"(],"outcome":"%s","outcomeMs":%u})", hint, ms);
        return n >= 0 && unsigned(n) < sizeof out.body-used;
    }
    if (unsigned(used)+3 > sizeof out.body) return false;
    std::memcpy(out.body+used, "]}", 3);
    return true;
}

const char* Service::authorize_upload(const Request& r, Clock now) {
    if (model_.launcher || !model_.allowed || !maintenance_ || port_.exclusive != maintenance_ ||
        !r.encrypted || r.origin != origin_ || r.method != "POST" || r.path != "/firmware" ||
        !port_.enabled || port_.generation != generation_ || !same(r.auth,token_) ||
        now >= session_end_ || now >= upload_end_) return nullptr;
    revoke(); // one-shot handoff, no second writer or retained control session
    return model_.allowed;
}

void Service::handle(const Request& r, Clock now, Response& out) {
    out = {};
    out.code = 403;
    if (!port_.enabled || generation_ != port_.generation.load() || !r.encrypted || r.body.size()>32 || r.auth.size()>48 || r.sequence.size()>10) return;
    const bool post = r.method == "POST";
    if ((post || !r.origin.empty()) && r.origin != origin_) return;
    if (post && r.path == "/pair") {
        if (now >= pair_end_ || !tries_ || token_[0]) return;
        if (!--tries_) port_.invitation_end = 0;
        if (!same(r.body,code_)) return;
        revoke();
        unsigned char bytes[24]{};
        if (!net_.random(bytes, sizeof bytes)) return;
        for (unsigned i=0; i<sizeof bytes; ++i)
            std::snprintf(token_+2*i, 3, "%02x", unsigned(bytes[i]));
        port_.clear_feedback();
        session_end_ = now + 300*second;
        std::memcpy(out.body, token_, sizeof token_);
        out.code = 200;
        return;
    }
    if (now >= session_end_ || !same(r.auth,token_)) return;
    if (port_.exclusive) {
        if (r.method == "GET" && r.path == "/state" && maintenance_ && port_.exclusive == maintenance_) {
            out.code = 200;
            std::strcpy(out.body, now < upload_end_ ? "{\"maintenance\":true}" : "{\"expired\":true}");
        }
        return;
    }
    if (r.method == "GET" && r.path == "/state" && r.body.empty()) {
        if (now < next_read_) { out.code = 429; return; }
        next_read_ = now + second/2;
        out.code = encode(out, now) ? 200 : 503;
        if (out.code != 200) out.body[0] = 0;
        return;
    }
    if (!post || r.path != "/command") return;
    char next[12];
    std::snprintf(next, sizeof next, "%u", seq_+1);
    // At most one ordinary command may be in flight. An authenticated
    // stop fences it out even if a second TLS socket wins the race.
    char fence[12];
    std::snprintf(fence, sizeof fence, "%u", seq_+2);
    const bool overtake = r.body == "stop" && r.sequence == fence;
    if ((!overtake && r.sequence != next) || seq_ >= 10000) { out.code = 409; return; }
    port_.clear_feedback();
    seq_ += overtake ? 2 : 1;
    if (r.body == "maintain") {
        if (!model_.allowed || model_.launcher || port_.pending()) return;
        Report report{};
        if (!port_.copy(now,report) || report.state.mode!=ui::Mode::Listening) return;
        maintenance_=port_.request(false,std::min(session_end_,now+15*second),true);
        if (!maintenance_) { out.code=409; return; }
        upload_end_=now+60*second;
    } else if (r.body == "stop") port_.revoke(true);
    else if (r.body == "listen" || r.body == "cancel") port_.revoke(false);
    else if (r.body == "single" || r.body == "continuous") {
        if (!port_.request(r.body == "single", std::min(session_end_,now+15*second))) {
            out.code = 409;
            return;
        }
    } else return;
    out.code = 204;
}
} // namespace web
