#include "../../firmware/ui/font5x7.h"
#include "../../firmware/ui/panel.h"
#include "../../firmware/web/owner.h"
#include <cassert>
#include <initializer_list>
#include <cstring>

template<class Board>
void guidance(Board& board, bool atom) {
    ui::Sample now=0;
    ui::Frame frame{};
    for (auto mode : {ui::Mode::Calibrating,ui::Mode::Controlling,ui::Mode::Withdraw,
                      ui::Mode::Waiting,ui::Mode::Recur,ui::Mode::Locked}) {
        for (bool single : {true,false}) {
            ui::Status state{mode};
            state.single=single;
            state.remaining=30;
            state.reason=mode==ui::Mode::Locked?"amplification":"recheck";
            state.summary.events=state.summary.faults=UINT64_MAX;
            state.summary.drops=UINT32_MAX;
            assert(board.frame(now,state,frame));
            now+=8000;
            auto text=ui::render(frame);
            web::show_pin(frame,text,10000001); // synthetic pairing-line layout only
            assert(std::strstr(text.lines,"Pair 10000000") && std::strstr(text.lines,"Fault 9999999+"));
            const bool cancelling=(mode==ui::Mode::Waiting || mode==ui::Mode::Recur)
                                    && (atom || !ui::Adv::capabilities.launcher_exit);
            const char* cue=mode==ui::Mode::Locked ? (atom?"Tap for reset":"4 selects reset")
                            : cancelling ? (atom?"Screen key to cancel":"Esc to cancel")
                            : (atom?"Screen key to stop":"Esc to stop");
            assert(std::strstr(text.lines,cue));
            assert(!std::strstr(text.lines,atom?"Esc":"Screen key"));
            assert(!std::strstr(text.lines,"Control paused"));
            if (mode==ui::Mode::Waiting) assert(std::strstr(text.lines,"May auto-start"));
            if (mode==ui::Mode::Recur) assert(std::strstr(text.lines,"Recur 30s once\nMay auto-resume"));
            if (mode==ui::Mode::Controlling || mode==ui::Mode::Withdraw)
                assert(std::strstr(text.lines,single?"once":"repeat"));
            assert(ui::raster(text.lines,atom?128:240,atom?128:135,
                              [](unsigned,const auto*,unsigned){return true;}));
            if (mode==ui::Mode::Recur && single) {
                frame.status.remaining=0;
                using Check=ui::DeadlineCheck;
                for (Check check : {Check::Unmatched,Check::Checking,Check::Late}) {
                    frame.status.deadline_check=check;
                    const bool eligible=check==Check::Checking;
                    auto expired=ui::render(frame);
                    web::show_pin(frame,expired,10000001);
                    assert(std::strstr(expired.lines,eligible?"May auto-resume":"No auto-resume"));
                    assert(std::strstr(expired.lines,"Recur 0s once") && std::strstr(expired.lines,cue));
                    assert(bool(std::strstr(expired.lines,"Recheck too late"))==(check==Check::Late));
                    assert(std::strstr(expired.lines,"Pair 10000000"));
                    assert(ui::raster(expired.lines,atom?128:240,atom?128:135,
                                      [](unsigned,const auto*,unsigned){return true;}));
                }
            }
            if (mode==ui::Mode::Waiting && !single) {
                state.remaining=0;
                state.calibrated=state.valid=state.after_quiet=true;
                state.hz=110;
                state.relative_db=-125;
                state.prominence_db=150;
                state.reason="frequency";
                assert(board.frame(now,state,frame));
                now+=8000;
                auto paused=ui::render(frame);
                web::show_pin(frame,paused,10000001);
                assert(std::strstr(paused.lines,"Wait repeat\nControl paused\nSignal was low\nMay auto-resume"));
                assert(std::strstr(paused.lines,"Cal Hz mismatch") && std::strstr(paused.lines,cue));
                assert(std::strstr(paused.lines,"Cal set Peak locked"));
                assert(std::strstr(paused.lines,"Pair 10000000"));
                assert(ui::raster(paused.lines,atom?128:240,atom?128:135,
                                  [](unsigned,const auto*,unsigned){return true;}));
                assert(!std::strcmp(ui::render(frame,frame.sampled+16000).lines,"Stale"));
                frame.status.reason="low_cal";
                auto weak=ui::render(frame);
                web::show_pin(frame,weak,10000001);
                assert(std::strstr(weak.lines,"Below trigger") && std::strstr(weak.lines,"Cal set Hz mismatch"));
                assert(std::strstr(weak.lines,cue) && std::strstr(weak.lines,"Pair 10000000"));
                assert(ui::raster(weak.lines,atom?128:240,atom?128:135,
                                  [](unsigned,const auto*,unsigned){return true;}));
                frame.status.relative_db=frame.status.prominence_db=1e30f;
                const auto overflow=ui::render(frame);
                assert(std::strstr(overflow.lines,"Check reading") && std::strstr(overflow.lines,cue));
                assert(!std::strstr(overflow.lines,"110.00 Hz"));
                frame.status.valid=false;
                frame.status.candidate=true;
                for (const char* why : {"weak_tone","out_of_band","stabilizing","ambiguous","peak_check","retry_level","retry_peak","low_check","low_peaks"}) {
                    frame.status.reason=why;
                    auto pending=ui::render(frame);
                    web::show_pin(frame,pending,10000001);
                    assert(std::strstr(pending.lines,"-- Hz") && std::strstr(pending.lines,"Pair 10000000"));
                    assert(std::strstr(pending.lines,cue) && std::strstr(pending.lines,"May auto-resume"));
                    assert(ui::raster(pending.lines,atom?128:240,atom?128:135,
                                      [](unsigned,const auto*,unsigned){return true;}));
                }
            }
        }
    }
}

// The old panel showed five empty readings after a lockout. The reason
// and the next action must survive the smallest screen and full counters.
void lockout(bool atom) {
    ui::Frame f{};
    f.lit=true;
    f.button=atom;
    auto& s=f.status;
    s.mode=ui::Mode::Locked;
    s.summary.events=s.summary.faults=UINT64_MAX;
    s.summary.drops=UINT32_MAX;
    auto check=[&](const char* code,const char* hint) {
        s.reason=code;
        const auto text=ui::render(f);
        const std::string_view page=text.lines;
        assert(page.find("Lockout")==0 && page.find(code)!=page.npos && page.find(hint)!=page.npos);
        assert(page.find("-- Hz")==page.npos && page.find("Mic --")==page.npos);
        assert(page.find("Lock runs 9999999+")!=page.npos && page.find("Drop 9999999+")!=page.npos &&
               page.find("Fault 9999999+")!=page.npos);
        assert(page.find(atom?"Tap for reset menu":"4 selects reset")!=page.npos);
        assert((page.find("9 selects exit")!=page.npos)==(!atom && ui::Adv::capabilities.launcher_exit));
        assert(ui::raster(text.lines,atom?128:240,atom?128:135,
                          [](unsigned,const auto*,unsigned){return true;}));
        // raster can wrap halfway through a word. Every instruction must
        // stay on its own line, even in the last column.
        unsigned count=0;
        for (char c : page) {
            if (c=='\n') count=0;
            else assert(++count<=(atom?21u:40u));
        }
    };
    check("weak_path","Do not raise volume");
    check("mismatch","Check hum and path");
    check("lost_lock","Tone check failed");
    check("frequency","Freq check failed");
    check("unstable_probe","Check for changes");
    check("background","Check nearby sounds");
    check("amplification","Keep speaker muted");
    check("clipping","Check input gain");
    check("transport","Audio link fault");
    check("deadline","Check timing");
    check("stop","Stop requested");
    check("unfamiliar_fault","Keep test stopped");
    assert(!std::strcmp(ui::render(f,16000).lines,"Stale"));
    f.choice=ui::Choice::Reset;
    auto reset=ui::render(f);
    assert(std::strstr(reset.lines,"> Reset") && std::strstr(reset.lines,"unfamiliar_fault"));
    assert(std::strstr(reset.lines,atom?"Hold 0.8s to confirm":"Enter to confirm"));
    assert(!std::strstr(reset.lines,"selects reset"));
    assert(ui::raster(reset.lines,atom?128:240,atom?128:135,
                      [](unsigned,const auto*,unsigned){return true;}));
    f.choice=ui::Choice::Status;
    s.mode=ui::Mode::Listening;
    s.reason="warmup";
    auto listening=ui::render(f);
    assert(!std::strstr(listening.lines,"Lockout") && !std::strstr(listening.lines,"Keep test stopped"));
}

void listen(bool atom) {
    ui::Frame f{};
    f.lit=true;
    f.button=atom;
    auto& s=f.status;
    s.mode=ui::Mode::Listening;
    s.hz=104.99f; s.relative_db=-200; s.prominence_db=180; s.confidence=1;
    s.valid=s.candidate=s.calibrated=true;
    s.reason="ok";
    s.summary.faults=s.summary.events=UINT64_MAX;
    s.summary.drops=UINT32_MAX;
    for (auto feedback : {ui::Feedback::None,ui::Feedback::NoPeak,ui::Feedback::NoCal}) {
        f.feedback=feedback;
        for (auto duration : {ui::Sample(128),ui::Sample(99998)*16000,ui::Sample(UINT64_MAX)}) {
            s.summary.candidate_only=duration;
            auto t=ui::render(f);
            web::show_pin(f,t,10000001);
            assert(std::strstr(t.lines,"Pair 10000000") && std::strstr(t.lines,"Fault 9999999+"));
            if (feedback==ui::Feedback::None) {
                const char* value=duration==128 ? "0.01s" : duration==UINT64_MAX ? "9999999+s" : "99998.00s";
                assert(std::strstr(t.lines,"Cand only ") && std::strstr(t.lines,value));
            } else {
                assert(!std::strstr(t.lines,"Cand only ") && std::strstr(t.lines,"blocked"));
            }
#if ROOMTONE_LAUNCHER
            if (!atom) assert(std::strstr(t.lines,"Esc to stop and lock"));
#endif
            assert(ui::raster(t.lines,atom?128:240,atom?128:135,[](auto,auto,auto){return true;}));
        }
    }
}

void precise_readings(bool atom) {
    ui::Frame f{};
    f.lit=true;
    f.button=atom;
    auto& s=f.status;
    s.mode=ui::Mode::Listening;
    s.calibrated=s.valid=s.candidate=true;
    s.reason="frequency";
    s.relative_db=-200;
    s.prominence_db=180;
    s.confidence=.994834f;
    s.summary.faults=s.summary.events=s.summary.total=s.summary.current=s.summary.candidate_only=UINT64_MAX;
    s.summary.drops=UINT32_MAX;
    struct Peak { float hz; const char* text; };
    for (auto peak : {Peak{93.045f,"93.045 Hz"}, Peak{93.049f,"93.049 Hz"},
                      Peak{93.050f,"93.05 Hz"}, Peak{93.051f,"93.051 Hz"},
                      Peak{109.999f,"109.999 Hz"}}) {
        s.hz=peak.hz;
        for (float ref : {0.f,100.001f})
        for (auto feedback : {ui::Feedback::None,ui::Feedback::NoPeak,ui::Feedback::NoCal,ui::Feedback::Frequency}) {
            s.reference_hz=ref;
            f.feedback=feedback;
            auto text=ui::render(f);
            assert(std::strstr(text.lines,peak.text) && std::strstr(text.lines,"Conf 0.995"));
            assert(std::strstr(text.lines,"Cal Hz mismatch") && std::strstr(text.lines,"Fault 9999999+"));
            assert(bool(std::strstr(text.lines,"Cal 100.001 Hz"))==bool(ref));
            if (ref) assert(!std::strstr(text.lines,"reselect") && !std::strstr(text.lines,"retry"));
            auto hint=text;
            web::Port port;
            port.enabled=true;
            port.station=web::StationView::Online;
            web::decorate(f,hint,port,0,0);
            assert(std::strstr(hint.lines,"Web: no code"));
            web::show_pin(f,text,10000001);
            assert(std::strstr(text.lines,"Pair 10000000") || std::strstr(text.lines,"PIN 10000000"));
#if ROOMTONE_LAUNCHER
            if (!atom) assert(std::strstr(text.lines,"Esc to stop and lock"));
#endif
            assert(ui::raster(text.lines,atom?128:240,atom?128:135,[](auto,auto,auto){return true;}));
        }
    }
    f.feedback=ui::Feedback::None;
    s.mode=ui::Mode::Recur;
    s.single=true;
    s.reason="low_event";
    s.reference_hz=109.899f;
    auto last=ui::render(f);
    web::show_pin(f,last,10000001);
    assert(std::strstr(last.lines,"Prior 109.899 Hz") && std::strstr(last.lines,"Not prior Hz"));
    assert(std::strstr(last.lines,"No auto-resume") && std::strstr(last.lines,"10000000"));
    assert(std::strstr(last.lines,atom?"Screen key":"Esc to"));
    assert(ui::raster(last.lines,atom?128:240,atom?128:135,[](auto,auto,auto){return true;}));
    assert(!std::strstr(ui::render(f,16000).lines,"Prior"));
    f.choice=ui::Choice::History;
    s.past={true,true,109.999f,-200};
    s.summary.count=16;
    s.summary.low=100.001f;
    s.summary.high=109.999f;
    s.summary.drift=9.998f;
    auto history=ui::render(f);
    assert(std::strstr(history.lines,"Ext 109.999 Hz") && std::strstr(history.lines,"100.001..109.999 Hz"));
    assert(std::strstr(history.lines,"Drift +9.998 Hz") && std::strstr(history.lines,"Fault 9999999+"));
    assert(ui::raster(history.lines,atom?128:240,atom?128:135,[](auto,auto,auto){return true;}));
}

void station(bool atom) {
    ui::Frame frame{};
    frame.button=atom;
    frame.lit=true;
    auto& s=frame.status;
    s.mode=ui::Mode::Listening;
    frame.feedback=ui::Feedback::NoPeak;
    s.reason="frequency";
    s.calibrated=s.candidate=s.valid=true;
    s.hz=110; s.relative_db=-200; s.prominence_db=180; s.confidence=1;
    s.summary.faults=s.summary.events=s.summary.candidate_only=UINT64_MAX;
    s.summary.drops=UINT32_MAX;
    web::Port port;
    port.enabled=true;
    port.station=web::StationView::Online;
    port.invitation_end=60*web::second/runtime::block;
    auto suffix=[&]{
        auto text=ui::render(frame);
        const auto before=std::strlen(text.lines);
        web::decorate(frame,text,port,10000001,0);
        assert(ui::raster(text.lines,atom?128:240,atom?128:135,[](auto,auto,auto){return true;}));
        return std::string_view(text.lines+before).size();
    };
    auto text=ui::render(frame);
    web::decorate(frame,text,port,10000001,0);
    assert(std::strstr(text.lines,"Pair 10000000") || std::strstr(text.lines,"PIN 10000000"));
    assert(std::strstr(text.lines,"Cal blocked") && std::strstr(text.lines,"Fault 9999999+"));
#if ROOMTONE_LAUNCHER
    if(!atom) assert(std::strstr(text.lines,"Esc to stop and lock"));
#endif
    assert(suffix()>=13);
    for (auto choice:{ui::Choice::Forget,ui::Choice::Network,ui::Choice::WebOnce,ui::Choice::Maintain}) {
        frame.choice=choice;
        assert(!suffix());
    }
    frame.choice=ui::Choice::Status;
    frame.lit=false; assert(!suffix()); frame.lit=true;
    port.exclusive=1; assert(!suffix()); port.exclusive=0;
    s.notice="Maintenance"; assert(!suffix()); s.notice=nullptr;
    frame.feedback=ui::Feedback::None;
    for(auto mode:{ui::Mode::Muted,ui::Mode::Locked}) {s.mode=mode; assert(!suffix());}
    s.mode=ui::Mode::Listening;
    frame.feedback=ui::Feedback::NoPeak;
    port.invitation_end=0;
    using View=web::StationView;
    for(auto state:{View::Off,View::Reading,View::Starting,View::Online,View::Closing,
                    View::Unavailable,View::Lost,View::Failed}) {
        port.station=state;
        assert(suffix()==1+std::strlen(web::station_hint(state)));
    }
}

int main() {
    precise_readings(true);
    precise_readings(false);
    station(true);
    station(false);
    lockout(true);
    lockout(false);
    listen(true);
    listen(false);
    ui::Atom atom;
    ui::Adv adv;
    guidance(atom,true);
    guidance(adv,false);
    for (unsigned width : {128u, 240u}) {
        unsigned rows = 0, ink = 0;
        auto draw = [&](unsigned y, const std::uint16_t* row, unsigned count) {
            assert(count == width && rows++ == y);
            for (unsigned x = 0; x < count; ++x) ink += row[x] != 0;
            return true;
        };
        assert(ui::raster("A", width, 128, draw));
        assert(rows == 128 && ink == 18);
        rows = ink = 0;
        ui::Frame frame{};
        frame.lit = true;
        frame.status.mode = ui::Mode::Locked;
        frame.choice = ui::Choice::Reset;
        const auto text = ui::render(frame);
        assert(std::strstr(text.lines, "Reset"));
        assert(ui::raster(text.lines, width, 128, draw) && ink > 18);
        assert(!ui::raster(text.lines, width, 128,
            [](unsigned y, const auto*, unsigned) { return y != 5; }));
        rows = ink = 0;
        assert(ui::raster("", width, 128, draw) && !ink);
    }
}
