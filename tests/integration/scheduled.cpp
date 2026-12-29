// Host owners only. Use the firmware scheduler's queues, deadline checks,
// protection and worker. The only TX observer is the in-memory bus.
#if (ROOMTONE_cardputer_adv + ROOMTONE_a166 != 1) || (ROOMTONE_LAUNCHER + ROOMTONE_STANDALONE != 1) || \
    (ROOMTONE_a166 && ROOMTONE_LAUNCHER)
#error "Select exactly one supported board and delivery mode"
#endif
#include <algorithm>
#include "rig.h"
#include "../../firmware/main/startup.h"
#include "../../firmware/main/local_proof.h"
#include "../../firmware/runtime/scheduler.h"
#include "../../firmware/web/owner.h"
#if ROOMTONE_cardputer_adv
#include "disk.h"
#endif
#if ROOMTONE_LAUNCHER
#include "../../firmware/main/launcher.h"
#else
#include "../update/loop.h"
#endif
namespace web { Port port; }
namespace {
#if ROOMTONE_cardputer_adv
using Fixture=Rig<ui::Adv,cardputer_adv::Board>;
#else
using Fixture=Rig<ui::Atom,atoms3r::Board>;
#endif
constexpr char origin[]="https://fixture";
#if ROOMTONE_LAUNCHER
constexpr web::Model model{"ADV","test",true};
#else
const web::Model model{trial::prefix,trial::current.c_str(),false,trial::target.c_str()};
#endif

struct System : Fixture {
    using Panel = std::conditional_t<atom,ui::Atom,ui::Adv>;
    Protection<Panel> protection;
    local::Proof proof;
    AudioStart owner;
    unsigned opens{}, resets{};
    bool authorize_open=true, path=true, fail_boot{}, held{}, display_ok=true;
    sched::Request stale{};
    StartEvidence evidence() const { return {guard.snapshot().session,authorize_open,true}; }
    cardputer_adv::Fifo fifo() const { return cardputer_adv::Fifo::Empty; }
    auto backend() {
        return [this](auto a,const audio::Permit& p,const audio::Block& data,auto& snap){
            if(a==audio::Action::start) {
                require(guard.mode()==Mode::Muted && p.session==guard.snapshot().session &&
                        !p.active && data==audio::Block{},"unsafe open");
                ++opens;
            }
            resets+=a==audio::Action::reset;
            return audio::run_output(output_port,a,p,data,snap);
        };
    }
    void protect_audio_tick(Sample n,const Signals& s,const Result* r,Dispatch& d) {
        protect_audio(protection,guard,web::port,
#if ROOMTONE_LAUNCHER
                      life,
#endif
                      owner,evidence(),[&]{return epoch();},[&]{output_port.revoke();},n,s,r,d);
    }
    unsigned tasks{}, slots{}, receipts{};
    std::mt19937 noise{6200};
    double frequency=tone, noise_level=.0002, scale=1;
    bool missing{}, gap{}, joined{}, faint{};
    // The quiet test starts quantization after the probe and its tail.
    static constexpr unsigned fade_at=66*audio::rate;
    bool quiet_pcm{}, fade{};
    double phase=.7, residue{};
    web::Service site{web::port,model,{
        [](web::Str,web::Str){return true;}, [](){},
        [](void* p,unsigned n){static unsigned serial;std::memset(p,++serial,n);return true;}}};
    std::string token;
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle life;
#endif
#if ROOMTONE_cardputer_adv
    diagnostics::Owner diag;
    Disk disk;
    diagnostics::Consumers<Disk> io{diag,disk};
    bool stalled{};
#endif
    sched::Scheduler<System> scheduler{*this};
    Sample now() const { return sink.now(); }
    Sample epoch() const { return output_port.epoch(); }
    void* allocate(size_t n) { ++slots; return ::operator new(n); }
    void erase_free(void* p,size_t n) {
        require(!tasks && slots,"free before join");
        std::memset(p,0,n);
        ::operator delete(p);
        --slots;
    }
    bool spawn(unsigned i,unsigned) { require(tasks==i,"spawn order"); ++tasks; return true; }
    void join(unsigned i) { require(joined && tasks==i+1,"join order"); --tasks; }
    bool boot(bool resources) {
        proof.start();
        const bool muted=muted_boot(signals.config.board,guard,
            [&](auto n,const auto& s,const Result* r,auto& d){protect_audio_tick(n,s,r,d);});
        guard.~Guard();
        new (&guard) Guard<Panel>{};
        return muted && !fail_boot && resources && tasks==2 && slots==2 && !web::port.enabled &&
            !guard.snapshot().grants && !guard.calibrated() && !sink.written &&
            output_port.status().digital_clear;
    }
    void revoke() {
        output_port.revoke();
        site.close();
#if ROOMTONE_cardputer_adv
        diag.revoke();
#endif
        joined=true;
    }
    void clear() {
        require(output_port.reset() && output_port.status().digital_clear,"DMA");
#if ROOMTONE_cardputer_adv
        auto before=disk.writes;
        diag.tick(at*block,{},{});
        io.sd();
        require(disk.files.at(1)=="sentinel" && before==disk.writes,"late write");
#endif
    }
    void stop() {
        scheduler.stop();
        require(!scheduler.active() && !tasks && !slots && !web::port.enabled &&
                !web::port.pending() && sink.applied==audio::Block{},"shutdown");
    }
    void connect() {
        require(site.configure("fixture","simulated") && site.online(origin,true,200000),"station");
        pair();
    }
    void pair() {
        const auto pin=site.pair(at*block);
        require(pin,"pairing");
        ui::Frame frame{};
        frame.lit=true;
        auto text=ui::render(frame);
        web::show_pin(frame,text,unsigned(std::stoul(pin))+1);
        auto label=std::strstr(text.lines,"Pair ");
        require(label && ui::raster(text.lines,atom?128:240,atom?128:135,
                [](auto,auto,auto){return true;}),"PIN display");
        web::Response reply{};
        site.handle({"POST","/pair",origin,"","",label+5,true},at*block,reply);
        require(reply.code==200,"pair");
        token=reply.body;
    }
    unsigned rejections{};
    void reject_old(const std::string& old) {
        require(!old.empty(),"missing prior session");
        web::Response reply{};
        site.handle({"GET","/state","",old,"","",true},at*block,reply);
        require(reply.code==403,"old read token");
        site.handle({"POST","/command",origin,old,"1","continuous",true},at*block,reply);
        require(reply.code==403 && !web::port.pending(),"old command token");
        ++rejections;
    }
    void disconnect() {
        web::port.shutdown();
        web::Response reply{};
        site.handle({"GET","/state","",token,"","",true},at*block,reply);
        require(reply.code==403 && !web::port.pending(),"old authorization");
        site.close();
    }
    void protect(Sample n,Signals s,const Result* r,Dispatch& d) {
        require(n==at*block,"clock");
        proof.apply(s,n,keys,panel,screen,false);
        protect_audio_tick(n,s,r,d);
        proof.publish(d,keys,screen);
        if(close_station(s,d)) web::port.shutdown();
#if ROOMTONE_cardputer_adv
        diagnostics::Peripherals p{};
        p.mounted=true;
        p.mount=disk.mounted;
        p.reboot=!at;
        if(at==100 || at==event-1) p.record=diagnostics::Record::Start;
        if(d.ticket.mode==Mode::Locked || d.maintenance) p.record=diagnostics::Record::Stop;
        auto counters=diag.tick(n,diagnostics::snapshot(guard.mode(),guard.estimate()),p);
        // Stall the first outstanding write after one successful write.
        if(at<200 || at>400) io.sd();
        if(at==400) stalled=!counters.recording && disk.writes==1;
#endif
    }
    void compute(const Ticket& t,Result& r,const sched::Request* job) {
        Input in{};
        if(t.session!=guard.snapshot().session) {
            stale=*job;
            require(!owner.capture(backend(),t,job->permit,job->output,epoch(),in),"stale capture");
            r=worker.process(t,in);
            return;
        }
        sink.skip=gap;
        for(unsigned i=0;i<block;++i) {
            const auto n=t.first+i;
            const auto analytic=t.applied*simulation::oscillator(t.hz,n);
            const double carrier=std::cos(simulation::tau*frequency*n/audio::rate+phase);
            const double x=(faint?.005:.12)*scale*carrier
                +(double(noise())/4294967296.0-.5)*(faint?0.:noise_level);
            const double echo=plant.sample({job->output[i],analytic.imag()});
            double mic=(missing?0:x)+echo;
            if (fade && n>=fade_at) {
                const double f=std::min(1.,double(n-fade_at)/audio::rate);
                mic=(1-f)*mic+f*(.002*echo+residue*carrier);
            }
            if (quiet_pcm && at>=verified) mic=std::round(mic*32768)/32768;
            sink.input[i]=float(mic);
        }
        const auto writes=sink.written;
        const bool ok=owner.capture(backend(),t,job->permit,job->output,epoch(),in);
        require(ok==!gap && sink.written==writes+unsigned(ok),"TX count");
        require(sink.applied==(ok?job->output:audio::Block{}),"TX permit");
        r=worker.process(t,in);
    }
    void dispatch(Fault f,bool gestures,unsigned key,bool pressed) {
        gap=f==Fault::gap;
        const auto round=proof.begin_poll();
        queue(gap?Fault::none:f,gestures,key,pressed);
        if constexpr(atom) proof.button(round,signals.high);
        else require(proof.matrix(round,held ? +[]{return false;} : +[]{return true;},*this,panel),"matrix");
        proof.path(signals,path ? +[](unsigned current){return current;} : nullptr);
        preflight(signals,guard,evidence());
        require(scheduler.tick(signals,out),"missing tick");
        if(display_ok) display(true);
    }
    void service() {
        service_audio(
#if ROOMTONE_LAUNCHER
            life,
#else
            web::port,
#endif
            owner,backend(),[&]{return epoch();});
    }
    void step(Fault f=Fault::none,bool gestures=true,unsigned key=0,bool pressed=false) {
        dispatch(f,gestures,key,pressed);
        service();
        if(out.draw && out.frame.lit && display_ok) ++receipts;
        const bool queued=scheduler.process();
        if(!queued) {
            require(out.ticket.mode==Mode::Locked || out.ticket.mode==Mode::Muted,"lost job");
#if !ROOMTONE_LAUNCHER
            if(out.maintenance) {
                trial::retire(worker,[&](auto action,auto& snap) {
                    return audio::run_muted(output_port,action,snap);
                });
            }
#endif
            require(output_port.status().digital_clear ||
                    (out.ticket.mode==Mode::Muted && output_port.status().running),"pending DMA");
        }
        if(sink.applied!=audio::Block{}) {
            require(ui::active(guard.mode()),"unarmed TX");
            for(unsigned i=0;i<block;++i) if(sink.applied[i]) last=at*block+i;
        }
    }
};

// Only the last 8 ms before expiry change. The trigger is normally
// discarded by the tracker reset, but still belongs to the evidence.
void recurrence_boundary() {
    constexpr unsigned end=event+recurrence/block;
    for(double prior : {tone,103.,106.,120.,200.}) {
        scenario="deadline "+std::to_string(prior);
        at=0;
        System s;
        require(s.scheduler.start(),"boot");
        bool expired=false;
        unsigned first=0;
        for(;at<end+1000;++at) {
            s.missing=at>=event && at<end-1;
            s.frequency=at==end-1?prior:tone;
            s.step();
            const auto state=s.guard.snapshot();
            const bool tx=s.sink.applied!=audio::Block{};
            if(at==event-1) require(tx && state.single && state.events==1,"first run");
            if(at==event+250)
                require(state.mode==Mode::Recur && state.missing==event*block &&
                        state.deadline==end*block,"incorrect recurrence window");
            if(at<event+250) continue;
            if(at==end && prior==tone) require(state.candidate==(end-1)*block,"late trigger");
            if(tx && !first) first=at;
            if(std::string_view(state.reason)=="expired") expired=true;
            if(at==end+1 && prior!=tone) require(expired,"unrelated trigger still waiting");
            if(prior!=tone)
                require(!tx && !s.out.ticket.enable && state.mode!=Mode::Controlling,
                        "post-deadline signal inherited a single grant");
        }
        const auto final=s.guard.snapshot();
        require(final.events==1 && final.grants==1,"new event or grant");
        if(prior==tone)
            require(!expired && final.single && final.mode==Mode::Controlling &&
                    first>=end-1+warmup_blocks+steady_blocks,"lost clean recurrence or early output");
        else
            require(expired && !final.single && !final.candidate && !final.deadline &&
                    final.mode==Mode::Listening,"old grant retained");
        s.stop();
    }
}

// Exercise local calibration, arming and the same scheduler used by
// each image. A confirmed peak alone must never cause control.
void operating_band() {
    struct Trial {
        double calibrated, heard;
        unsigned silence;
        bool repeat=false;
    };
    for (auto c : {Trial{90,90,250}, Trial{110,110,250},
                   Trial{93,93,3738}, Trial{93,93,3749}, Trial{93,93,3750},
                   Trial{93,93,3763,true}, Trial{100,93,0}, Trial{93,100,0}}) {
        scenario="band "+std::to_string(c.calibrated)+" to "+std::to_string(c.heard)+
                 " gap "+std::to_string(c.silence);
        at=0;
        System s;
        s.frequency=c.calibrated;
        s.continuous=c.repeat;
        require(s.scheduler.start(),"boot");
        const bool mismatch=c.calibrated!=c.heard;
        const bool expires=!c.repeat && c.silence>=recurrence/block;
        const unsigned back=event+c.silence;
        unsigned first=0;
        bool expired=false;
        for (;at<(mismatch?event:back+1100);++at) {
            if (at==80) s.connect();
            if (at==verified) s.frequency=c.heard;
            s.missing=at>=event && at<back;
            s.step();
            const auto state=s.guard.snapshot();
            const auto& reading=s.guard.estimate();
            const bool tx=s.sink.applied!=audio::Block{};
            if (at<calibration || (at>=verified && (at<enable || mismatch)))
                require(!tx && !s.out.ticket.enable && !state.grants,"early or mismatched control");
            if (at==calibration-1) {
                require(state.mode==Mode::Listening && reading.confirmed() && reading.hz==c.calibrated,
                        "no initial lock");
                const unsigned bin=unsigned((c.calibrated-90+1)/2);
                require(reading.bands[bin]==9,"peak outside display bin");
            }
            if (at==calibration) require(state.mode==Mode::Calibrating &&
                                         s.out.ticket.hz==c.calibrated,"wrong probe");
            if (at==verified+1) require(state.calibrated,"probe not verified");
            if (at==enable) {
                require(reading.confirmed() && reading.hz==c.heard,"wrong recheck");
                if (mismatch)
                    require(state.mode==Mode::Listening && std::string_view(state.reason)=="frequency",
                            "missing frequency mismatch");
                else require(state.grants==1 && state.single!=c.repeat,"no confirmation");
            }
            if (at==event-1 && mismatch) {
                web::Response reply{};
                s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
                const auto key=c.calibrated==93 ? R"("calibrationHz":93.000)" : R"("calibrationHz":100.000)";
                require(reply.code==200 && std::strstr(reply.body,key) && !std::strstr(reply.body,"previousHz"),
                        "lost comparison after denied confirmation");
            }
            if (at==event-1 && !mismatch) {
                require(tx && state.mode==Mode::Controlling && s.out.ticket.hz==c.heard,"no first run");
                web::Report live{};
                require(web::port.copy(at*block,live) && live.state.valid && live.state.hz==c.heard &&
                        live.state.external && live.history[0].valid && live.history[0].hz==c.heard,
                        "lost live reading or history");
#if ROOMTONE_cardputer_adv
                const auto row="0,"+std::to_string(unsigned(c.heard*10))+",";
                require(s.disk.files.at(3).find(row)==0,"missing ADV frequency");
#endif
            }
            if (at==event+150)
                require(state.mode==(c.repeat?Mode::Waiting:Mode::Recur) && state.missing==event*block,
                        "wrong withdrawal");
            if (at==event+150 || (c.repeat && (at==back+200 || at==back+1000))) {
                web::Report live{};
                require(web::port.copy(at*block,live) && live.state.mode==state.mode &&
                        live.state.after_quiet==(c.repeat && at<back+1000),"incorrect withdrawal history");
                if (at==back+200) require(live.state.candidate,"lost live candidate");
            }
            if (at>=event+150 && (expires || at<back+warmup_blocks+steady_blocks))
                require(!tx && !s.out.ticket.enable,"early or expired reentry");
            if (std::string_view(state.reason)=="expired") expired=true;
            if (at>=back && tx && !first) first=at;
        }
        if (mismatch || expires)
            require(!first && expired==expires && s.guard.mode()==Mode::Listening,"invalid authorization");
        else {
            require(!expired && first && s.sink.applied!=audio::Block{} &&
                    s.out.ticket.hz==c.heard && s.guard.snapshot().grants==1,"lost good return");
            s.step(c.repeat?Fault::gap:Fault::stop);
            ++at;
            s.step();
            require(s.guard.mode()==Mode::Locked && !s.guard.calibrated() && s.sink.applied==audio::Block{},
                    "failed stop");
        }
        s.stop();
        std::cout<<"evidence band "<<c.calibrated<<" "<<c.heard<<" "<<c.silence<<" "<<c.repeat<<std::endl;
    }
}

// A phone can miss the entire withdrawal between two reads. Also start
// a fresh service session in the fixture to rule out browser-side memory.
// Device link loss closes the real station. Its setup requires Listening.
void repeat_memory(bool fresh_session, bool interrupted=false) {
    scenario=interrupted ? "interrupted sampling after reconnect" :
             fresh_session ? "repeat with new service session" : "repeat after phone read gap";
    at=0;
    System s;
    s.frequency=93;
    s.continuous=true;
    require(s.scheduler.start(),"boot");
    constexpr unsigned seen=event+1500, rearm=seen+360, back=seen-350;
    const unsigned end=rearm+(interrupted?92:1500);
    bool controlled=false, withdrew=false;
    std::string panel;
    for (;at<=end;++at) {
        if (at==80 || (fresh_session && at==event+1300)) s.connect();
        if (fresh_session && at==event-8) s.disconnect();
        if (at==seen+1) {
            web::Response reply{};
            s.site.handle({"POST","/command",origin,s.token,"1","cancel",true},at*block,reply);
            require(reply.code==204,"cancel");
            s.arm_at=rearm;
        }
        s.missing=at>=event;
        // Drop one block in every 99 before the first read. Start clean
        // on the next grant, then read before its first spectrum.
        if (interrupted && at>=back)
            s.missing=at<=seen ? (at-back)%99==98 : at<=rearm;
        s.step();
        const auto state=s.guard.snapshot();
        if (at==event-100) {
            web::Response reply{};
            s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
            require(reply.code==200 && std::strstr(reply.body,R"("mode":"control")") &&
                    std::strstr(reply.body,R"("afterQuiet":false)"),"bad initial read");
        }
        if (at==event-1) controlled=state.mode==Mode::Controlling && s.sink.applied!=audio::Block{};
        if (state.mode==Mode::Withdraw) withdrew=true;
        if (s.out.draw && s.out.frame.lit) panel=ui::render(s.out.frame).lines;
        if (at>=event+150) require(!s.out.ticket.enable && s.sink.applied==audio::Block{},"unexpected repeat");
        if (at==seen+80) require(state.mode==Mode::Listening && !state.missing,"cancel failed");
        if (at!=seen && at!=end) continue;
        const bool paused=at==seen;
        require(controlled && withdrew && state.mode==Mode::Waiting && !state.single &&
                state.grants==(paused?1u:2u) && state.missing==(paused?event*block:0),"wrong wait");
        require((panel.find("Control paused")!=std::string::npos)==paused &&
                (panel.find("May auto-resume")!=std::string::npos)==paused,"wrong wait history on screen");
        web::Response reply{};
        s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
        require(reply.code==200 && std::strstr(reply.body,paused?R"("afterQuiet":true)":R"("afterQuiet":false)"),
                "wrong wait history after reconnect");
        if (interrupted)
            require(panel.find(paused?"Sampling again":"Need samples")!=std::string::npos &&
                    std::strstr(reply.body,paused?R"("reason":"retry_level")":R"("reason":"warmup")"),
                    "missing interruption or leaked into a new grant");
    }
    s.stop();
}

// Missing a level check restarts sampling even if the last spectrum
// has not completed. A full second below the trigger starts a fresh wait.
void interrupted_sampling() {
    constexpr unsigned back=event+500, cut=back+98;
    for (bool repeat : {false,true}) for (unsigned gap : {1u,warmup_blocks-1,warmup_blocks}) {
        scenario="interrupted level "+std::to_string(gap);
        at=0;
        System s;
        s.frequency=93;
        s.continuous=repeat;
        require(s.scheduler.start(),"boot");
        const auto resume=cut+gap;
        const auto enable_at=resume+warmup_blocks+steady_blocks;
        const bool retry=gap<warmup_blocks;
        unsigned frames=0;
        for (;at<=enable_at+1;++at) {
            if (at==80) s.connect();
            s.missing=(at>=event && at<back) || (at>=cut && at<resume);
            s.step();
            if (at==event-1) require(s.sink.applied!=audio::Block{},"no initial control");
            if (at<back) continue;
            require(s.out.ticket.enable==(at==enable_at) && (s.sink.applied!=audio::Block{})==(at>enable_at),
                    "interrupted recheck timing");
            if (!s.out.draw) continue;
            const auto& r=s.out.frame.status;
            if (at<=cut) require(std::string_view(r.reason)=="warmup","predicted interruption");
            if (at<=resume || at>resume+warmup_blocks) {
                require(std::string_view(r.reason)!="retry_level","outdated interruption");
                continue;
            }
            require(r.candidate && !r.valid && !r.summary.current && r.after_quiet==repeat &&
                    r.mode==(repeat?Mode::Waiting:Mode::Recur),"new run used an old lock");
            auto text=ui::render(s.out.frame);
            require(std::strstr(text.lines,retry?"Level was low":"Need samples") &&
                    std::strstr(text.lines,retry?"Sampling again":"Level only") &&
                    std::strstr(text.lines,"May auto-resume") && std::strstr(text.lines,"-- Hz"),
                    "wrong reason after interruption");
            if (!frames++) {
                web::Response reply{};
                s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
                require(reply.code==200 && std::strstr(reply.body,retry?R"("reason":"retry_level")":
                                                                       R"("reason":"warmup")"),
                        "wrong restart reason in station state");
            }
        }
        require(frames && s.guard.snapshot().grants==1,"unobserved restart or new grant");
        s.stop();
    }
}

// An amplitude projection can pass even with no usable peak. A recurrence
// also has a second frequency reference, unlike continuous waiting.
void waiting_evidence() {
    struct Case { double first, heard; bool repeat; const char *reason, *cue; bool faint=false; };
    for (auto c : {Case{93,120,false,"weak_tone","Level only"},
                   Case{93,200,true,"weak_tone","Level only"},
                   Case{93,88,true,"retry_peak","Peak was unclear"},
                   Case{93,112,false,"retry_peak","Peak was unclear"},
                   Case{93,100,true,"frequency","Cal Hz mismatch"},
                   Case{93,100,false,"cal_frequency","Cal Hz mismatch"},
                   Case{92.96,93.04,false,"event_frequency","Prior Hz differ"},
                   Case{93.04,92.96,false,"event_frequency","Prior Hz differ"},
                   Case{93,93,false,"low_level","Peak locked",true},
                   Case{93,100,true,"low_cal","Cal set Hz mismatch",true},
                   Case{92.96,93.04,false,"low_event","Not prior Hz",true},
                   Case{92.96,93.04,true,"control","Peak locked"}}) {
        scenario="waiting evidence "+std::to_string(c.heard);
        at=0;
        System s;
        s.frequency=93;
        s.continuous=c.repeat;
        require(s.scheduler.start(),"boot");
        constexpr unsigned back=event+500;
        const bool resume=std::string_view(c.reason)=="control";
        const bool locked=c.heard>=90 && c.heard<=110;
        std::string panel;
        unsigned nonzero=0;
        const unsigned blocks=c.faint?2500:1250;
        for (;at<back+blocks;++at) {
            if (at==80) s.connect();
            if (at==verified) s.frequency=c.first;
            if (at==back) { s.frequency=c.heard; s.faint=c.faint; }
            s.missing=at>=event && at<back;
            s.step();
            const bool tx=s.sink.applied!=audio::Block{};
            if (at==event-1) require(tx && s.out.ticket.hz==c.first,"missing initial carrier");
            if (at<back) continue;
            require(s.out.ticket.enable==(resume && at==back+750),"wrong restart");
            if (tx) ++nonzero;
            if (s.out.draw && s.out.frame.lit) panel=ui::render(s.out.frame).lines;
        }
        require(nonzero==(resume?499u:0u) && s.guard.snapshot().grants==1,"output or grant changed");
        web::Report report{};
        require(web::port.copy((at-1)*block,report),"missing state");
        const auto& r=report.state;
        require(r.mode==(resume?Mode::Controlling:c.repeat?Mode::Waiting:Mode::Recur) &&
                r.candidate && r.valid==locked && r.after_quiet==(c.repeat && !resume) &&
                r.remaining==(c.repeat?0u:c.faint?7u:17u),"wrong waiting evidence");
        require(panel.find(c.cue)!=std::string::npos && (panel.find("-- Hz")==std::string::npos)==locked,
                "wrong explanation on panel");
        if (!c.repeat) require(panel.find(c.faint?"Recur 7s once":"Recur 17s once")==0 &&
                               panel.find("May auto-resume")!=std::string::npos,"lost countdown or restart cue");
        if (c.faint) require(!s.guard.snapshot().candidate && panel.find("Below trigger")!=std::string::npos,
                             "locked peak confused with an amplitude trigger");
        require(std::string_view(r.reason)==c.reason,"wrong published reason");
        web::Response reply{};
        s.site.handle({"GET","/state","",s.token,"","",true},(at-1)*block,reply);
        require(reply.code==200 && std::string_view(reply.body).find(
                std::string("\"reason\":\"")+c.reason+"\"")!=std::string_view::npos,"wrong phone reason");
        const bool prior=std::string_view(c.reason)=="event_frequency" || std::string_view(c.reason)=="low_event";
        if (prior) {
            const auto number=c.first==92.96 ? R"("previousHz":92.960)" : R"("previousHz":93.040)";
            require(std::strstr(reply.body,number) && !std::strstr(reply.body,"calibrationHz") &&
                    panel.find(c.first==92.96?"Prior 92.96 Hz":"Prior 93.04 Hz")!=std::string::npos,
                    "wrong prior reference");
            // Pair after the prior carrier has left the 16-point ring.
            // No intervening draw. Pairing clears action hints, not this comparison.
            require(r.summary.count==16,"history not filled");
            for (const auto& point : report.history)
                require(!point.valid || std::abs(point.hz-c.first)>.0005,"prior carrier still in history");
            s.pair();
            s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
            require(reply.code==200 && std::strstr(reply.body,number) &&
                    !std::strstr(reply.body,"calibrationHz") && !std::strstr(reply.body,"outcome") &&
                    s.guard.snapshot().grants==1,"previous frequency missing after late pairing");
        } else if (c.heard==100) {
            require(std::strstr(reply.body,R"("calibrationHz":93.000)") && !std::strstr(reply.body,"previousHz") &&
                    panel.find("Cal 93.00 Hz")!=std::string::npos,"wrong calibration reference");
        } else require(!std::strstr(reply.body,"previousHz") && !std::strstr(reply.body,"calibrationHz"),
                       "comparison on unrelated report");
        if (c.heard==100 && !c.faint) {
            // Align a short break and a 93 Hz return with the next LCD
            // refresh. The tracker is still reporting the previous 100 Hz.
            constexpr auto draw=back+1288;
            for (; at<=draw; ++at) {
                s.missing=at==draw-2;
                if (at==draw-1) s.frequency=93;
                s.step();
                require(!s.out.ticket.enable && s.sink.applied==audio::Block{},"early enable");
            }
            const auto& fresh=s.out.frame.status;
            require(s.out.draw && s.guard.snapshot().candidate==(draw-1)*block &&
                    s.guard.estimate().confirmed() && s.guard.estimate().hz==100,"missed stale peak fixture");
            require(!fresh.valid && fresh.candidate && !fresh.summary.current &&
                    !fresh.hz && !fresh.reference_hz && !fresh.prominence_db && !fresh.confidence &&
                    std::strstr(ui::render(s.out.frame).lines,"Sampling again"),"old lock on new candidate");
            require(web::port.copy(draw*block,report) && !report.state.valid && !report.state.hz &&
                    !report.state.reference_hz && report.state.summary.total==s.guard.summary().total &&
                    std::string_view(report.state.reason)=="retry_level","old lock in published state");
        }
        if (c.heard==88 || c.heard==112) {
            // A new projection must not inherit a rejection from the old one.
            for (unsigned i=0; i<375; ++i,++at) {
                s.frequency=93;
                s.missing=i<130;
                s.step();
                if (i>=130 && s.out.draw)
                    require(!std::strstr(s.out.frame.status.reason,"retry_"),"stale rejection");
                require(s.sink.applied==audio::Block{},"early return after retry");
            }
        }
        s.stop();
    }
    // Align expiry with a draw. All have long-window candidates.
    // Even with a level trigger, a noisy prefix can only finish its
    // spectrum silently. A clean one can still pass the recheck.
    constexpr unsigned end=6741, start=end-recurrence/block;
    // The first block after a gap can also be the LAST block of
    // waiting. Revocation must not make the previous 100 Hz current.
    for (bool cancel : {false,true}) {
        scenario=cancel?"cancel on retrigger":"expire on retrigger"; at=0;
        System s; s.frequency=93;
        require(s.scheduler.start(),"boot");
        for (;at<=end;++at) {
            if (at==80) s.connect();
            if (at==end-1288) s.frequency=100;
            if (at==end-1) s.frequency=cancel?93:101;
            if (cancel && at==end) web::port.revoke(false);
            s.missing=(at>=start && at<end-1288) || at==end-2;
            s.step();
            if (at==start-1) require(s.sink.applied!=audio::Block{},"missing control");
            if (at>=start+250) require(!s.out.ticket.enable && s.sink.applied==audio::Block{},"restarted");
        }
        const auto& frame=s.out.frame;
        require(s.out.draw && s.guard.estimate().confirmed() && s.guard.estimate().hz==100 &&
                s.guard.mode()==Mode::Listening && frame.feedback==(cancel?ui::Feedback::Cancelled:ui::Feedback::Expired),
                "missed exit on old lock");
        require(!frame.status.valid && !frame.status.candidate && !frame.status.summary.current &&
                std::strstr(ui::render(frame).lines,"-- Hz"),"old lock on exit");
        web::Report report{};
        require(web::port.copy(end*block,report) && report.at==end*block && !report.state.valid &&
                !report.state.hz && !report.state.candidate && !report.state.summary.current &&
                report.state.summary.total==s.guard.summary().total &&
                std::string_view(report.state.reason)==(cancel?"cancel":"expired"),"wrong published exit");
        s.stop();
    }
    // Mild alternating amplitude leaves the prefix intact but can
    // keep the peak unresolved through the last permitted block.
    struct Return { unsigned early; bool faint, noisy; double alternating=0; bool rebuild=false; };
    for (auto c : {Return{200,false,false},Return{200,true,false},
                   Return{500,false,false},Return{500,false,true},
                   Return{700,false,false,.00065,true},Return{750,false,false},Return{750,false,false,.0015},
                   Return{751,false,false,.005},Return{800,false,false,.005}}) {
        const bool matched=!c.faint && !c.noisy;
        const bool late=c.early>=751 || c.rebuild, last=c.early==750;
        const bool eligible=matched && !late;
        scenario="screen at expiry"; at=0;
        System s; s.frequency=93;
        require(s.scheduler.start(),"boot");
        for (;at<=end+63;++at) {
            if (at==80) s.connect();
            if (at==end-c.early) {
                s.faint=c.faint;
                if (c.noisy) s.noise_level=.12*std::sqrt(.6);
                if (last || c.alternating) s.noise_level=0;
            }
            if (at>=end-c.early && c.alternating) {
                const int b=int(at)-int(end-c.early)-1; // tracker starts after the trigger
                s.scale=1+(at%2?c.alternating:-c.alternating);
                // A small periodic background and a step after five
                // seconds revoke a previously confirmed single peak.
                if (c.rebuild) s.scale=1+((b%2?-c.alternating:c.alternating)+
                    .0006*std::cos(simulation::tau*10*b/125)+(b>=625?.000625:0));
            }
            s.missing=at>=start && at<end-c.early;
            s.step();
            if (at==start-1) require(s.sink.applied!=audio::Block{},"missing control");
            if (at>=start+250 && (!last || at<=end))
                require(!s.out.ticket.enable && s.sink.applied==audio::Block{},"early restart");
            if (c.rebuild && at==end-c.early+626)
                require(s.guard.estimate().confirmed(),"missing initial lock");
            if (at==end+1) {
                require(s.out.ticket.enable==last,"lost final restart or enabled too late");
                if (late && !c.rebuild) require(s.guard.mode()==Mode::Listening,"late check survived");
            }
            if (at!=end) continue;
            web::Report report{};
            require(s.out.draw && web::port.copy(at*block,report) && report.at==at*block,"expiry not drawn");
            const auto& r=report.state;
            require(r.mode==Mode::Recur && !r.remaining && r.candidate && r.valid==(last && !c.alternating) &&
                    bool(s.guard.snapshot().candidate)==!c.faint,"wrong expiry fixture");
            require(std::string_view(r.reason)==(c.faint?"low_check":c.alternating?"peak_check":"recheck") &&
                    bool(std::strstr(ui::render(s.out.frame).lines,"Below trigger"))==c.faint,
                    "wrong deadline eligibility");
            require(std::strstr(ui::render(s.out.frame).lines,eligible?"May auto-resume":"No auto-resume"),
                    "misleading recurrence hint");
            web::Response reply{};
            s.site.handle({"GET","/state","",s.token,"","",true},at*block,reply);
            const char* check=late?R"("deadlineCheck":"late")":eligible?R"("deadlineCheck":"checking")":
                                   R"("deadlineCheck":"unmatched")";
            require(reply.code==200 && std::strstr(reply.body,check),"missing deadline evidence");
        }
        require(s.guard.mode()==(last?Mode::Controlling:c.faint||late?Mode::Listening:Mode::Recur),
                "wrong expiry decision");
        s.stop();
    }
}

// Distinguish the time to detect a change from the time to mute
// once detected. Exercise both directions near a report boundary.
void changed_carrier() {
    for (double hz : {93.,100.}) {
        scenario="active jump "+std::to_string(hz);
        at=0;
        System s;
        s.frequency=hz;
        require(s.scheduler.start(),"boot");
        constexpr unsigned change=event+12;
        unsigned locked=0;
        for (;at<change+1250;++at) {
            if (at==change) {
                require(s.guard.mode()==Mode::Controlling && s.sink.applied!=audio::Block{} &&
                        s.out.ticket.hz==hz,"no active carrier");
                s.frequency=hz==93?100:93;
            }
            s.step();
            if (at<change) continue;
            if (!locked && s.guard.mode()==Mode::Locked) locked=at;
            if (locked)
                require(s.guard.mode()==Mode::Locked && !s.guard.calibrated() && !s.out.ticket.enable &&
                        s.sink.applied==audio::Block{},"jump was not latched silent");
        }
        require(locked && locked-change<=15,"missed operating-band jump");
        s.stop();
    }
}

// Compare semantic fields and every TX sample against the ADV run. This
// temporary stream never leaves the local build directory.
const char* const variant=model.launcher?"launcher":System::atom?"atom":"adv";
struct Trace {
    std::fstream file;
    const bool record;
    unsigned frames{}, frequencies{};
    Trace(const char* path,bool write):record(write) {
        file.exceptions(std::ios::badbit|std::ios::failbit);
        file.open(path,std::ios::binary|(write?std::ios::out:std::ios::in));
    }
    template<class T> void check(const T& value,const char* field,unsigned* count=nullptr) {
        if(record) file.write(reinterpret_cast<const char*>(&value),sizeof value);
        else {
            T ref{};
            file.read(reinterpret_cast<char*>(&ref),sizeof ref);
            require(value==ref,field);
        }
        if(count) ++*count;
    }
    void compare(System& s) {
        require(at==frames,"nonconsecutive comparison");
        const auto status=s.guard.snapshot();
        check(status.mode,"mode");
        check(status.grants,"grants");
        check(status.single,"mode selection");
        check(status.calibrated,"calibration");
        check(status.transition,"transition");
        check(s.out.ticket.enable,"authorization");
        check(s.guard.estimate().valid,"lock");
        if(s.guard.estimate().valid) check(s.guard.estimate().hz,"frequency",&frequencies);
        const std::string why=s.guard.reason();
        check(why.size(),"reason length");
        for(char c:why) check(c,"reason");
        check(s.sink.applied,"TX sample",&frames);
    }
};
void startup_failures() {
    scenario="failed boot";
    at=0;
    {
        System s;
        s.fail_boot=true;
        require(!s.scheduler.start() && !s.scheduler.active() && !s.tasks && !s.slots &&
                !s.opens && !s.sink.written && s.output_port.status().digital_clear,"boot cleanup");
    }
    scenario="withheld authorization, missing path, failed open";
    System s;
    require(s.scheduler.start(),"boot");
    s.sink.fail_open=true;
    bool visible=false;
    for(;at<180;++at) {
        s.display_ok=at>=10;
        s.authorize_open=at<10 || at>=80;
        s.path=at<80 || at>=100;
        s.step();
        if(at<100) require(!s.opens && s.guard.mode()==Mode::Muted,"open without proof");
        if (s.guard.mode()==Mode::Locked && s.out.draw && s.out.frame.lit) {
            const auto text=ui::render(s.out.frame);
            visible=std::strstr(text.lines,"transport") && std::strstr(text.lines,"Audio link fault") &&
                    std::strstr(text.lines,"Verify speaker mute");
        }
        require(!s.sink.written && s.sink.applied==audio::Block{} &&
                s.output_port.status().digital_clear && !s.guard.calibrated() &&
                !s.guard.snapshot().grants,"failed open leaked");
    }
    require(s.opens==1 && s.resets && s.guard.mode()==Mode::Locked,"startup fault ignored");
    require(visible,"open failure needs link and mute checks");
    require(s.guard.reason()==std::string("transport") && s.guard.summary().faults==1 &&
            !s.guard.summary().drops,"failed open has no capture block");
    s.stop();
}

// High and low calibration gains share the same reason. The station
// closes on lockout, so the local screen must explain both cases.
void calibration_limits() {
    for (double gain : {.1,.3,1.,3.95,4.25}) {
        scenario="calibration gain "+std::to_string(gain);
        at=0;
        System s;
        s.frequency=93;
        s.plant.transfer=std::polar(gain,.8);
        require(s.scheduler.start(),"boot");
        const bool rejected=gain==.1 || gain==4.25;
        bool seen=false;
        for (;at<enable;++at) {
            if (at==80) s.connect();
            s.step();
            const auto state=s.guard.snapshot();
            if (!rejected) {
                require(state.mode!=Mode::Locked,"valid path blocked");
                if (state.calibrated) { seen=true; break; }
                continue;
            }
            require(!state.calibrated && !state.grants,"unexpected permission");
            if (state.mode!=Mode::Locked) {
                require(!seen,"automatic recovery");
                continue;
            }
            require(std::string_view(state.reason)=="weak_path" && !s.out.ticket.enable &&
                    s.sink.applied==audio::Block{} && s.output_port.status().digital_clear,
                    "bad gain did not revoke output");
            if (!s.out.draw) continue;
            const auto text=ui::render(s.out.frame);
            require(std::strstr(text.lines,"weak_path") && std::strstr(text.lines,"out of range") &&
                    std::strstr(text.lines,"Do not raise volume"),"missing two-sided calibration advice");
            seen=true;
        }
        require(seen,"missing calibration outcome");
        if (rejected) s.reject_old(s.token);
        s.stop();
    }
}

void stop_reports() {
    // Same active synthetic signal, different reasons to revoke the live permit.
    for (std::string test : {"manual", "web", "capture", "capture+path", "capture+permission",
                             "missed", "path", "permission", "key+gain", "web+board"}) {
        scenario=test;
        at=0;
        System s;
        require(s.scheduler.start(),"boot");
        for (;at<event;++at) s.step();
        require(s.guard.mode()==Mode::Controlling && s.sink.applied!=audio::Block{},"no live block");
        const auto writes=s.sink.written;
        const bool manual=test=="manual" || test=="web";
        const bool missed=test=="missed";
        const bool capture=test=="capture" || test=="capture+path" || test=="capture+permission";
        const char* reason=test=="key+gain"?"changed":test=="web+board"?"config":
                           manual?"stop":missed?"deadline":capture?"transport":"output";
        const auto dropped=unsigned(missed || capture);
        if (test=="web" || test=="web+board") web::port.revoke(true);
        s.path=test!="path";
        s.authorize_open=test!="permission";
        if (missed) s.dispatch(Fault::none,true,0,false);
        else if (test=="key+gain") s.step(Fault::gain,true,System::atom?0:129,System::atom);
        else if (test=="web+board") s.step(Fault::board);
        else s.step(test=="manual"?Fault::stop:capture?Fault::gap:Fault::none);
        if (dropped) {
            ++at;
            s.path=test!="capture+path";
            s.authorize_open=test!="capture+permission";
            s.step();
        }
        require(s.guard.mode()==Mode::Locked && s.output_port.status().digital_clear &&
                !s.guard.calibrated() && s.guard.reason()==std::string(reason),"initial stop evidence");
        require(s.sink.applied==audio::Block{} && s.sink.written==writes,"late block");
        if (missed) require(s.stale.permit.active && s.stale.output!=audio::Block{},"missing late job");
        s.path=s.authorize_open=true;
        s.command=Command::Stop; // Repeat before the next display. Do not replace the first fault.
        for (++at;at<event+80;++at) {
            // Hold the physical Atom stop through the next draw. Waiting for
            // release must block reset without inventing a panel failure.
            s.step(Fault::none,true,0,System::atom && test=="manual");
            require(s.guard.mode()==Mode::Locked && !s.guard.calibrated() && !s.out.ticket.enable &&
                    s.sink.applied==audio::Block{} && s.sink.written==writes,"rearmed");
            if (s.out.draw) break;
        }
        const auto& status=s.out.frame.status;
        require(s.out.draw && s.out.frame.lit && status.mode==Mode::Locked && !status.valid &&
                status.reason==std::string(reason) && status.summary.faults==unsigned(!manual) &&
                status.summary.drops==dropped,"drawn stop evidence");
        require(std::strstr(ui::render(s.out.frame).lines,reason),"reason not visible");
        s.stop();
    }
}

#if ROOMTONE_cardputer_adv
void dark_exit() {
    // ADV can go dark after arming. Exercise the normal keypad, disconnect,
    // guard, sink and screen paths, including the Launcher Esc override.
    struct Case { Mode from; unsigned loss; };
    for (auto c : {Case{Mode::Calibrating,0}, Case{Mode::Controlling,0},
                   Case{Mode::Withdraw,event}, Case{Mode::Waiting,verified}, Case{Mode::Recur,event-300}}) {
        scenario="local exit in the dark";
        at=0;
        System s;
        s.continuous=c.from==Mode::Waiting;
        require(s.scheduler.start(),"boot");
        const unsigned earliest=c.from==Mode::Calibrating?calibration+150:event;
        const unsigned dark=earliest-116;
        bool off=false;
        for (;;++at) {
            if (at==80) s.connect();
            if (at==earliest-10) s.disconnect();
            s.missing=c.loss && at>=c.loss;
            if (at>=earliest && s.guard.mode()==c.from) break;
            require(at<earliest+16,"exit state never reached");
            s.step(Fault::none,true,at==dark?128+25:at==dark+1?25:0);
            if (s.out.draw) off=!s.out.frame.lit;
        }
        require(off && !web::port.enabled,"expected a dark screen without a phone");
        if (ui::active(c.from)) require(s.sink.applied!=audio::Block{},"no active block");
        const bool cancel=!model.launcher && (c.from==Mode::Waiting || c.from==Mode::Recur);
        const auto grants=s.guard.snapshot().grants;
        const unsigned keydown=at;
        for (;at<keydown+80;++at) {
            s.step(Fault::none,true,at==keydown?129:0);
            require(s.guard.mode()==(cancel?Mode::Listening:Mode::Locked) && s.sink.applied==audio::Block{} &&
                    s.guard.snapshot().grants==grants && !s.out.ticket.enable,"key must win before drawing");
            if (!s.out.draw) continue;
            const std::string text=ui::render(s.out.frame).lines;
            require(s.out.frame.lit && s.out.frame.choice==ui::Choice::Status &&
                    text.find(cancel?"Wait cancelled":"Lockout")!=std::string::npos &&
                    text.find(cancel?"Listening":"stop")!=std::string::npos &&
                    text.find(cancel?"2 Cal":"Check cause first")!=std::string::npos,"missing exit result");
            break;
        }
        require(at<keydown+80,"exit frame not drawn");
        s.stop();
    }
}
#endif

// A verified tone ramps for two seconds, then stays level or splits into
// equal sidebands. Track both the output boundary and the visible fault.
void settled_control() {
    struct Case { double hz, ramp, start; unsigned split_at; };
    for (auto p : {Case{93.,.0048,37.84,41}, Case{99.6,-.005,37.88,45}})
    for (bool split : {false,true}) {
        scenario=split?"split after ramp":"settled ramp";
        at=0;
        System s;
        s.continuous=true;
        s.frequency=p.hz;
        s.noise_level=0;
        s.quiet_pcm=true;
        s.plant.transfer=std::polar(1.,.8);
        require(s.scheduler.start(),"boot");
        bool locked=false, visible=false;
        for (;at*block<52*audio::rate;++at) {
            if (at==80) s.connect();
            const double now=double(at*block)/audio::rate;
            s.scale=1+p.ramp*std::clamp((now-p.start)/2.,0.,1.);
            if (split && now>=p.split_at)
                s.scale*=std::cos(simulation::tau*.0025*(now-p.split_at));
            s.step();
            const auto state=s.guard.snapshot();
            if (at==enable) require(state.grants==1 && !state.single,"repeat not confirmed");
            if (now<35) continue;
            const bool tx=s.sink.applied!=audio::Block{};
            require(state.grants==1,"unexpected grant");
            if (!split || now<p.split_at) {
                require(tx && state.mode==Mode::Controlling,"settled tone dropped");
                continue;
            }
            if (!locked) {
                require(now<p.split_at+1,"late split lockout");
                locked=state.mode==Mode::Locked;
            }
            if (!locked) {
                require(tx && state.mode==Mode::Controlling,"unverified split");
                continue;
            }
            require(state.mode==Mode::Locked && !state.calibrated && !tx && !s.out.ticket.enable &&
                    s.output_port.status().digital_clear && std::string_view(state.reason)=="lost_lock",
                    "split did not stay muted");
            if (s.out.draw) {
                const auto text=ui::render(s.out.frame);
                if (std::strstr(text.lines,"lost_lock") && std::strstr(text.lines,"Check hum stability"))
                    visible=true;
            }
        }
        require(!split || (locked && visible),"missing split lockout or visible reason");
        s.stop();
    }
}

// With repeat explicitly granted, a coherent residue must cause a
// lockout, not a quiet pause followed by automatic resumption.
void coherent_withdrawal(double hz, double phase, double residue) {
    for (bool fade : {false,true}) {
        scenario=fade?"coherent withdrawal":"matched quiet input";
        at=0;
        System s;
        s.continuous=true;
        s.frequency=hz;
        s.phase=phase;
        s.residue=residue;
        s.scale=.4;
        s.plant.transfer=std::polar(s.scale,.8);
        s.noise_level=0;
        s.quiet_pcm=true;
        s.fade=fade;
        require(s.scheduler.start(),"boot");
        bool locked=false, visible=false;
        for (;at*block<System::fade_at+7*audio::rate;++at) {
            if (at==80) s.connect();
            s.step();
            const auto state=s.guard.snapshot();
            const bool tx=s.sink.applied!=audio::Block{};
            if (at==enable) require(state.grants==1 && !state.single,"repeat not confirmed");
            if (at*block<System::fade_at-10*audio::rate) continue;
            if (!fade || at*block<System::fade_at) {
                require(tx && state.mode==Mode::Controlling && state.grants==1,"missing stable control");
                continue;
            }
            if (!locked) {
                require(at*block<System::fade_at+3*audio::rate,"late withdrawal");
                locked=state.mode==Mode::Locked;
            }
            if (!locked) {
                require(tx && state.mode==Mode::Controlling,"unverified withdrawal");
                continue;
            }
            require(state.mode==Mode::Locked && !state.calibrated && !tx && !s.out.ticket.enable &&
                    s.output_port.status().digital_clear && state.grants==1 &&
                    std::string_view(state.reason)=="mismatch","coherent residue rearmed");
            if (s.out.draw) {
                const auto text=ui::render(s.out.frame);
                if (std::strstr(text.lines,"mismatch") && std::strstr(text.lines,"Check hum and path"))
                    visible=true;
            }
        }
        require(!fade || (locked && visible),"missing lockout or visible reason");
        s.stop();
    }
}

void withdrawal_exit() {
    // A source returning during the raw-mic check is a mismatch even
    // when the user stops on the same tick. A quiet check is not a fault.
    for (bool repeat : {false,true}) for (std::string op : {"none","key","web stop","web cancel","quiet"}) {
        scenario=repeat ? "repeat withdrawal check" : "exit during withdrawal check";
        at=0;
        System s;
        s.continuous=repeat;
        const bool local=op=="key" || op=="quiet";
        require(s.scheduler.start(),"boot");
        for (;at<event+16 && s.guard.mode()!=Mode::Withdraw;++at) {
            if (at==80) s.connect();
            if (at==event-10 && local) s.disconnect();
            s.missing=at>=event;
            const bool dark=local && !System::atom;
            s.step(Fault::none,true,dark && at==event-116?128+25:dark && at==event-115?25:0);
        }
        require(s.guard.mode()==Mode::Withdraw && s.sink.applied==audio::Block{},"missing withdrawal");
        // The rig has one tail block. Supply the first check before the key.
        s.missing=op=="quiet";
        s.step();
        ++at;
        require(s.guard.mode()==Mode::Withdraw,"missed quiet check");
        if (op=="web stop" || op=="web cancel") web::port.revoke(op=="web stop");
        const auto when=at;
        const bool fault=op!="quiet";
        const char* cause=fault?"mismatch":"stop";
        for (;at<when+80;++at) {
            const bool key=local && at==when;
            s.step(Fault::none,true,key && !System::atom?129:0,key && System::atom);
            require(s.guard.mode()==Mode::Locked && s.guard.reason()==std::string(cause) &&
                    !s.guard.calibrated() && s.sink.applied==audio::Block{},"wrong withdrawal result");
            if (!s.out.draw) continue;
            const auto& status=s.out.frame.status;
            require(status.summary.faults==unsigned(fault) && !status.summary.drops && !status.after_quiet &&
                    std::strstr(ui::render(s.out.frame).lines,cause),"wrong visible withdrawal result");
            break;
        }
        require(at<when+80,"missing withdrawal frame");
        s.stop();
    }
}

void reboot_pending() {
    scenario="reset";
    at=0;
    System s;
    require(s.scheduler.start(),"boot");
    for(;at<event;++at) s.step();
    s.dispatch(Fault::none,true,0,false); // Leave an authorized nonzero job in the real slot.
    const auto writes=s.sink.written;
    require(s.guard.calibrated() && s.guard.mode()==Mode::Controlling &&
            s.out.output!=audio::Block{} && s.sink.applied!=audio::Block{},"no live job");
    ++at;
    s.step(Fault::reboot);
    require(s.stale.permit.active && s.stale.output!=audio::Block{} && s.sink.written==writes &&
            s.output_port.status().digital_clear && s.sink.applied==audio::Block{} &&
            !s.guard.calibrated() && s.epoch()!=s.stale.permit.epoch,"queued frame survived reboot");
    for(++at;at<3800;++at) {
        s.step();
        require(!s.guard.calibrated() && !s.out.ticket.enable && s.sink.applied==audio::Block{},
                "reused grant");
    }
    Input input{};
    require(s.opens==2 && s.guard.mode()==Mode::Listening &&
            s.stale.ticket.session!=s.guard.snapshot().session &&
            !s.owner.capture(s.backend(),s.stale.ticket,s.stale.permit,s.stale.output,s.epoch(),input) &&
            s.sink.applied==audio::Block{},"replayed old permit");
    s.stop();
}

void exercise(Trace& trace,Fault f,bool repeat) {
    scenario=f==Fault::none?(repeat?"continuous":"single"):"reset";
    System s;
    s.continuous=repeat;
    at=0;
    require(s.scheduler.start(),"boot");
    const unsigned end=repeat?duration+1:f==Fault::none?4500:3800;
    trace.frames=trace.frequencies=0;
    unsigned first_zero=0;
    Sample last_before=0;
    for(at=0;at<=end;++at) {
        if(at==80) s.connect();
        if(at==event) {
            last_before=s.last;
            require(s.guard.mode()==Mode::Controlling && last_before>=(at-1)*block && last_before<at*block,
                    "inactive before loss");
            require(s.guard.snapshot().single!=repeat,"wrong grant");
            s.disconnect();
        }
        s.missing=f==Fault::none && at>=event && at<event+250;
        s.step(at==event?f:Fault::none);
        trace.compare(s);
        // The key stops on this tick. A failed capture is reported on the next one.
        if((f==Fault::stop && at==event) || (f==Fault::gap && at==event+1)) {
            const auto expected=f==Fault::stop?"stop":"transport";
            require(s.guard.mode()==Mode::Locked && s.guard.reason()==std::string_view(expected) &&
                    s.output_port.status().digital_clear && !s.guard.calibrated(),"wrong stop cause");
        }
        if(at<calibration || (at>=verified && at<enable))
            require(s.sink.applied==audio::Block{} && !s.guard.snapshot().grants,"early output");
        if(at==enable) require(s.guard.snapshot().grants==1,"no local confirmation");
        if(at==500) require(s.guard.mode()==Mode::Listening && !s.guard.calibrated(),"boot listen");
        if(at==verified+1) require(s.guard.calibrated(),"calibration");
        if(at>=event && !first_zero && s.sink.applied==audio::Block{}) {
            first_zero=at;
            const auto delay=(at-event)*block;
            require(delay<=(f==Fault::none?32000u:1600u),"V5");
            std::cout<<"V5 "<<(f==Fault::none?"source_loss":names[int(f)])<<" trigger="<<event*block<<" last="<<s.last
                     <<" zero="<<at*block<<" delay_samples="<<delay<<" last_before="<<last_before
                     <<" variant="<<variant
                     <<" mode="<<(repeat?"repeat":"single")<<std::endl;
        }
        if(first_zero && at<event+250+warmup_blocks+steady_blocks)
            require(s.sink.applied==audio::Block{},"early rearm");
        if(f!=Fault::none && at>event && at<3350)
            require(s.guard.mode()==Mode::Locked && !s.guard.calibrated(),"fault latch");
    }
    require(first_zero && s.receipts>10,"missing evidence");
    if(f==Fault::none) {
        require(s.guard.mode()==Mode::Controlling && s.sink.written==end-1 && s.opens==1,"lost blocks");
        require(std::abs(s.out.ticket.applied)>.1,"empty tail");
    } else require(s.guard.mode()==Mode::Listening && !s.guard.calibrated() &&
                   s.last<event*block,"stale feedback after reset");
#if ROOMTONE_cardputer_adv
    require(s.stalled,"slow SD not exercised");
#endif
    require(trace.frequencies && trace.frames==end+1,"missing frequency or TX comparisons");
    s.stop();
    std::cout<<"evidence trace "<<variant<<" "<<(trace.record?"record":"compare")
             <<" "<<(repeat?"repeat":"single")<<" "<<(f==Fault::none?"source_loss":names[int(f)])
             <<" "<<trace.frames<<std::endl;
}

#if ROOMTONE_LAUNCHER
void escape_during_start() {
    // Between the muted request and the first listening block, both with
    // the serial job still pending and with the port already open.
    for (bool pending : {true,false}) for (std::string test : {"esc","esc+path","esc+proof"}) {
        scenario=test;
        at=0;
        System s;
        require(s.scheduler.start(),"boot");
        s.step();
        ++at;
        if (pending) s.dispatch(Fault::none,false,0,false);
        else s.step();
        require(s.guard.mode()==Mode::Muted && s.output_port.status().running==!pending &&
                s.life.view().accept_commands,"not in muted start");
        s.path=test!="esc+path";
        s.authorize_open=test!="esc+proof";
        ++at;
        s.step(Fault::none,false,ui::local::Keys::esc);
        require(s.guard.mode()==Mode::Locked && !s.output_port.status().running &&
                s.output_port.status().digital_clear && !s.sink.written && s.resets==1 &&
                s.opens==unsigned(!pending),"startup Esc did not revoke");
        for (++at;at<80;++at) {
            s.step(Fault::none,false);
            if (s.out.draw) break;
        }
        const auto& status=s.out.frame.status;
        require(s.out.draw && s.out.frame.lit && status.mode==Mode::Locked &&
                status.reason==std::string(test=="esc"?"stop":"output") &&
                status.summary.faults==unsigned(test!="esc") && !status.summary.drops &&
                !s.sink.written && s.opens==unsigned(!pending),"startup Esc classification");
        s.stop();
    }
}

void reboot_held_key() {
    scenario="reboot with held key";
    at=0;
    System s;
    require(s.scheduler.start(),"boot");
    s.step();
    ++at;
    s.step();
    require(s.life.view().accept_commands && s.opens==1 && s.output_port.status().running,
            "open before reboot");
    s.held=true;
    for(++at;at<=9;++at) {
        s.step(at==2?Fault::reboot:Fault::none,false,at==2?195:0);
        require(s.life.view().phase==launcher::Phase::Release,"unexpected key release");
        require(s.resets==1 && !s.output_port.status().running && s.output_port.status().digital_clear,
                "held key blocked audio cleanup");
    }
    // Fault injection only: even a spurious pending request must not open during Release.
    auto ticket=s.out.ticket;
    ticket.mode=Mode::Muted;
    require(s.owner.request(ticket,s.evidence(),s.epoch()),"inject pending start while held");
    s.service();
    require(s.opens==1 && !s.sink.written && s.output_port.status().digital_clear,"start during release");
    s.stop();
}

System* exiting;
bool quiesce() { exiting->revoke(); return !web::port.enabled; }
bool release() { exiting->stop(); return true; }
bool release_attempted;
bool release_failed() { release_attempted=true; return false; }
#else
// Drop the station after a real partial write to the simulated inactive slot.
struct BrokenLink : trial::Body {
    int read(update::Byte* p,unsigned n) {
        if(!trial::flash.slot[1].empty()) {
            web::port.shutdown();
            return 0;
        }
        return trial::Body::read(p,n);
    }
};
#endif

void lifecycle(bool fault) {
    scenario=fault?"failed handoff":"handoff";
    std::string reason;
    unsigned handoff=450;
#if !ROOMTONE_LAUNCHER
    trial::parked=trial::clear=false;
    trial::flash=trial::Slots{};
#endif
    at=0;
    System s;
    require(s.scheduler.start(),"handoff boot");
    for(;at<450;++at) {
        if(at==80) s.connect();
        if(at==150) {
            web::Response reply{};
            s.site.handle({"POST","/command",origin,s.token,"1","maintain",true},at*block,reply);
            require(reply.code==(model.launcher?403:204),"variant policy");
#if ROOMTONE_LAUNCHER
            require(!s.site.authorize_upload({"POST","/firmware",origin,s.token,"","",true},at*block)
                    && !web::port.exclusive,"Launcher self flash");
#endif
        }
#if ROOMTONE_LAUNCHER
        if(at==200) {
            web::Response reply{};
            s.site.handle({"POST","/command",origin,s.token,"2","continuous",true},at*block,reply);
            require(reply.code==204 && web::port.pending(),"pending before Esc");
        }
        const unsigned key=at==200?129:at==201?1:at==210?173:at==211?45:at==300?195:0;
        s.step(Fault::none,false,key);
        if(at==200) require(!web::port.enabled && !web::port.pending() &&
                            s.guard.mode()==Mode::Locked,"Esc must fence remote request");
        if(s.out.exit_requested) {
            require(at==300 && !web::port.enabled && !web::port.exclusive,"exit race");
            handoff=at;
            exiting=&s;
            auto reset=[&](auto a,auto& snap){return audio::run_muted(s.output_port,a,snap);};
            if(fault) {
                require(!s.life.finish(s.worker,reset,{quiesce,release_failed}) &&
                        release_attempted && s.life.view().phase==launcher::Phase::Failed &&
                        std::strstr(s.life.view().prompt,"Cleanup failed"),"cleanup failure");
                reason="cleanup_failed";
                s.reject_old(s.token);
                const auto writes=s.sink.written;
                // A late Enter and a reboot signal must not revive the failed instance.
                for(unsigned key:{67u,195u,0u}) {
                    ++at;
                    s.signals.key=key;
                    s.signals.reboot=!key;
                    s.life.tick(s.guard,at*block,s.signals,nullptr,s.out);
                    s.service();
                    require(s.life.view().phase==launcher::Phase::Failed &&
                            !s.life.view().accept_commands && !s.out.exit_requested &&
                            s.out.ticket.mode==Mode::Locked && !s.out.ticket.enable &&
                            s.out.output==audio::Block{} && !web::port.enabled &&
                            !s.guard.snapshot().grants && s.output_port.status().digital_clear &&
                            s.sink.written==writes,"failed exit reentry");
                }
                require(!s.life.finish(s.worker,reset,{quiesce,release}),"cleanup retry");
                s.stop(); // test teardown before simulating an external manual reload
            } else {
                require(s.life.finish(s.worker,reset,{quiesce,release}),"exit");
                require(s.life.view().phase==launcher::Phase::Manual,"manual restart");
            }
            break;
        }
#else
        s.step(Fault::none,false,!s.atom && at==240?195:0,s.atom && at>=240);
        if(s.out.maintenance) {
            require(at>=240 && trial::clear && trial::parked,"drain");
            // Keep the protection clock alive while the serial owner is parked.
            for(unsigned i=0;i<65;++i) {
                ++at;
                s.step(Fault::none,false);
                require(web::port.enabled && s.out.ticket.mode==Mode::Muted &&
                        s.sink.applied==audio::Block{},"maintenance hold");
            }
            handoff=at;
            web::Request upload{"POST","/firmware",origin,s.token,"","",true};
            const auto target=s.site.authorize_upload(upload,at*block);
            require(target && !s.site.authorize_upload(upload,at*block),"one shot");
            httpd_req_t package;
            package.body.resize(4096);
            auto* data=reinterpret_cast<unsigned char*>(package.body.data());
            data[0]=0xe9; data[1]=1; data[29]=1;
            data[32]=0x32; data[33]=0x54; data[34]=0xcd; data[35]=0xab;
            data[36]=8;
            std::memcpy(data+48,target,31);
            std::memcpy(data+80,"roomtone",9);
            package.body.back()='V';
            package.content_len=package.body.size();
            if(fault) {
                require(trial::roomtone_can_update(target) &&
                        update::acquire(web::port,[]{return trial::parked && trial::clear;}),"join");
                BrokenLink stream{{&package}};
                reason=update::install(trial::flash,stream,trial::policy,package.content_len);
                require(reason=="interrupted" && !web::port.enabled &&
                        trial::flash.slot[1].size()==288 && trial::flash.slot[0]=="prior" &&
                        trial::flash.boot==0 && !trial::flash.confirmed,"interrupted slot");
                s.reject_old(s.token);
                require(!s.site.authorize_upload(upload,at*block),"reused upload");
                const auto writes=s.sink.written;
                for(unsigned i=0;i<65;++i) {
                    ++at;
                    s.step(Fault::none,false);
                    require(!web::port.enabled && !s.guard.snapshot().grants &&
                            s.out.ticket.mode==Mode::Muted && !s.out.ticket.enable &&
                            s.output_port.status().digital_clear && s.sink.written==writes &&
                            s.sink.applied==audio::Block{},"interrupted permissions");
                }
            } else {
                require(web::Str(trial::roomtone_update(&package,target,nullptr))=="restart","slot");
            }
            s.stop();
            break;
        }
#endif
    }
    require(handoff<450 && !s.tasks && !s.slots,"no handoff");
    scenario=fault?"reload after fault":"reload";
    at=0;
    // A complete application reload reinitializes the global web mailbox.
    require(!web::port.users && !web::port.enabled && !web::port.pending(),"live mailbox");
    web::port.~Port();
    new (&web::port) web::Port{};
    System next;
    require(next.scheduler.start(),"reload");
    next.step(Fault::none,false);
    bool muted=next.guard.mode()==Mode::Muted && !next.out.ticket.enable &&
               next.out.output==audio::Block{} && !next.sink.written &&
               next.sink.applied==audio::Block{} && !next.guard.calibrated() &&
               !next.guard.snapshot().grants && !web::port.enabled && !web::port.pending();
    require(muted,"inherited permission");
    unsigned quiet=1;
#if !ROOMTONE_LAUNCHER
    if(fault) {
        require(update::first_boot(trial::flash,false,muted)==update::Boot::Normal &&
                trial::flash.slot[0]=="prior" && trial::flash.boot==0 &&
                !trial::flash.confirmed,"unexpected trial");
    } else {
        require(update::first_boot(trial::flash,true,muted)==update::Boot::Confirmed &&
                trial::flash.slot[0]=="prior" && trial::flash.boot==1,"trial boot");
    }
#endif
    ++at;
    next.step(Fault::none,false);
    require(next.guard.mode()==Mode::Muted && next.opens==1 && !next.sink.written,"open");
    ++quiet;
    ++at;
    next.step(Fault::none,false);
    require(next.guard.mode()==Mode::Listening && !web::port.exclusive &&
            next.sink.written==1 && next.sink.applied==audio::Block{},"stale restart");
    ++quiet;
    for(++at;at<300;++at) {
        if(at==80) {
            next.connect();
            next.reject_old(s.token);
        }
        if(at==150) {
            web::Response reply{};
            next.site.handle({"GET","/state","",next.token,"","",true},at*block,reply);
            require(reply.code==200,"fresh token");
        }
        next.step(Fault::none,false);
        require(next.guard.mode()==Mode::Listening && !next.guard.calibrated() &&
                !next.guard.snapshot().grants && !next.out.ticket.enable &&
                next.out.output==audio::Block{} && next.sink.applied==audio::Block{} &&
                next.sink.written==at-1,"automatic output after reload");
        ++quiet;
    }
    next.stop();
    std::cout<<"evidence reload "<<variant<<" "<<(fault?reason:"normal")<<" "
#if ROOMTONE_LAUNCHER
             <<"null"
#else
             <<trial::flash.boot
#endif
             <<" "<<s.rejections<<" "<<next.rejections<<" "<<quiet<<std::endl;
}
}
int main(int argc,char** argv) try {
    const bool record=!System::atom && !model.launcher;
    require(record?(argc==3 && std::string_view(argv[2])=="record"):argc==2,"wrong trace role");
    Trace trace(argv[1],record);
    startup_failures();
    calibration_limits();
    stop_reports();
    withdrawal_exit();
    settled_control();
    coherent_withdrawal(93.,1.,.001035);
    // Balanced residue plus two millionths of the original source amplitude.
    coherent_withdrawal(99.6,.87,.001035395873125);
    // The surviving tone is a few millionths either side of balance.
    coherent_withdrawal(93.,4.05,.001035443873125);
    coherent_withdrawal(101.25,1.74,.001035251873125);
    recurrence_boundary();
    operating_band();
    repeat_memory(false);
    repeat_memory(true);
    repeat_memory(true,true);
    interrupted_sampling();
    waiting_evidence();
    changed_carrier();
#if ROOMTONE_cardputer_adv
    dark_exit();
#endif
    reboot_pending();
    exercise(trace,Fault::none,true);
    exercise(trace,Fault::none,false);
    exercise(trace,Fault::gap,false);
    exercise(trace,Fault::stop,false);
    if(!trace.record) require(trace.file.peek()==std::char_traits<char>::eof(),"unread trace");
    trace.file.close();
#if ROOMTONE_LAUNCHER
    escape_during_start();
    reboot_held_key();
#endif
    lifecycle(false);
    lifecycle(true);
    std::cout<<"scheduled "<<model.board<<" launcher="<<model.launcher<<" blocks="<<duration
             <<" TX, shutdown and reload complete"<<std::endl;
    return 0;
} catch(const std::exception& error) {
    std::cerr<<variant<<" "<<error.what()<<std::endl;
    return 1;
}
