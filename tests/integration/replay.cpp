#include "rig.h"
#include "trends.h"

namespace {
struct Pair {
    Rig<ui::Atom, atoms3r::Board> a;
    Rig<ui::Adv, cardputer_adv::Board> b;
    std::mt19937 random{6200};
    double max_hz{}, max_output{};
    unsigned compared_hz{}, compared_samples{};
    double frequency = tone, noise = 0.0002, amplitude = 0.12, phase = 0.7;
    double interferer{}, interference{}, jump_on_enable{};
    unsigned withdraw{}, silence_blocks = 250;
    unsigned withdraw2{}, silence2{}, flip{};
    unsigned blip{}, blip_len{}, loud_at=enable;

    void step(Fault f = Fault::none, bool authorize = true, const audio::Block* source = nullptr) {
        a.clock(f, authorize);
        b.clock(f, authorize);
        if (flip && at == flip) {
            a.plant.transfer = -a.plant.transfer;
            b.plant.transfer = -b.plant.transfer;
        }
        require(a.guard.mode() == b.guard.mode() && a.guard.transition() == b.guard.transition() &&
                a.guard.calibrated() == b.guard.calibrated() &&
                a.out.ticket.enable == b.out.ticket.enable &&
                a.guard.estimate().valid == b.guard.estimate().valid &&
                std::strcmp(a.guard.reason(), b.guard.reason()) == 0, "board state");
        if (a.guard.estimate().valid) {
            const double diff = std::abs(a.guard.estimate().hz - b.guard.estimate().hz);
            require(diff <= 0.001, "frequency");
            max_hz = std::max(max_hz, diff);
            ++compared_hz;
        }
        if (jump_on_enable && a.out.ticket.enable && at > withdraw)
            amplitude *= 1 + jump_on_enable;
        audio::Block external;
        for (unsigned i = 0; i < block; ++i) {
            const double diff = std::abs(double(a.out.output[i]) - b.out.output[i]);
            require(diff <= 0.00001, "output");
            max_output = std::max(max_output, diff);
            ++compared_samples;
            const auto n = at * block + i;
            double x = amplitude * std::cos(simulation::tau * frequency * n / audio::rate + phase)
                       + (double(random()) / 4294967296.0 - 0.5) * noise;
            if (scenario == "self" && at >= event && at < event + 250) x = 0;
            if (interference && at >= calibration && at < calibration + probes)
                x += interference * std::cos(simulation::tau * interferer * n / audio::rate);
            if (withdraw && at >= withdraw && at < withdraw + silence_blocks) x = 0;
            if (withdraw2 && at >= withdraw2 && at < withdraw2 + silence2) x = 0;
            if (blip && at >= blip && at < blip + blip_len)
                x = 0.12 * std::cos(simulation::tau * frequency * n / audio::rate + 0.7) +
                    (double(random()) / 4294967296.0 - 0.5) * noise;
            if (scenario == "no_lock" && at >= verified) x = 0;
            if (scenario == "loud" && at >= loud_at) x += 0.14 * std::sin(simulation::tau * 1000 * n / audio::rate);
            external[i] = source ? (*source)[i] : static_cast<float>(x);
        }
        a.sample(external, f);
        b.sample(external, f);
    }
};

void candidate_history() {
    // Wait long enough to lose every point in the ring, including the last burst.
    for (auto name : {"silence", "background", "bursts", "unconfirmed"}) {
        scenario = name;
        Pair p;
        const bool bursts = scenario == "bursts", calibrate = scenario == "unconfirmed";
        p.noise = scenario == "background" ? .10 : 0;
        unsigned seen = 0;
        std::string atom, adv;
        auto key = [&](unsigned press, unsigned code) {
            if (at == press || at == press + 1)
                require(p.b.panel.keys.push(code + (at == press ? 128 : 0),
                                            ui::local::Stamp((at+68)*8000u)), "key");
        };
        for (at = 0; at < 3500; ++at) {
            p.amplitude = calibrate || (bursts && at < 2250 && at % 750 < 375) ? .12 : 0;
            // Leave the ADV dark for all three bursts, then wake it for the summary.
            if (bursts) { key(20, 25); key(3000, 5); }
            p.step(Fault::none, calibrate);
            if (bursts && at == 630) require(p.b.out.draw && !p.b.out.frame.lit, "not dark");
            const auto& e = p.a.guard.estimate();
            if (p.a.guard.mode() == Mode::Listening && e.reason && !std::strcmp(e.reason, "stabilizing")) ++seen;
            if (p.a.out.draw) atom = ui::render(p.a.out.frame).lines;
            if (p.b.out.draw) adv = ui::render(p.b.out.frame).lines;
            require(!p.a.guard.snapshot().grants && !p.b.guard.snapshot().grants, "unrequested control");
        }
        require(bool(seen) == (bursts || calibrate), "input did not exercise candidate state");
        for (auto* port : {&p.a.slow_client, &p.b.slow_client}) {
            web::Report r{};
            require(port->copy((at - 1) * block, r), "no final report");
            const auto& s = r.state.summary;
            require(s.count == 16 && s.evicted && s.events == (calibrate ? 2u : 0u), "lock runs");
            if (!calibrate) {
                require(!p.a.last && !p.b.last && !r.state.candidate && !s.total, "false lock or output");
                for (const auto& point : r.history) require(!point.valid, "invented history");
            }
            require(s.candidate_only == seen * block, "candidate samples across draws and gaps");
        }
        for (const auto& screen : {atom, adv}) {
            require(screen.find(calibrate ? "Lock runs 2" : "Lock runs 0") != std::string::npos &&
                    screen.find("Cand only ") != std::string::npos &&
                    (screen.find("Cand only 0.00s") == std::string::npos) == bool(seen),
                    "cannot review short tones");
        }
        if (bursts) {
            for (; at < 3600; ++at) {
                key(3500, 41); // Clear stats on ADV, wait for the selection to be painted
                key(3570, 67);
                p.step(Fault::none, false);
            }
            require(!p.b.guard.summary().candidate_only &&
                    p.a.guard.summary().candidate_only == seen * block, "per-board clear");
            p.step(Fault::reboot, false);
            require(!p.a.guard.summary().candidate_only && !p.b.guard.summary().candidate_only, "reboot");
        }
    }
}

void confirm_while_verifying() {
    scenario="verify_confirm";
    for(bool repeat : {false,true}) {
        Rig<ui::Adv,cardputer_adv::Board> b;
        const auto select=calibration+probes+1, confirm=select+29;
        unsigned frames=0;
        for(at=0;at<verified+160;++at) {
            const unsigned key=repeat?31:15;
            const unsigned code=at==select?128+key:at==select+1?key:at==confirm?128+67:at==confirm+1?67:0;
            if(code) require(b.panel.keys.push(code,ui::local::Stamp((at+68)*8000u)),"physical key");
            b.clock(Fault::none,true);
            audio::Block x{};
            for(unsigned i=0;i<block;++i)
                x[i]=float(.12*std::cos(simulation::tau*tone*(at*block+i)/audio::rate+.7));
            b.sample(x,Fault::none);
            if(at<select) continue;
            require(!b.guard.snapshot().grants && b.sink.applied==audio::Block{},"early confirmation granted");
            if(at==confirm)
                require(std::string(b.guard.reason())=="uncalibrated","expected denial during check");
            if(!b.out.draw) continue;
            const std::string text=ui::render(b.out.frame).lines;
            require(text.find("Calibrate first")==std::string::npos,"requested another probe during verification");
            if(at<confirm) require(text.find("Wait for cal")!=std::string::npos,"early calibration cue");
            else {
                ++frames;
                require(b.guard.calibrated() && text.find(repeat?"Repeat blocked":"Single blocked")!=std::string::npos &&
                        text.find("Cal ready, reselect")!=std::string::npos,"stale calibration cue");
            }
        }
        require(frames>=3,"missing post-verification frames");
    }
}

void action_feedback() {
    confirm_while_verifying();
    struct Case { const char* name; bool repeat; unsigned confirm; const char* action; const char* hint; };
    for (auto c : {Case{"uncalibrated",false,enable,"Single blocked","Calibrate first"},
                   Case{"uncalibrated",true,enable,"Repeat blocked","Calibrate first"},
                   Case{"silent",false,calibration,"Cal blocked","Wait for stable peak"},
                   Case{"offset",false,enable,"Single blocked","Hz changed"},
                   Case{"no_lock",true,enable,"Wait repeat","cancel"},
                   Case{"confirmed",false,enable,"Control once","stop"}}) {
        scenario=c.name;
        Pair p;
        p.a.continuous=p.b.continuous=c.repeat;
        if (scenario=="silent") p.noise=p.amplitude=0;
        const bool denied=scenario!="no_lock" && scenario!="confirmed";
        unsigned frames=0;
        for (at=0;at<c.confirm+460;++at) {
            if (scenario=="offset" && at==verified) p.frequency+=.06;
            p.step();
            if (at<c.confirm) continue;
            if (at==c.confirm) require(!p.a.out.draw && !p.b.out.draw,"expected between draws");
            if (denied)
                require(p.a.guard.mode()==Mode::Listening && !p.a.guard.snapshot().grants &&
                        !p.b.guard.snapshot().grants && p.a.last<c.confirm*block &&
                        p.b.last<c.confirm*block,"rejected action ran");
            else require(p.a.guard.snapshot().grants==1 && p.b.guard.snapshot().grants==1,"missing grant");
            require(p.a.out.draw==p.b.out.draw,"display cadence differs");
            if (!p.a.out.draw) continue;
            ++frames;
            for (const auto* out : {&p.a.out,&p.b.out}) {
                const std::string screen=ui::render(out->frame).lines;
                const bool atom=out==&p.a.out;
                if (frames<=3) {
                    require(screen.find(c.action)!=std::string::npos,"missing action outcome");
                    require(screen.find(c.hint)!=std::string::npos,"missing next step");
                    if (!denied)
                        require(screen.find(atom?"Screen key":"Esc")!=std::string::npos &&
                                screen.find(atom?"Esc":"Screen key")==std::string::npos,"wrong exit");
                    if (scenario=="uncalibrated")
                        require(screen.find("100.00 Hz Mic")!=std::string::npos,"lost live lock");
                }
                if (!denied || at>=c.confirm+375)
                    require(screen.find("blocked")==std::string::npos,"stale rejection");
            }
        }
        require(frames>=7,"missing draws");
    }
}

void cold_competition() {
    // Two beat maxima that fooled a single residual envelope, even after
    // the conventional five-second check. No prior model is available.
    scenario="ambiguous_at_calibration";
    for(int i : {19,27}) {
        Pair p;
        at=0;
        p.step();
        std::mt19937 noise(43570+i);
        const double phase=simulation::tau*(i+.7)/32;
        const double offset=simulation::tau*.005*(4+.07*(i%7-3));
        for(at=1;at<enable+250;++at) {
            audio::Block x{};
            for(unsigned j=0;j<block;++j) {
                const double t=simulation::tau*((at-1)*block+j)/audio::rate;
                x[j]=float(.12*(std::cos(103.625*t+phase)+.85*std::cos(103.62*t+phase+offset)+
                                 std::sqrt(.15)*(2.*noise()/4294967296.-1)));
            }
            p.step(Fault::none,true,&x);
            if(at==calibration)
                require(p.a.guard.estimate().peak_pending,"missing challenge at confirmation");
            require(p.a.guard.mode()==Mode::Listening && !p.a.guard.calibrated() &&
                    !p.a.guard.snapshot().grants && !p.a.probe_blocks && !p.b.probe_blocks &&
                    p.a.sink.applied==audio::Block{} && p.b.sink.applied==audio::Block{},"unverified probe");
        }
    }
}

void withdrawal_phases() {
    // Two 100 ms reports cover 25 blocks. A terminal amplitude step can
    // straddle either report, before or on the third low reconstruction.
    scenario="withdrawal_phase";
    for(unsigned phase=0;phase<25;++phase) {
        Pair p;
        p.a.continuous=p.b.continuous=true;
        p.withdraw=event+phase;
        bool withdrew=false,waiting=false;
        for(at=0;at<p.withdraw+1300;++at) {
            p.step();
            const auto& g=p.a.guard;
            if(at+1==p.withdraw) require(g.mode()==Mode::Controlling && p.a.sink.applied!=audio::Block{} &&
                                        p.b.sink.applied!=audio::Block{},"silent before withdrawal");
            if(at<p.withdraw) continue;
            if(g.mode()==Mode::Withdraw) {
                withdrew=true;
                require(g.snapshot().missing==p.withdraw*block && p.b.guard.snapshot().missing==p.withdraw*block,
                        "moved stop origin");
            }
            if(g.mode()==Mode::Waiting) waiting=true;
            if(at>=p.withdraw+3 && at<p.withdraw+p.silence_blocks+steady_blocks)
                require(p.a.sink.applied==audio::Block{} && p.b.sink.applied==audio::Block{},"unsafe recurrence");
        }
        require(withdrew && waiting && p.a.guard.mode()==Mode::Controlling &&
                p.a.sink.applied!=audio::Block{} && p.b.sink.applied!=audio::Block{},"missing normal recovery");
    }
    // A drop on a report boundary is not proof of silence. Returning
    // during withdrawal, a concurrent stop or a lost block all veto re-entry.
    for(Fault f : {Fault::none,Fault::stop,Fault::gap}) {
        Pair p;
        p.a.continuous=p.b.continuous=true;
        p.withdraw=event+11;
        p.silence_blocks=3;
        for(at=0;at<p.withdraw+1300;++at) {
            p.step(at==p.withdraw+2?f:Fault::none);
            if(at>=p.withdraw+3)
                require(p.a.sink.applied==audio::Block{} && p.b.sink.applied==audio::Block{},"replayed after fault");
        }
        require(p.a.guard.mode()==Mode::Locked && !p.a.guard.calibrated(),"unsafe release");
        if(f==Fault::none) require(std::string(p.a.guard.reason())=="mismatch","unverified disappearance");
    }
}

void changing_conditions() {
    // Two equal tones 5 mHz apart start at a beat maximum. At first even
    // the phase and level match the previously confirmed carrier.
    struct Change { unsigned start; bool split, noisy; double hz=tone; };
    for(auto [start,split,noisy,hz] : {
            Change{enable-250,true,false}, Change{enable-250,false,false},
            Change{event,true,false}, Change{event,true,true},
            Change{event+8,true,true}, Change{event+11,true,true},
            Change{enable-250,true,false,93}, Change{enable-250,false,false,93},
            Change{event+11,true,false,93}, Change{event+11,true,false,110},
            Change{event+8,true,true,90}, Change{event+24,true,true,105},
            // With this 20 dB background 93 Hz may still be checking
            // the peak at block 3000. Verify actual TX before the change.
            Change{event+3000+11,true,true,93}}) {
        scenario="new_noise_"+std::to_string(hz)+"_"+std::to_string(start);
        Pair p;
        p.frequency=hz;
        p.a.continuous=p.b.continuous=true;
        bool stopped=false;
        for(at=0;at<start+30*audio::rate/block;++at) {
            if(noisy && at==verified) p.noise=.12*std::sqrt(.06);  // 20 dB after calibration
            if(at<start) { p.step(); continue; }
            if(start>=event && at==start)
                require(p.a.guard.mode()==Mode::Controlling && p.a.sink.applied!=audio::Block{} &&
                        p.b.sink.applied!=audio::Block{},"no prior output");
            audio::Block x{};
            for(unsigned i=0;i<block;++i) {
                const double t=simulation::tau*(at*block+i)/audio::rate;
                const double dt=simulation::tau*((at-start)*block+i)/audio::rate;
                const double gain=split?std::cos(.0025*dt):1.;
                x[i]=float(.12*(gain*std::cos(hz*t+.7)+std::sqrt(.15)*(2.*p.random()/4294967296.-1)));
            }
            p.step(Fault::none,true,&x);
            if(start<enable && at>=enable && (split || at<enable+steady_blocks))
                require(p.a.guard.mode()==Mode::Waiting && !p.a.out.ticket.enable &&
                        p.a.sink.applied==audio::Block{} && p.b.sink.applied==audio::Block{},"stale peak evidence");
            if(p.a.guard.mode()==Mode::Locked) stopped=true;
            if(start>=event && (stopped || at>=start+15))
                require(p.a.guard.mode()==Mode::Locked && std::string(p.a.guard.reason())=="lost_lock" &&
                        !p.a.out.ticket.enable && !p.a.guard.calibrated() &&
                        p.a.sink.applied==audio::Block{} && p.b.sink.applied==audio::Block{},"stale control");
        }
        if(!split) require(p.a.guard.mode()==Mode::Controlling && p.a.active_blocks,"missed new single peak");
    }
}

// Join the two tones at the deadline, so even the wrong one can have
// continuous phase. Also try a partial block and a phase step at equal Hz.
void boundary_evidence() {
    constexpr unsigned end=event+recurrence/block;
    struct Case {
        unsigned early;
        double hz, jump;
        unsigned skip;
        bool resume, reset=false;
        double background=0;
        bool reverse=false;
    };
    for(auto c : {Case{12,100.1,0,0,false},Case{2,103,0,0,false},
                  Case{2,100.051,0,0,false},Case{12,100.04,0,0,true},
                  // A phase reset of 0.005 rad per block hides the detuning.
                  Case{2,100.1,0,0,false,true},Case{12,100.1,0,0,false,true},
                  // A periodic background is correlated across the 40-sample
                  // lag. It cannot be subtracted as independent noise.
                  Case{20,100.1,0,0,false,true,.0012,true},
                  Case{30,100.1,0,0,false,true,.0033},
                  Case{30,100,0,0,true,true,.0012},
                  Case{1,100,.25,0,false},Case{1,100,0,48,false},
                  // The final confirmation and expiry can share a tick.
                  Case{warmup_blocks+steady_blocks,100,0,48,false},
                  Case{warmup_blocks+steady_blocks,100,0,0,true},
                  Case{1,100,0,0,true},Case{12,100.03,0,0,true}}) {
        scenario="boundary "+std::to_string(c.hz)+" "+std::to_string(c.jump)+" "+std::to_string(c.skip);
        Pair p;
        p.withdraw=event;
        p.silence_blocks=end-c.early-event;
        unsigned expired=0;
        for(at=0;at<end+1000;++at) {
            if(at>=end-c.early && at<end) {
                audio::Block x{};
                for(unsigned j=at==end-c.early?c.skip:0;j<block;++j) {
                    double dt=(double(at)*block+j-end*block)/audio::rate;
                    const double delta=(c.reverse && at>=end-c.early/2 ? -1 : 1)*(c.hz-tone);
                    const double turns=c.reset ? tone*dt+delta*(j-63.5)/audio::rate : c.hz*dt+c.jump;
                    x[j]=float(.12*std::cos(.7+simulation::tau*turns)+(j%2?-c.background:c.background));
                }
                p.step(Fault::none,true,&x);
            } else p.step();
            if(at==end-100)
                require(p.a.guard.mode()==Mode::Recur && p.a.guard.snapshot().missing==event*block,
                        "wrong return window");
            if(at<end-c.early) continue;
            if(std::string_view(p.a.guard.reason())=="expired") expired=at;
            if(!c.resume || at<end-c.early+warmup_blocks+steady_blocks)
                require(!p.a.out.ticket.enable && p.a.sink.applied==audio::Block{} &&
                        p.b.sink.applied==audio::Block{},"unqualified return");
        }
        if(c.resume)
            require(!expired && p.a.guard.mode()==Mode::Controlling &&
                    p.a.sink.applied!=audio::Block{} && p.b.sink.applied!=audio::Block{},"lost good prefix");
        else
            require(expired && expired<=end-c.early+warmup_blocks+steady_blocks+1 &&
                    p.a.guard.mode()==Mode::Listening && !p.a.guard.snapshot().single,"no expiry");
    }
}

// Each interruption must be observed after real control, withdrawal
// and return. Any enable is a failure even if TX stayed silent.
template<typename Step>
void reject_return(unsigned early, Step step) {
    constexpr unsigned end=event+recurrence/block;
    Pair p;
    p.withdraw=event;
    p.silence_blocks=end-early-event;
    p.noise=0;
    bool expired=false;
    for(at=0;at<end+810;++at) {
        step(p);
        if(at==event-1) require(p.a.sink.applied!=audio::Block{},"no initial control");
        if(at==end-early) require(p.a.guard.mode()==Mode::Recur,"missing window");
        if(at<end-early) continue;
        require(!p.a.out.ticket.enable && p.a.sink.applied==audio::Block{} &&
                p.b.sink.applied==audio::Block{},"interrupted candidate resumed");
        if(std::string_view(p.a.guard.reason())=="expired") expired=true;
    }
    require(expired && p.a.guard.mode()==Mode::Listening && !p.a.guard.snapshot().single,"not expired");
}

void interrupted_return() {
    constexpr unsigned end=event+recurrence/block;
    // Opposite frequency errors cancel in the average. Keep the phase
    // continuous through both changes.
    for(unsigned early : {12u,126u}) {
        scenario="opposite detuning "+std::to_string(early);
        reject_return(early,[&](Pair& p) {
            if(at>=end-early && at<end) {
                const double delta=at<end-early/2?.1:-.1;
                p.frequency=tone+delta;
                p.phase=.7-simulation::tau*delta*(end-early/2)*block/audio::rate;
                p.phase+=simulation::tau*.1*(early/2)*block/audio::rate;
            }
            if(at==end) { p.frequency=tone; p.phase=.7; }
            p.step();
        });
    }

    // A louder remainder can hide the interruption in a full-period fit.
    struct Gap { unsigned early, offset=0; double floor=0; unsigned erased=48; };
    for(auto c : {Gap{1},Gap{12},Gap{126},Gap{1,0,.002},Gap{1,160},Gap{1,80000,.002},
                  Gap{warmup_blocks+steady_blocks},Gap{1,0,.002,16}}) {
        scenario="gap "+std::to_string(c.erased)+" at "+std::to_string(c.offset)+
                 " after "+std::to_string(c.early)+" with "+std::to_string(c.floor);
        reject_return(c.early,[&](Pair& p) {
            p.phase=simulation::tau*(.25-(c.erased-1)/320.);
            if(at<end+c.offset/block || at>end+(c.offset+159)/block) return p.step();
            audio::Block x{};
            for(unsigned i=0;i<block;++i) {
                const unsigned n=(at-end)*block+i;
                const unsigned j=n-c.offset;
                const double gain=c.erased==48 && j<160?1.174:1;
                if(j<c.erased) x[i]=float(i%2?-c.floor:c.floor);
                else x[i]=float(.12*gain*std::cos(simulation::tau*n/160+p.phase));
            }
            p.step(Fault::none,true,&x);
        });
    }

    for(unsigned offset : {0u,625u}) {
        scenario="change after deadline "+std::to_string(offset);
        reject_return(1,[&](Pair& p) {
            if(at==end+offset) {
                p.frequency=103;
                p.phase=.7-simulation::tau*3*at*block/audio::rate;
            }
            if(at==end+offset+1) {
                p.frequency=tone;
                p.phase=.7+simulation::tau*3*block/audio::rate;
            }
            p.step();
        });
    }

    // Each full block fits 100 Hz. The phase can nevertheless walk
    // between blocks, including within the final tracker update.
    for (unsigned spacing : {1u,5u}) {
        const unsigned first=end+(spacing==1?738:730);
        scenario="phase steps "+std::to_string(spacing);
        reject_return(1,[&](Pair& p) {
            if (at>=first && at<=end+748)
                p.phase=.7+.08*(1+(at-first)/spacing);
            else if (spacing==1) p.phase=.7;
            p.step();
        });
    }

    // Change frequency with center phase unchanged. Test a single
    // interruption and repeated resets masked by a coherent background.
    struct Detune {
        unsigned early, start, count;
        double offset, alternating=0, beat=0, overtone=0, high=1000;
        bool centered=false, continuous=false;
    };
    for(auto c : {Detune{125,end-1,1,.5,0},Detune{1,end+625,1,.5,.0033},
                  Detune{30,end-30,30,.1,0,.00022},Detune{1,end+718,30,.1,0,.00022},
                  // A weak coherent tone can bias both short fits.
                  Detune{1,end+748,1,.06,0,.00012},Detune{1,end+748,1,-.06,0,.00022},
                  Detune{1,end+748,1,.06,.0002,.00012},
                  Detune{1,end+718,30,.06,0,.00036},
                  // The last block before enable, with a background
                  // that cancels in 1 ms averages but not in raw pairs.
                  Detune{1,end+748,1,.5,0,0,.0014},
                  // A new high-frequency background can enlarge the
                  // fit residuals without increasing the allowed detuning.
                  Detune{1,end+748,1,.06,0,0,.0002,7200},
                  Detune{1,end+748,1,.1,0,0,.0014,7600,true},
                  Detune{1,end+748,1,.06,0,0,.0002,7200,false,true}}) {
        scenario="local detuning "+std::to_string(c.offset)+" at "+std::to_string(c.start);
        reject_return(c.early,[&](Pair& p) {
            if(at<(c.continuous?end-c.early:c.start) || at>=c.start+c.count) return p.step();
            const double offset=at<c.start?0:c.offset;
            audio::Block x{};
            for(unsigned i=0;i<block;++i) {
                const double t=(double(at)*block+i-end*block)/audio::rate;
                const double overtone=c.centered
                    ?std::sin(simulation::tau*(i-63.5)*c.high/audio::rate)
                    :std::cos(simulation::tau*(c.continuous?t:i/double(audio::rate))*c.high);
                const double noise=c.beat*std::cos(.7+simulation::tau*(225*t+1./256))+
                                   c.overtone*overtone+
                                   (i%2?-c.alternating:c.alternating);
                x[i]=float(.12*std::cos(.7+simulation::tau*(tone*t+offset*(i-63.5)/audio::rate))+noise);
            }
            p.step(Fault::none,true,&x);
        });
    }
}

// A block can be inside the calibration tolerance but outside the
// tolerance around the previous capture. Check both directions.
void different_capture() {
    constexpr unsigned end=event+recurrence/block;
    for(double sign : {-1.,1.}) for(unsigned change : {end-1,end+748}) for(bool wrong : {false,true}) {
        scenario="capture "+std::to_string(sign)+" at "+std::to_string(change);
        Pair p;
        p.noise=0;
        p.withdraw=event;
        const unsigned back=change<end?end-125:end-1;
        p.silence_blocks=back-event;
        bool expired=false;
        for(at=0;at<end+810;++at) {
            if(at==verified) p.frequency=tone+sign*.04;
            if(at==event) p.frequency=tone;
            if(at==change) {
                audio::Block x{};
                const double shift=-sign*(wrong?.04:.005);
                for(unsigned i=0;i<block;++i) {
                    const double t=(double(at)*block+i-end*block)/audio::rate;
                    x[i]=float(.12*std::cos(.7+simulation::tau*(tone*t+shift*(i-63.5)/audio::rate)));
                }
                p.step(Fault::none,true,&x);
            } else p.step();
            if(at==event-1)
                require(p.a.sink.applied!=audio::Block{} && std::abs(p.a.out.ticket.hz-p.frequency)<.001,
                        "wrong first capture");
            if(at==back) require(p.a.guard.mode()==Mode::Recur && p.a.out.ticket.hz==tone,"no recurrence");
            if(at<back) continue;
            if(std::string_view(p.a.guard.reason())=="expired") expired=true;
            if(wrong || at<back+warmup_blocks+steady_blocks)
                require(!p.a.out.ticket.enable && p.a.sink.applied==audio::Block{} &&
                        p.b.sink.applied==audio::Block{},"outside previous capture tolerance");
        }
        if(wrong) require(expired && p.a.guard.mode()==Mode::Listening,"single retained");
        else require(!expired && p.a.sink.applied!=audio::Block{} &&
                     p.b.sink.applied!=audio::Block{},"lost compatible capture");
    }
}

// One noisy edge close to a turning point is insufficient to infer
// a phase reset. Keep the two good blocks and their original start.
void shifted_return() {
    constexpr unsigned end=event+recurrence/block;
    scenario="two blocks near a turning point";
    Pair p;
    p.withdraw=event;
    p.silence_blocks=recurrence/block-2;
    for(at=0;at<end+810;++at) {
        if(at==end-2) p.phase+=simulation::tau/4;
        p.step();
        if(at==event-1) require(p.a.sink.applied!=audio::Block{},"no initial control");
        if(at==end) require(p.a.guard.snapshot().candidate==(end-2)*block,"lost start");
        if(at>=end-2 && at<end-2+warmup_blocks+steady_blocks)
            require(!p.a.out.ticket.enable && p.a.sink.applied==audio::Block{} &&
                    p.b.sink.applied==audio::Block{},"early return");
    }
    require(p.a.guard.mode()==Mode::Controlling && p.a.sink.applied!=audio::Block{} &&
            p.b.sink.applied!=audio::Block{},"lost shifted return");
}

void noisy_return() {
    // The event reappears just before 30 s. It may cross the boundary
    // for one re-check, never to extend single mode until a peak passes.
    scenario="late_noisy";
    for(bool repeat : {false,true}) {
        Pair p;
        p.a.continuous=p.b.continuous=repeat;
        p.withdraw=event;
        p.silence_blocks=3738;
        const auto back=event+p.silence_blocks;
        bool pending=false;
        unsigned expired=0, reads=0;
        for(at=0;at<back+3300;++at) {
            if(at==event)
                require(p.a.sink.applied!=audio::Block{} && p.b.sink.applied!=audio::Block{},"missing first run");
            if(at==back) p.noise=.12*std::sqrt(.6);  // 10 dB single tone
            const auto prev = p.a.guard.summary().candidate_only;
            p.step();
            auto& g=p.a.guard;
            if (ui::active(g.mode()) || g.mode() == Mode::Withdraw)
                require(g.summary().candidate_only == prev, "probe, control or withdrawal counted");
            if(at<back) continue;
            if (!std::strcmp(g.reason(),"peak_check") && g.mode()==(repeat?Mode::Waiting:Mode::Recur)) {
                pending=true;
                require(g.summary().candidate_only == prev + block &&
                        p.b.guard.summary().candidate_only == prev + block, "missing pending recheck");
            }
            if(!expired && std::strcmp(g.reason(),"expired")==0 && g.mode()==Mode::Listening) expired=at;
            // The detector has moved on. A phone reading once per second
            // must still learn that single mode ended, then lose the hint.
            if(expired && reads<4 && at==expired+100+125*reads) {
                const auto expected=reads<3?ui::Feedback::Expired:ui::Feedback::None;
                for(auto* port : {&p.a.slow_client,&p.b.slow_client}) {
                    web::Report value{};
                    require(port->copy(at*block,value) && value.feedback==expected &&
                            value.state.mode==Mode::Listening && !value.state.output_fraction,
                            "lost or stale web expiry");
                }
                ++reads;
            }
            if(!repeat || !g.estimate().confirmed())
                require(!p.a.out.ticket.enable && p.a.sink.applied==audio::Block{} &&
                        p.b.sink.applied==audio::Block{},"unverified return");
        }
        require(pending && bool(expired)!=repeat && reads==(repeat?0u:4u),"missed late recheck");
        require(p.a.guard.mode()==(repeat?Mode::Controlling:Mode::Listening) &&
                (p.a.sink.applied!=audio::Block{})==repeat,"wrong return policy");
    }
}

void competing_tones(double center) {
    // The previous calibration is genuine. Only change the external input.
    struct Trial { double spacing; unsigned phase; double ratio; bool cancel = false; };
    for (auto trial : {Trial{.01,1,.85}, Trial{.01,1,1}, Trial{.015,2,.85}, Trial{.015,2,1},
                       Trial{.005,0,.85}, Trial{.005,1,1}, Trial{0,1,0}, Trial{0,1,0,true}}) {
        scenario="competing_"+std::to_string(center)+"_"+std::to_string(trial.spacing)+"_"+
                 std::to_string(trial.ratio);
        Pair p;
        p.frequency=center;
        p.a.continuous=p.b.continuous=true;
        std::mt19937 noise(510+trial.phase);
        roomtone::Tracker observer;
        roomtone::Estimate estimate{};
        unsigned raw=0, checked=0, first=0;
        bool saw_check=false, cancelled=false;
        for(at=0;at<enable+26*audio::rate/block;++at) {
            if(at<verified) { p.step(); continue; }
            audio::Block x{};
            for(unsigned i=0;i<block;++i) {
                const double t=simulation::tau*((at-verified)*block+i)/audio::rate;
                const double other=std::sin((center-trial.spacing)*t+trial.phase*simulation::tau/8);
                x[i]=float(.12*(std::sin(center*t)+trial.ratio*other+
                                 std::sqrt(.15)*(2.*noise()/4294967296.-1)));
            }
            if(observer.push((at-verified)*block,x,estimate) && estimate.valid) {
                ++raw;
                if(estimate.confirmed()) ++checked;
            }
            if(trial.cancel && saw_check && !cancelled) {
                p.a.command=p.b.command=Command::Cancel;
                cancelled=true;
            }
            p.step(Fault::none,true,&x);
            if(at==enable) require(p.a.guard.calibrated() && p.a.guard.snapshot().grants==1 &&
                                   p.b.guard.snapshot().grants==1,"not armed");
            if(at>=enable && p.a.out.draw && std::string(p.a.guard.reason())=="peak_check" && !cancelled) {
                const auto check = [](const auto& rig, const char* cancel) {
                    const auto& s=rig.out.frame.status;
                    const auto& reading=rig.guard.estimate();
                    const std::string screen=ui::render(rig.out.frame).lines;
                    require(rig.out.draw && reading.peak_pending &&
                            diagnostics::snapshot(s.mode,reading).locked_hz==0 &&
                            s.mode==Mode::Waiting && !s.valid && s.candidate &&
                            screen.find("Checking peaks")!=std::string::npos &&
                            screen.find("-- Hz")!=std::string::npos &&
                            screen.find(cancel)!=std::string::npos, "peak check display");
                };
                check(p.a,"Screen key to cancel");
                check(p.b,"Esc to cancel");
                saw_check=true;
            }
            const bool active=p.a.guard.mode()==Mode::Controlling || p.a.out.ticket.enable ||
                              p.a.sink.applied!=audio::Block{} || p.b.sink.applied!=audio::Block{};
            if(trial.ratio || trial.cancel) require(!active,"unsafe control");
            if(cancelled) require(p.a.guard.mode()==Mode::Listening,"cancel ignored");
            if(!first && p.a.sink.applied!=audio::Block{} && p.b.sink.applied!=audio::Block{}) first=at;
        }
        // Report even the raw V1 false locks withheld from Control.
        std::cout<<scenario<<" raw="<<raw<<" checked="<<checked<<" first_tx="<<first
                 <<" cancelled="<<cancelled<<'\n';
        if(trial.ratio) require(!checked && p.a.guard.mode()==Mode::Waiting,"competing peaks not rejected");
        else if(trial.cancel) require(cancelled && checked,"cancel must survive later resolution");
        else require(saw_check && checked && first && p.a.guard.mode()==Mode::Controlling,
                     "single tone did not recover");
    }
}

// Keep the real button and calibration sequence. Verify the speaker
// command and the returned microphone samples, not just the estimate.
void moving_tone() {
    constexpr unsigned second = audio::rate / block;
    constexpr unsigned change = event + 10*second;
    for (bool rival : {false, true}) {
        scenario = rival ? "drift_fan" : "drift_recur";
        Pair p;
        p.frequency = 93;
        p.a.continuous = p.b.continuous = true;
        double phase = p.phase, off = 0, on = 0;
        bool withdrew = false, waiting = false;
        for (at = 0; at < change + 12*second; ++at) {
            audio::Block x{};
            for (unsigned i = 0; i < block; ++i) {
                const auto n = at*block+i;
                const double t = std::max(0., double(n)/audio::rate - double(event)/second);
                double value = .12*std::cos(phase);
                if (at >= change) {
                    if (rival) value += .12*std::sin(simulation::tau*94*n/audio::rate);
                    else if (at < change + 2*second) value = 0;
                }
                // After the silent interval, return to the calibrated frequency.
                phase += simulation::tau*(93 + (at < change ? .04*std::min(t/6,1.) : 0.))/audio::rate;
                x[i] = float(value + p.noise*(double(p.random())/4294967296. - .5));
            }
            p.step(Fault::none, true, &x);
            const auto& g = p.a.guard;
            const bool silent = p.a.sink.applied == audio::Block{} && p.b.sink.applied == audio::Block{};
            if (at >= event && at < change) {
                require(g.mode() == Mode::Controlling && p.a.sink.applied != audio::Block{} &&
                        p.b.sink.applied != audio::Block{} && p.a.out.ticket.hz == 93, "lost moving source");
                if (at >= event + 6*second) {
                    for (unsigned i = 0; i < block; ++i) {
                        off += double(x[i])*x[i];
                        on += double(p.a.bus.input[i])*p.a.bus.input[i];
                    }
                }
                if (at+1 == change)
                    require(std::abs(g.estimate().hz - 93.04) <= .002, "tracking stayed at carrier");
            }
            if (at < change) continue;
            if (rival) {
                if (at >= change+15 || g.mode() == Mode::Locked)
                    require(silent && g.mode() == Mode::Locked && !g.calibrated(), "continued over fan");
            } else {
                withdrew |= g.mode() == Mode::Withdraw;
                waiting |= g.mode() == Mode::Waiting;
                if (at >= change+3 && at < change+2*second+steady_blocks)
                    require(silent, "premature recovery after drift");
            }
        }
        require(on > 0 && off > 10*on, "moving source not attenuated");
        if (!rival) require(withdrew && waiting && p.a.guard.mode() == Mode::Controlling &&
                            p.a.sink.applied != audio::Block{} && p.b.sink.applied != audio::Block{},
                            "did not requalify after drift");
        std::cout << scenario << " paired=" << 10*std::log10(off/on)
                  << " dB reason=" << p.a.guard.reason() << '\n';
    }
}

// Activation alone is not evidence of a running controller. Change
// the first reference block on first enable and on a later recurrence.
void changed_reference() {
    for (bool again : {false, true}) for (double jump : {-.01, .01}) {
        scenario = again ? "changed_return" : "changed_start";
        Pair p;
        p.frequency = 93;
        p.a.continuous = p.b.continuous = true;
        p.jump_on_enable = jump;
        if (again) p.withdraw = event;
        unsigned attempt = 0;
        bool ran = false;
        for (at = 0; at < event + 1600; ++at) {
            p.step();
            if (p.a.out.ticket.enable && at > p.withdraw) {
                require(!attempt, "started again after reference changed");
                attempt = at;
            }
            const bool silent = p.a.sink.applied == audio::Block{} && p.b.sink.applied == audio::Block{};
            if (!attempt) {
                ran |= at >= enable && !silent;
                continue;
            }
            require(silent, "drove an unverified reference");
            if (at >= attempt + 16)
                require(p.a.guard.mode() == Mode::Locked && !p.a.guard.calibrated() &&
                        !std::strcmp(p.a.guard.reason(), "lost_lock"), "changed reference not locked out");
        }
        require(attempt && attempt + 16 < at && ran == again, "missed reference change");
        std::cout << scenario << " jump=" << jump << " attempt=" << attempt
                  << " muted reason=" << p.a.guard.reason() << '\n';
    }
}

void contaminated_probes() {
    // Include quarter-cycle advances per segment.
    const double quarter = double(audio::rate) / (4 * phase_blocks * block);
    for (double offset : {1.1, -1.1, quarter, -quarter, 3 * quarter, -3 * quarter, 0.25, -0.25}) {
        scenario = "nearby_" + std::to_string(offset);
        Pair p;
        p.a.plant.transfer = p.b.plant.transfer = IQ{};
        p.noise = 0;
        p.interferer = tone + offset;
        p.interference = std::abs(offset) == quarter ? 0.015 : 0.03;
        for (at = 0; at <= enable; ++at) {
            p.step();
            if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "no probe");
            if (at >= calibration + probes)
                require(p.a.guard.mode() == Mode::Locked && !p.a.guard.calibrated(),
                        "interference accepted as path");
        }
        require(!p.a.active_blocks && p.a.last < (calibration + probes) * block, "unexpected replay");
    }
}

void rejected_probes() {
    for (bool disconnected : {true, false}) {
        for (unsigned stop : {960u, 1010u, 955u, 1065u, 0u, calibration, calibration + probes}) {
            if (stop == calibration && !disconnected) continue;
            if (stop == calibration + probes && disconnected) continue;
            scenario = "bad_probe";
            Pair p;
            if (disconnected) p.a.plant.transfer = p.b.plant.transfer = IQ{};
            p.withdraw = stop;
            if (stop == 960) p.silence_blocks = 1076 - stop;
            p.noise = 0;
            const bool reboot = !disconnected && !stop;
            for (at = 0; at <= event; ++at) {
                p.step(reboot && at == 1200 ? Fault::reboot : Fault::none);
                if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "no probe");
                if (at == verified && stop == calibration + probes)
                    require(std::strcmp(p.a.guard.reason(), "background") == 0, "missed background step");
                if (at == 1199) {
                    if (reboot) require(p.a.guard.calibrated(), "missing pre-reboot model");
                    else require(p.a.guard.mode() == Mode::Locked && !p.a.guard.calibrated(),
                                 "accepted invalid probe");
                }
                if (at == enable) {
                    require(p.a.guard.estimate().valid, p.a.guard.reason());
                    require(p.a.guard.mode() == Mode::Listening && !p.a.guard.calibrated(),
                            "false calibration enabled");
                    require(std::strcmp(p.a.guard.reason(), "uncalibrated") == 0, "no enable attempt");
                }
            }
            require(!p.a.active_blocks && p.a.last < (calibration + probes) * block,
                    "unsafe calibration recovery");
        }
    }
}

void probe_withdrawal() {
    scenario = "probe_withdrawal";
    for (unsigned stop : {calibration, calibration - 1, calibration + 100}) {
        Pair p;
        p.withdraw = stop;
        for (at = 0; at <= event; ++at) {
            // Restore the source after 2 s, without a second authorization.
            p.step(Fault::none, at <= calibration + 1);
            if (at == calibration) require(p.a.guard.mode() == Mode::Calibrating, "probe did not start");
            if (at >= stop + 250) {
                require(p.a.last < stop * block + 2 * audio::rate &&
                        p.b.last < stop * block + 2 * audio::rate, "V5 probe timeout or replay");
                require(!ui::active(p.a.guard.mode()), "still active");
            }
        }
        require(p.a.last >= stop * block && !p.a.active_blocks, "missing probe or unauthorized control");
        std::cout << "probe withdrawal block=" << stop << " silent_after_samples="
                  << p.a.last + 1 - stop * block << std::endl;
    }
}

void frequency_cases() {
    using roomtone::Control;
    require(Control::matches(99.6, 99.65) && Control::matches(99.65, 99.6) &&
            !Control::matches(99.6, 99.651) && Control::matches(94.999, 95) &&
            Control::matches(105.001, 105) && Control::matches(90, 90.05) &&
            Control::matches(90.05, 90) && Control::matches(93, 93.05) &&
            Control::matches(109.95, 110) && Control::matches(93.05, 93) &&
            !Control::matches(93, 93.051) && !Control::matches(93, 100) &&
            !Control::matches(89.999, 90) && !Control::matches(90, 89.999) &&
            !Control::matches(110.001, 110) && !Control::matches(110, 110.001) &&
            !Control::matches(100, std::numeric_limits<double>::infinity()) &&
            !Control::matches(std::numeric_limits<double>::quiet_NaN(), 100), "frequency limits");
    for (const char* test : {"boundary", "offset"}) {
        scenario = test;
        Pair p;
        p.frequency = 99.6005;
        p.noise = 0.12 * std::sqrt(0.6);
        p.random.seed(6203);
        for (at = 0; at <= event; ++at) {
            if (at == verified && scenario == "offset") p.frequency += 0.06;
            p.step();
            auto& g = p.a.guard;
            if (at == calibration) require(p.a.out.ticket.hz == 99.6, "calibration frequency");
            if (at < enable) continue;
            if (scenario == "boundary") {
                if (at == enable) require(g.estimate().hz == 99.601, "relock frequency");
                require(g.mode() == Mode::Controlling, g.reason());
                require(p.a.out.ticket.hz == 99.601, "carrier drift");
            } else {
                require(g.mode() == Mode::Listening && g.estimate().valid &&
                        std::strcmp(g.reason(), "frequency") == 0 && p.a.last < enable * block, "offset");
            }
        }
        if (scenario == "boundary") require(std::abs(p.a.out.ticket.applied) > 0.1, "no control");
    }
}

void faults() {
    std::ofstream log("faults.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "mode,fault,trigger,last_nonzero,zero,reason\n";
    for (unsigned injection : {0u, 500u, 1000u, event, 20u, 2200u, 3004u, 3030u}) {
        for (Fault f : {Fault::stop, Fault::overload, Fault::nan, Fault::gap, Fault::blocked,
                        Fault::reboot, Fault::gain, Fault::path, Fault::board, Fault::panel, Fault::stale}) {
            if (f > Fault::reboot && injection != event) continue;
            scenario = names[int(f)];
            Pair p;
            if (injection == 2200) p.withdraw = 2000;
            if (injection > event) p.withdraw = event;
            for (at = 0; at < injection; ++at)
                p.step(injection == 20 && at == 10 ? Fault::stop : Fault::none);
            const auto mode = p.a.guard.mode();
            if (injection == 2200) require(mode == Mode::Waiting, "not waiting");
            if (injection == 3004) require(mode == Mode::Withdraw, "not withdrawing");
            if (injection == 3030) require(mode == Mode::Recur, "not in window");
            const auto old = p.a.prior;
            if (ui::active(mode)) require(p.a.last >= (at - 1) * block, "no pending signal");
            p.step(f);
            if (ui::active(p.a.guard.mode()) || ui::armed(p.a.guard.mode()) || p.a.guard.mode() == Mode::Listening) {
                ++at;
                p.step();
            }
            require(p.a.guard.mode() == (f == Fault::reboot ? Mode::Muted : Mode::Locked), "no trip");
            require((at - injection) * block <= 1600 && p.a.last < at * block + unsigned(!at), "V5");
            require(!p.a.guard.calibrated(), "stale calibration");
            if (f == Fault::stop) require(std::strcmp(p.a.guard.reason(), "stop") == 0, "late stop");
            log << int(mode) << ',' << scenario << ',' << injection * block << ',';
            if (p.a.last) log << p.a.last;
            log << ',' << at * block << ',' << p.a.guard.reason() << std::endl;
            const auto last = p.a.last;
            for (unsigned j = 0; j < 20; ++j) {
                ++at;
                if (j == 1) {
                    p.a.prior = p.b.prior = old;
                    p.a.available = p.b.available = true;
                }
                p.step(Fault::none, false);
                require(p.a.last == last && !p.a.guard.calibrated(), "late replay");
            }
        }
    }
    scenario = "reset";
    for (Fault f : {Fault::stop, Fault::gap, Fault::overload, Fault::nan}) {
        Pair p;
        for (at = 0; at < 4100; ++at) {
            p.step(at == event ? f : Fault::none);
            if (at > event && at < 3350) require(p.a.guard.mode() == Mode::Locked, "not latched");
            if (at == 3350) require(p.a.guard.mode() == Mode::Muted, "reset");
            if (at > 3350) require(p.a.guard.mode() == Mode::Listening && !p.a.guard.calibrated(),
                                   "failed to resume uncalibrated listening");
            if (at > event) require(p.a.last < (event + 1) * block, "replay");
        }
        require(p.a.guard.estimate().valid && p.a.duplex.status().running && p.b.duplex.status().running,
                "did not reacquire");
    }
    // A 1 kHz onset straddling the last cycle of either report must
    // leave the power protection in charge, as for an aligned onset.
    scenario = "loud";
    for (unsigned offset : {1u, 13u}) {
        Pair p;
        p.loud_at = enable + offset;
        for (at = 0; at < p.loud_at + 50; ++at) p.step();
        const auto& g = p.a.guard;
        const auto expected = (p.loud_at + (offset == 1 ? 24 : 25)) * block;
        require(g.mode() == Mode::Locked && std::strcmp(g.reason(), "amplification") == 0 &&
                g.transition() == expected && p.a.last < expected && p.b.last < expected, "lost power protection");
    }
    for (const char* test : {"self", "loud", "deferred", "uncalibrated", "unconfirmed", "no_lock"}) {
        scenario = test;
        Pair p;
        Sample quiet_start{}, last_self{};
        const char* withdrawal_reason = nullptr;
        for (at = 0; at < 4100; ++at) {
            p.step(scenario == "deferred" && at == event ? Fault::stop : Fault::none);
            if (scenario == "self" && p.a.guard.mode() == Mode::Withdraw && !quiet_start) {
                quiet_start = at * block;
                last_self = p.a.last;
                withdrawal_reason = p.a.guard.reason();
                require(std::strcmp(withdrawal_reason, p.b.guard.reason()) == 0 &&
                        (std::strcmp(withdrawal_reason, "source_lost") == 0 ||
                         std::strcmp(withdrawal_reason, "lost_lock") == 0), "withdrawal reason");
                require(p.a.guard.snapshot().missing == event * block, "self origin");
            }
        }
        auto& g = p.a.guard;
        if (scenario == "deferred") {
            require(g.mode() == Mode::Locked && std::strcmp(g.reason(), "stop") == 0 &&
                    p.a.last == event * block - 1, "deferred worker overrode stop");
        } else if (scenario == "self") {
            // Only self sound remains: output must stop at once, the stop is
            // confirmed by a quiet raw mic, and the 2 s return is a fresh re-check.
            const auto trigger = event * block;
            const auto snap = g.snapshot();
            require(g.mode() == Mode::Controlling && snap.single && snap.events == 1 && snap.grants == 1 &&
                    quiet_start && quiet_start <= trigger + 2 * audio::rate && last_self >= trigger && last_self < quiet_start, "no re-entry");
            require(g.transition() >= (event + 250 + warmup_blocks + steady_blocks) * block &&
                    g.transition() < (event + 250 + warmup_blocks + steady_blocks + 100) * block, "recheck length");
            log << "3," << scenario << ',' << trigger << ',' << last_self << ','
                << quiet_start << ',' << withdrawal_reason << '\n';
        } else if (scenario == "loud") {
            const auto trigger = enable * block;
            require(g.mode() == Mode::Locked && g.transition() > trigger &&
                    g.transition() <= trigger + 2 * audio::rate, "retreat");
            require(std::strcmp(g.reason(), "amplification") == 0 &&
                    g.transition() == trigger + 3200, g.reason());
            log << "3," << scenario << ',' << trigger << ',' << p.a.last << ','
                << g.transition() << ',' << g.reason() << std::endl;
        } else {
            require(g.mode() == (scenario == "no_lock" ? Mode::Waiting : Mode::Listening) && g.estimate().valid == (scenario != "no_lock"), "listen");
            require(g.calibrated() == (scenario == "unconfirmed" || scenario == "no_lock"), "unexpected model");
            require(!p.a.active_blocks, "replay");
        }
    }
}

// v0.3 sessions: silent arming, normal stop, 30 s recurrence (V12), continuous
// re-entry (V13), concurrent cancel, mismatch and stop while waiting.
void sessions() {
    for (bool weak : {false, true}) {
        scenario = weak ? "weak" : "late_match";
        Pair p;
        p.noise = 0;
        p.withdraw = 2000;
        p.silence_blocks = 2000;
        unsigned good = 0;
        for (at = 0; at < 5800; ++at) {
            if (at == 4000) {
                if (weak) p.amplitude = 0.011;
                else p.frequency = 100.06;
            }
            if (!weak && at == 4550) {
                p.phase += simulation::tau * 0.02 * at * block / audio::rate;
                p.frequency = 100.04;
            }
            p.step();
            if (at <= 4000) continue;
            const auto& e = p.a.guard.estimate();
            if (roomtone::qualified(e) && std::abs(e.hz - tone) <= 0.05) ++good;
            else good = 0;
            if (p.a.guard.mode() == Mode::Controlling) {
                require(good >= steady_blocks, "premature match");
                break;
            }
            require(p.a.guard.mode() == Mode::Waiting && !p.a.active_blocks, "unsafe recheck");
        }
        require(at < 5800, "stable candidate never captured");
    }
    std::ofstream log("sessions.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "case,gap_blocks,events,grants,trigger,last_nonzero,first_output_after,final_mode,transition,reason\n";
    struct Case { const char* name; unsigned gap; bool continuous, arm, cancel, mismatch, estop, blip; };
    const Case cases[] = {
        {"single_299", 3738, false, true, false, false, false, false},
        {"single_300", 3750, false, true, false, false, false, false},
        {"single_301", 3763, false, true, false, false, false, false},
        {"single_blip", 4000, false, true, false, false, false, true},
        {"continuous_short", 250, true, true, false, false, false, false},
        {"continuous_301", 3763, true, true, false, false, false, false},
        {"continuous_long", 5000, true, true, false, false, false, false},
        {"cancel", 100, true, true, true, false, false, false},
        {"mismatch", 3738, false, true, false, true, false, false},
        {"estop_wait", 3738, false, true, false, false, true, false},
        {"unarmed", 3738, false, false, false, false, false, false},
    };
    constexpr unsigned quiet_at = 2000, back = enable + 7501, stop = back + 1200, cancel_at = stop + 200;
    for (const auto& c : cases) {
        scenario = c.name;
        Pair p;
        p.withdraw = quiet_at;
        p.silence_blocks = back - quiet_at;
        p.withdraw2 = stop;
        p.silence2 = c.mismatch ? 0 : c.gap;
        p.flip = c.mismatch ? stop : 0;
        if (c.blip) p.blip = stop + 3749, p.blip_len = 3;
        const unsigned end = stop + c.gap + steady_blocks + 200;
        const bool expires = c.arm && !c.continuous && !c.blip && c.gap>=3750;
        unsigned end_frames = 0;
        Sample last_before = 0, first_after = 0;
        bool stopped = false;
        const char* reason = "none";
        for (at = 0; at < end; ++at) {
            p.a.continuous = p.b.continuous = c.continuous;
            if (at == cancel_at && c.cancel) p.a.command = p.b.command = Command::Cancel;
            p.step(at == back + 100 && c.estop ? Fault::stop : Fault::none, c.arm);
            auto& g = p.a.guard;
            auto& h = p.b.guard;
            require(g.snapshot().events == h.snapshot().events && g.snapshot().grants == h.snapshot().grants &&
                    g.snapshot().missing == h.snapshot().missing && g.snapshot().candidate == h.snapshot().candidate &&
                    g.snapshot().steady == h.snapshot().steady, "board snapshot");
            if (at == enable && c.arm) {
                require(g.mode() == Mode::Waiting && std::strcmp(g.reason(), "wait") == 0, "armed while quiet");
                require(!p.a.active_blocks && !p.b.active_blocks, "output before capture");
            }
            if (at == back + 1 && c.arm) require(g.mode() == Mode::Waiting && g.snapshot().candidate == back * block, "candidate");
            if (at == back + steady_blocks + 150 && c.arm && !c.estop) {
                require(g.mode() == Mode::Controlling && g.transition() >= (back + steady_blocks) * block &&
                    g.transition() < (back + steady_blocks + 150) * block, "first re-check");
                require(p.a.last >= (back + steady_blocks) * block, "no ramp after re-check");
            }
            if (c.estop && at == back + 101) require(g.mode() == Mode::Locked && std::strcmp(g.reason(), "stop") == 0, "estop");
            if (at >= enable && at < back && c.arm)
                require(g.mode() == Mode::Waiting && !p.a.active_blocks && !p.b.active_blocks, "60s silent wait");
            if (g.transition() == at * block) reason = g.reason();
            if (g.mode() == Mode::Withdraw && !stopped) {
                stopped = true;
                last_before = p.a.last;
                require(p.b.last == last_before && last_before < (stop + 250) * block && last_before >= stop * block,
                        "normal stop did not zero at once");
                require(g.snapshot().missing == stop * block, "first missing");
            }
            if (at == stop + 3751 && c.gap >= 3750 && !c.blip && !c.continuous && c.arm)
                require(g.mode() == Mode::Listening && std::strcmp(g.reason(), "expired") == 0, "deadline");
            if (stopped && !first_after && p.a.last > last_before) {
                for (unsigned j = 0; j < block; ++j)
                    if (p.a.out.output[j]) { first_after = at * block + j; break; }
            }
            if (stopped && at < stop + c.gap && p.a.last != last_before) require(false, "output during silence");
            if (at == cancel_at && c.cancel) require(std::strcmp(g.reason(), "cancel") == 0, "cancel lost");
            if ((expires || c.cancel) && p.a.out.draw && at >= (c.cancel ? cancel_at : stop+3751) &&
                end_frames<3) {
                const char* message = c.cancel ? "Wait cancelled" : "Single expired";
                require(p.b.out.draw && std::strstr(ui::render(p.a.out.frame).lines,message) &&
                        std::strstr(ui::render(p.b.out.frame).lines,message),"missing session outcome");
                ++end_frames;
            }
            if (c.cancel && at > cancel_at && (p.a.last != last_before || g.mode() != Mode::Listening)) require(false, "cancel");
        }
        auto& g = p.a.guard;
        const auto s = g.snapshot();
        if (expires || c.cancel) require(end_frames==3,"end frames");
        if (!c.arm) {
            const auto report = g.summary();
            require(report.events >= 2 && report.total > 0 && report.evicted && report.count == 16 &&
                    !p.a.active_blocks && !p.b.active_blocks && report.total == p.b.guard.summary().total, "listen history");
        }
        if (c.mismatch) {
            require(g.mode() == Mode::Locked && g.transition() > stop * block && !g.calibrated() &&
                    p.a.last < g.transition() && s.events == 1, g.reason());
            last_before = p.a.last;
        }
        else if (c.estop) require(g.mode() == Mode::Locked && !p.a.active_blocks && s.events == 0 && s.grants == 1, "estop");
        else if (!c.arm) require(g.mode() == Mode::Listening && p.a.last == 0 && s.events == 0 && s.grants == 0, "unarmed");
        else if (c.cancel) require(g.mode() == Mode::Listening &&
                                 s.events == 1 && s.grants == 1 && !first_after, "cancel");
        else if (c.continuous || c.gap == 3738)
            require(g.mode() == Mode::Controlling && s.events == (c.continuous ? 2u : 1u) && s.grants == 1 &&
                    first_after >= (stop + c.gap + steady_blocks) * block,
                    c.continuous ? "continuous re-entry" : "crossing re-check");
        else require(g.mode() == Mode::Listening && s.events == 1 &&
                         s.grants == 1 && !first_after, "expire");
        log << c.name << ',' << c.gap << ',' << s.events << ',' << s.grants << ','
            << (c.estop ? back + 100 : c.cancel ? cancel_at : stop) * block << ','
            << last_before << ',' << first_after << ',' << int(g.mode()) << ',' << g.transition() << ',' << reason << '\n';
    }
}

void summary_controls() {
    scenario = "summary_controls";
    for (unsigned trigger : {0u, 1u}) {
        Guard<ui::Adv> g;
        Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
        Dispatch d{};
        if (trigger) g.tick(0, s, nullptr, d);
        s.failure = audio::Reason::timeout;
        g.tick(trigger * block, s, nullptr, d);
        require(g.mode() == Mode::Locked && g.summary().drops == 1 && g.summary().faults == 1,
                "self-test first drop");
    }
    for (bool manual : {true, false}) {
        Guard<ui::Adv> g;
        Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
        s.ready = true;
        Result r{};
        Dispatch d{};
        for (at = 0; at <= 126; ++at) {
            s.key = at == 30 ? 169 : at == 31 ? 41 : at == 65 ? 195 : at == 66 ? 67 :
                    at == 80 ? 163 : at == 81 ? 35 : 0;
            s.stop = manual && at == 75;
            if (!manual && at == 75) s.failure = audio::Reason::timeout;
            else s.failure = audio::Reason::none;
            g.tick(at * block, s, &r, d);
            s.displayed = d.draw ? d.frame.revision : 0;
            r.session = d.ticket.session;
            r.first = d.ticket.first;
            r.estimate.valid = true;
            r.estimate.hz = 100;
            r.power = 0.01;
            if (at == 64) require(g.summary().total == 64*block, "missing history");
            if (at == 65) require(g.summary().total == block && g.summary().count == 1, "clear");
            require(g.mode() == (at < 75 ? Mode::Listening : Mode::Locked) && !g.snapshot().grants &&
                    d.output == audio::Block{}, "summary changed mode or output");
            if (at == 126) require(d.draw && d.frame.choice == ui::Choice::History &&
                std::strstr(ui::render(d.frame).lines, manual ? "Drop 0 Fault 0" : "Drop 1 Fault 1"), "locked history");
        }
    }
}

void permissions() {
    using namespace diagnostics;
    scenario = "permissions";
    at = 0;
    Events e;
    e.mounted = true;
    e.show = true;
    Offers jobs;
    ui::Text text;
    auto run = [&] {
        roomtone_diagnostics(at++ * block, {}, e, jobs);
        e.record = Record::None;
        e.reboot = false;
        e.sd = e.display = {};
    };
    run();
    require(!jobs.recording && !jobs.sd.id, "default recording");
    require(roomtone_screen(jobs.display, text) &&
            std::string(text.lines) == "90-110 Hz\nunknown\nBattery unknown", "missing values");
    const auto old_screen = jobs.display;
    e.show = false;
    run();
    require(!roomtone_screen(old_screen, text), "screen off");
    e.display = {old_screen.id, false};
    for (int battery : {0, 100, 101}) {
        e.show = true;
        e.battery = battery;
        run();
        const auto value = battery > 100 ? "unknown" : std::to_string(battery) + "%";
        require(roomtone_screen(jobs.display, text) &&
                std::string(text.lines) == "90-110 Hz\nunknown\nBattery " + value, "battery");
        e.display = {jobs.display.id, true};
        e.show = false;
        run();
    }
    for (int revoke : {0, 1, 2}) {
        e.record = Record::Start;
        run();
        auto stale = jobs.sd;
        require(stale.id && jobs.recording, "manual start");
        e.reboot = revoke == 1;
        e.removed = revoke == 2;
        e.record = revoke ? Record::Start : Record::Stop;
        run();
        e.removed = false;
        require(!jobs.recording && !jobs.sd.id && !roomtone_summary(stale, text), "revoke");
        at += 125;
        run();
        require(!jobs.recording && !jobs.sd.id, "automatic resume");
        e.record = Record::Start;
        run();
        require(jobs.recording && !jobs.sd.id, "overlapping writes");
        e.sd = {stale.id, false};
        run();
        at += 125;
        run();
        auto fresh = jobs.sd;
        e.sd = {stale.id, false};
        run();
        require(jobs.recording && !roomtone_summary(stale, text) && roomtone_summary(fresh, text) &&
                std::string(text.lines) == "1,0,0\n", "late completion or relative time");
        e.sd = {fresh.id, true};
        e.record = Record::Stop;
        run();
    }
}

void diagnostic_faults() {
    using namespace diagnostics;
    constexpr unsigned start = event - 375;
    std::ofstream log("diagnostics.csv");
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "case,block,mode,recording,sd_drops,display_drops,written,last_nonzero\n";
    for (const char* name : {"absent", "full", "slow", "removed", "screen"}) {
        scenario = name;
        Pair p;
        Events e;
        Offers jobs;
        ui::Text text;
        Summary first{};
        Screen stalled{};
        unsigned sd_base{}, display_base{};
        for (at = 0; at <= event + 20; ++at) {
            if (at >= start && scenario == "screen") p.b.signals.displayed = 0;
            p.step(at == event ? Fault::stop : Fault::none);
            e.reboot = !at;
            e.show = at >= start;
            e.mounted = scenario != "absent" && !(scenario == "removed" && at == start + 25);
            e.record = at == start ? Record::Start : Record::None;
            auto& g = p.b.guard;
            roomtone_diagnostics(at * block, snapshot(g.mode(), g.estimate()), e, jobs);
            e.display = e.sd = {};
            if (at < start) {
                sd_base = jobs.sd_drops;
                display_base = jobs.display_drops;
                require(!jobs.recording && !jobs.sd.id && !jobs.display.id, "unsolicited jobs");
                continue;
            }
            if (at == start) {
                first = jobs.sd;
                stalled = jobs.display;
                require(bool(first.id) == (scenario != "absent") && jobs.display.id, "initial jobs");
            }
            if (jobs.display.id && scenario != "screen") {
                require(roomtone_screen(jobs.display, text), "display");
                e.display = {jobs.display.id, true};
            }
            if (jobs.sd.id) {
                if (scenario == "screen") {
                    require(roomtone_summary(jobs.sd, text), "write");
                    if (at == event) require(std::string(text.lines) == "3,0,4\n", "locked row");
                    e.sd = {jobs.sd.id, true};
                } else {
                    require(at == start, "retry or backlog");
                    if (scenario == "full") e.sd = {jobs.sd.id, false};
                }
            }
            if (at == start + 26 && scenario == "removed") {
                require(!roomtone_summary(first, text), "remounted stale write");
                e.sd = {first.id, true};
            }
            if (at == start + 125) {
                if (scenario == "slow") require(!roomtone_summary(first, text), "expired summary");
                if (scenario == "screen") require(!roomtone_screen(stalled, text), "expired screen");
            }
            if (at < event) {
                require(g.mode() == Mode::Controlling && p.b.last == (at + 1) * block - 1 &&
                        p.b.bus.written == at, "diagnostics interrupted audio");
            } else {
                require(g.mode() == Mode::Locked && g.transition() == event * block &&
                        p.b.last == event * block - 1 && p.b.bus.written == event - 1 &&
                        std::strcmp(g.reason(), "stop") == 0, "diagnostics delayed stop");
                require(jobs.recording == (scenario == "slow" || scenario == "screen"), "authorization");
                require(jobs.sd_drops - sd_base == (scenario == "slow" ? 4u : scenario == "screen" ? 0u : 1u)
                        && jobs.display_drops - display_base == (scenario == "screen" ? 4u : 0u), "drop count");
            }
            log << name << ',' << at << ',' << int(g.mode()) << ',' << jobs.recording << ','
                << jobs.sd_drops - sd_base << ',' << jobs.display_drops - display_base << ','
                << p.b.bus.written << ',' << p.b.last << '\n';
        }
        e.reboot = true;
        e.sd = {first.id, false};
        e.display = {stalled.id, false};
        roomtone_diagnostics(at * block, {}, e, jobs);
    }
}

void stress() {
    using namespace diagnostics;
    scenario = "stress";
    Pair p;
    std::ofstream log("timeline.csv");
    Events e;
    Offers jobs;
    unsigned rows{}, frames{};
    log.exceptions(std::ios::failbit | std::ios::badbit);
    log << "first,mode,calibrated,locked,transition,reason,hz,amplitude,max_hz_diff,max_sample_diff\n";
    for (at = 0; at <= duration; ++at) {
        p.step();
        auto& g = p.a.guard;
        e.reboot = !at;
        e.show = e.mounted = true;
        e.battery = 73;
        e.record = at == 1 ? Record::Start : Record::None;
        roomtone_diagnostics(at * block, snapshot(p.b.guard.mode(), p.b.guard.estimate()), e, jobs);
        e.display = e.sd = {};
        ui::Text text;
        if (jobs.display.id) {
            require(roomtone_screen(jobs.display, text), "render");
            if (at > event) require(jobs.display.bands[5] == 9 &&
                std::string(text.lines).find("Battery 73%") != std::string::npos, "spectrum");
            e.display = {jobs.display.id, true};
            ++frames;
        }
        if (jobs.sd.id) {
            const auto expected = std::to_string(rows) + "," + (g.estimate().valid ? "1000" : "0") +
                "," + std::to_string(int(g.mode())) + "\n";
            require(roomtone_summary(jobs.sd, text) && text.lines == expected, "summary fields");
            e.sd = {jobs.sd.id, true};
            ++rows;
        }
        if (at >= enable) require(g.mode() == Mode::Controlling, g.reason());
        if (at > event) require(std::abs(p.a.out.ticket.applied) > 0.1, "empty replay");
        log << at * block << ',' << int(g.mode()) << ',' << g.calibrated() << ',' << g.estimate().valid
            << ',' << g.transition() << ',' << g.reason() << ',' << g.estimate().hz << ','
            << std::abs(p.a.out.ticket.applied) << ',' << p.max_hz << ',' << p.max_output << '\n';
    }
    require(p.a.bus.written == duration && p.b.bus.written == duration, "drop");
    require(rows == 1800 && frames == 1800, "diagnostic cadence");
    require(p.a.probe_blocks == probes && p.a.active_blocks == duration - enable + 1, "duration");
    require(!p.a.prior.fault && !p.b.prior.fault, "last result");
    require(p.compared_hz && p.compared_samples == (duration + 1) * block, "missing pair comparisons");
    std::cout << "evidence dual " << p.a.bus.written << ' ' << p.b.bus.written
              << ' ' << p.compared_samples << std::endl;
    std::cout << "V8 blocks/board=" << duration << " samples=" << duration * block
              << " max_hz_diff=" << p.max_hz << " max_sample_diff=" << p.max_output << std::endl;
}
} // namespace

int main() {
    try {
        candidate_history();
        action_feedback();
        cold_competition();
        changing_conditions();
        noisy_return();
        boundary_evidence();
        interrupted_return();
        shifted_return();
        different_capture();
        withdrawal_phases();
        competing_tones(tone);
        competing_tones(93);
        moving_tone();
        changed_reference();
        contaminated_probes();
        rejected_probes();
        probe_withdrawal();
        frequency_cases();
        faults();
        test_trends();
        summary_controls();
        std::cout << "V15 trends=" << sizeof(ui::Trends) << " frame=" << sizeof(ui::Frame) << std::endl;
        sessions();
        permissions();
        diagnostic_faults();
        stress();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
