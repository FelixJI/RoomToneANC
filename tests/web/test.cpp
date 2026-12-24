#include "../../firmware/web/service.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <string>

using namespace web;
using namespace runtime;
namespace {
const Str origin = "https://room.local";
unsigned seed = 1;
Network fake{[](Str s, Str p) { return s == "fixture" && p.size()==9; }, [](){},
             [](void* buf,unsigned n) { std::memset(buf, ++seed, n); return true; }};

template<class Panel>
void exercise(bool launcher) {
    Port port;
    Service web(port, {"fixture","test",launcher}, fake);
    Response res{};
    Str auth;
    Clock now{};
    auto hit = [&](Str method, Str path, Str data="", Str seq="", Str from=origin, bool tls=true) {
        web.handle({method,path,from,auth,seq,data,tls}, now, res);
        return res.code;
    };
    assert(!web.pair(now) && hit("GET","/state")==403);
    assert(!web.configure("", "simulated") && web.configure("fixture","simulated"));
    assert(!web.online(origin,false,200000) && !web.online(origin,true,1000));
    assert(web.online(origin,true,200000) && web.address()==origin);
    std::string code = web.pair(now);
    assert(port.inviting(now) && port.inviting(now+60*second-1));
    now += 60*second;
    assert(!port.inviting(now) && hit("POST","/pair",code)==403);
    code=web.pair(now);
    for (int i=0;i<5;++i) {
        assert(port.inviting(now) && hit("POST","/pair","bad")==403);
    }
    assert(!port.inviting(now));
    assert(hit("POST","/pair",code)==403);
    code=web.pair(now);
    assert(hit("POST","/pair",code,"","https://wrong")==403);
    assert(hit("POST","/pair",code,"",origin,false)==403);
    assert(port.inviting(now) && hit("POST","/pair",code)==200);
    assert(!port.inviting(now));
    std::string secret(res.body);
    assert(secret.size()==48 && hit("POST","/pair",code)==403 && hit("POST","/command","stop","1")==403);
    auth=secret;
    assert(hit("POST","/update","image","1")==403 && hit("GET","/command","single","1")==403);
    assert(hit("POST","/command","single","1","https://wrong")==403);
    assert(hit("POST","/command",std::string(33,'a'),"1")==403);
    assert(hit("POST","/command","single","2")==409);
    Guard<Panel> guard;
    constexpr bool atom = std::is_same_v<Panel,ui::Atom>;
    Signals s{{atom?Board::Atom:Board::Adv,1,audio::rate,1,1,37}};
    s.ready=true;
    Dispatch d{};
    Result r{};
    auto tick = [&](bool down=false, bool lost=false, unsigned key=0) {
        s.high=!down;
        s.key = atom?0:key?key:down?195:s.key==195?67:0;
        s.command=Command::None;
        port.receive(now,s);
        if (lost) port.lost(s.offer_id);
        guard.tick(now-60*second,s,&r,d);
        port.publish(now,guard,d);
        s.displayed=d.draw?d.frame.revision:0;
        r.first=now-60*second;
        r.session=d.ticket.session;
        r.calibrated=true;
        assert(d.output == audio::Block{});
        now+=block;
    };
    for (int i=0;i<65;++i) tick();
    assert(hit("GET","/state")==200 && !std::strstr(res.body,secret.c_str()));
    assert(std::strstr(res.body,R"("external":false,"candidate":false,"prominence":0.0,"remaining":0)"));
    assert(hit("GET","/state")==429);
    if constexpr (!atom) {
        // No peak, then a request during quiet verification. Sample immediately,
        // before the next scheduled draw, and again after calibration finishes.
        for (unsigned key : {11u,15u}) {
            tick(false,false,128+key);
            tick(false,false,key);
            do { tick(); } while (!d.draw);
            r.calibrated=false;
            r.estimate.reason=key==11?"silence":"verify";
            tick(true);
            assert(!d.draw && !guard.snapshot().grants);
            assert(hit("GET","/state")==200);
            assert(std::strstr(res.body,key==11?R"("outcome":"cal_no_peak")":R"("outcome":"single_no_cal")"));
            assert(std::strstr(res.body,key==11?R"("verifying":false)":R"("verifying":true)"));
            r.estimate={};
            tick();
            do { tick(); } while (!d.draw);
            tick(); // keep the second read at least 500 ms after the first
            assert(hit("GET","/state")==200);
            assert(std::strstr(res.body,R"("verifying":false)") && std::strstr(res.body,R"("cal":true)"));
            assert(!guard.snapshot().grants);
        }
    }
    // Force the display report to a recurrence window with a full history.
    struct History : ui::Adv {
        ui::Point recent(unsigned age) const { return {true,age%2==0,99.65f,-23.5f}; }
    };
    Dispatch sample{};
    sample.draw=true;
    auto& state=sample.frame.status;
    state.mode=ui::Mode::Recur;
    state.reason="recheck";
    state.candidate=state.external=state.single=true;
    state.prominence_db=12.5f;
    state.remaining=19;
    state.summary.count=16;
    state.summary.candidate_only=block;
    for (int i=0;i<65;++i) tick();
    port.publish(now,History{},sample);
    assert(hit("GET","/state")==200);
    assert(std::strstr(res.body,R"("external":true,"candidate":true,"prominence":12.5,"remaining":19)"));
    assert(std::strstr(res.body,R"("candidateOnly":0.008,)"));
    assert(std::strstr(res.body,R"("afterQuiet":false)"));
    assert(std::count(res.body,res.body+std::strlen(res.body),'[')==17 && Str(res.body).back()=='}');
    auto publish_sample=[&] {
        for (int i=0;i<65;++i) tick(); // respect the station's 500 ms read interval
        port.publish(now,History{},sample);
    };
    state.reason="low_cal";
    state.remaining=0;
    state.external=false;
    state.calibrated=state.valid=true;
    state.confidence=.99f;
    state.hz=109.999f;
    state.reference_hz=100.001f;
    state.summary.faults=state.summary.events=state.summary.total=UINT64_MAX;
    publish_sample();
    assert(hit("GET","/state")==200 && std::strstr(res.body,R"("calibrationHz":100.001,)"));
    assert(std::strstr(res.body,R"("deadlineCheck":"unmatched")") &&
           std::count(res.body,res.body+std::strlen(res.body),'[')==17 && Str(res.body).back()=='}');
    for (const float invalid : {109.949f,110.001f,89.999f}) {
        state.reference_hz=invalid;
        publish_sample();
        assert(hit("GET","/state")==503);
    }
    state.reference_hz=100.001f;
    state.reason="low_event"; // both must fit a common calibration
    publish_sample();
    assert(hit("GET","/state")==503);
    state.reference_hz=109.899f;
    publish_sample();
    assert(hit("GET","/state")==200 && std::strstr(res.body,R"("previousHz":109.899,)"));
    assert(hit("POST","/command","single","1")==204);
    assert(hit("POST","/command","single","1")==409);
    assert(hit("POST","/command","continuous","2")==409);
    // No local approval, then disconnect while the prompt is visible.
    for (int i=0;i<65;++i) tick();
    const auto expired_connection = port.pending();
    assert(expired_connection);
    port.lost(expired_connection);
    for (int i=0;i<110;++i) tick(true);
    assert(guard.mode()==Mode::Listening && !guard.snapshot().grants);
    for (int i=0;i<10;++i) tick();
    assert(hit("POST","/command","continuous","3")==204);
    for (unsigned i=0;i<16*second/block;++i) tick();
    assert(!port.pending() && !guard.snapshot().grants);
    // The signal is incompatible on the confirmation tick, then falls silent.
    // Removing the offer between receive() and the guard must win the race.
    for (bool lost : {false,true}) for (bool single : {true,false}) {
        assert(port.request(single,now+15*second));
        do { tick(); } while (!d.draw);
        assert(d.frame.choice==(single?ui::Choice::WebOnce:ui::Choice::WebRepeat));
        tick();
        for (int i=0;i<(atom?100:0);++i) tick(true);
        r.estimate.valid=true;
        r.estimate.hz=100;
        tick(true,lost);
        assert(!port.pending() && guard.mode()==Mode::Listening && !guard.snapshot().grants);
        r.estimate={};
        do { tick(); } while (!d.draw);
        const std::string message=ui::render(d.frame).lines;
        assert((message.find(single?"Single blocked":"Repeat blocked")!=std::string::npos)==!lost);
        assert((message.find("Hz changed")!=std::string::npos)==!lost);
        assert(hit("GET","/state")==200);
        assert(std::strstr(res.body,R"("mode":"listen")"));
        const auto outcome=single ? R"("outcome":"single_frequency")" : R"("outcome":"continuous_frequency")";
        assert(bool(std::strstr(res.body,outcome))==!lost);
        assert(bool(std::strstr(res.body,"outcomeMs"))==!lost);
        assert(!std::strstr(res.body,"calibrationHz") && !std::strstr(res.body,"previousHz"));
    }
    assert(hit("POST","/command","continuous","4")==204);
    port.lost(expired_connection);
    assert(port.pending());
    do { tick(); } while (!d.draw);
    assert(d.frame.choice==ui::Choice::WebRepeat && std::strstr(ui::render(d.frame).lines,"Web: Repeat?"));
    tick();
    for (int i=0;i<(atom?101:1);++i) tick(true);
    assert(guard.mode()==Mode::Waiting && guard.snapshot().grants==1 && !port.pending());
    web.disconnected();
    tick();
    assert(guard.mode()==Mode::Waiting);
    assert(hit("POST","/command","cancel","5")==204);
    tick();
    assert(guard.mode()==Mode::Listening && !d.draw);
    assert(hit("GET","/state")==200 && std::strstr(res.body,R"("outcome":"cancelled")"));
    assert(std::strstr(res.body,R"("output":false)") && std::strstr(res.body,R"("mode":"listen")"));
    assert(hit("POST","/command","single","6")==204);
    assert(hit("POST","/command","stop","7")==204);
    tick(true);
    assert(guard.mode()==Mode::Locked && !port.pending() && guard.snapshot().grants==1);
    assert(hit("POST","/command","maintain","8")==403);
    for (int i=0;i<65;++i) tick();
    assert(hit("GET","/state")==200 && std::strstr(res.body,R"("next":9,)"));
    assert(!std::strstr(res.body,"outcome") && std::strstr(res.body,R"("mode":"locked")"));
    assert(hit("POST","/command","stop","9")==204);
    tick();
    assert(guard.mode()==Mode::Locked && !guard.summary().faults);
    now += 300*second;
    assert(hit("POST","/command","single","10")==403);
    web.revoke();
    assert(hit("GET","/state")==403);
    code=web.pair(now);
    assert(hit("POST","/pair",code)==200);
    assert(hit("GET","/state")==403);
    auth=std::string_view(secret);
    s.reboot=true;
    port.receive(now,s);
    assert(!port.enabled && hit("GET","/state")==403);
    web.close();
    assert(!port.enabled && !web.address()[0] && !web.pair(now));
}
// A confirm can land between display frames. Panel time and service time
// deliberately have different origins, as in exercise().
void feedback_lifetime() {
    for (Str change : {"first", "time", "dark", "pair", "request", "selection", "lock", "cancel", "expired"}) {
        Port port;
        Service web(port, {"fixture","test",false}, fake);
        Response res{};
        std::string auth;
        constexpr Clock offset=60*second;
        auto pair=[&](Clock t) {
            std::string code=web.pair(t+offset);
            web.handle({"POST","/pair",origin,"","",code,true},t+offset,res);
            assert(res.code==200);
            auth=res.body;
        };
        auto read=[&](Clock t) {
            web.handle({"GET","/state",origin,auth,"","",true},t+offset,res);
            assert(res.code==200);
            return Str(res.body);
        };
        assert(web.configure("fixture","simulated") && web.online(origin,true,200000));
        pair(0);
        struct Panel : ui::Adv {
            ui::Point recent(unsigned) const { return {}; }
        } panel;
        auto tick=[&](Clock t, Mode mode, const char* reason) {
            Signals s{};
            port.receive(t+offset,s);
            ui::Status state{mode};
            state.reason=reason;
            Dispatch out{};
            out.draw=panel.frame(t,state,out.frame);
            port.publish(t+offset,panel,out);
            if (out.draw) {
                if (out.frame.lit) panel.displayed(out.frame.revision);
                if (change=="dark") assert(!out.frame.lit && !ui::render(out.frame).lines[0]);
            }
            return out.draw;
        };
        if (change=="dark") assert(panel.key(0,Mode::Recur,128+25).request==ui::Request::None);
        assert(tick(0,Mode::Recur,"recheck"));
        if (change=="dark") assert(panel.key(32,Mode::Recur,25).request==ui::Request::None);
        if (change=="cancel" || change=="expired") {
            // The result can also be the instantaneous reason on a draw tick.
            assert(tick(8000,Mode::Listening,change.data()));
            assert(read(8000).find("outcome")!=Str::npos);
            pair(8000);
            const auto fresh=read(8000);
            assert(fresh.find("outcome")==Str::npos && fresh.find(change)==Str::npos);
            assert(fresh.find(R"("mode":"listen")")!=Str::npos);
            continue;
        }
        if (change=="first") {
            assert(!tick(block,Mode::Listening,"cancel"));
            const auto immediate=read(2*block);
            assert(immediate.find(R"("mode":"listen")")!=Str::npos);
            assert(immediate.find(R"("outcome":"cancelled","outcomeMs":2992)")!=Str::npos);
            assert(tick(8000,Mode::Listening,"warmup")); // LCD cadence did not move
            continue;
        }
        assert(!tick(block,Mode::Listening,"expired"));
        assert(tick(8000,Mode::Listening,"warmup"));
        auto first=read(8000);
        assert(first.find(R"("outcome":"expired","outcomeMs":2508)")!=Str::npos);
        assert(first.find(R"("reason":"warmup")")!=Str::npos);
        if (change=="time" || change=="dark") {
            assert(read(16000).find(R"("outcomeMs":2008)")!=Str::npos);
            assert(tick(48000,Mode::Listening,"warmup"));
            assert(read(48000+block).find("outcome")==Str::npos);
            continue;
        }
        if (change=="pair") {
            pair(8000);
            assert(read(8000).find("outcome")==Str::npos);
        } else if (change=="request") {
            web.handle({"POST","/command",origin,auth,"1","listen",true},8000+offset,res);
            assert(res.code==204);
        } else if (change=="selection") {
            assert(panel.key(8000+block,Mode::Listening,128+15).request==ui::Request::None);
        }
        auto mode=change=="lock"?Mode::Locked:Mode::Listening;
        assert(!tick(8000+block,mode,mode==Mode::Locked?"stop":"warmup"));
        assert(read(16000).find("outcome")==Str::npos); // still the cached frame
        assert(tick(16000,mode,mode==Mode::Locked?"stop":"warmup"));
        assert(read(24000).find("outcome")==Str::npos); // new draw, same old action
    }
}
}
int main() {
    feedback_lifetime();
    const auto start = std::chrono::steady_clock::now();
    exercise<ui::Adv>(false);
    exercise<ui::Adv>(true);
    exercise<ui::Atom>(false);
    std::printf("3 simulated session flows elapsed_us=%lld\n", (long long)
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count());
    std::printf("V14/V15 port=%zu response=%zu pairing, session, local confirmation, stop and teardown passed\n",
                sizeof(Port),sizeof(Response));
}
