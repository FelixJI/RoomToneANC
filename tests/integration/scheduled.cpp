// Host owners only. Use the firmware scheduler's queues, deadline checks,
// protection and worker. The only TX observer is the in-memory bus.
#include "rig.h"
#include "../../firmware/main/protection.h"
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
    Protection<std::conditional_t<atom,ui::Atom,ui::Adv>> protection;
    unsigned tasks{}, slots{}, receipts{};
    std::mt19937 noise{6200};
    bool missing{}, gap{}, joined{};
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
    auto epoch() const { return output_port.epoch(); }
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
        return resources && tasks==2 && slots==2 && !web::port.enabled &&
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
    void disconnect() {
        web::port.shutdown();
        web::Response reply{};
        site.handle({"GET","/state","",token,"","",true},at*block,reply);
        require(reply.code==403 && !web::port.pending(),"old authorization");
        site.close();
    }
    void protect(Sample n,Signals s,const Result* r,Dispatch& d) {
        require(n==at*block,"clock");
#if ROOMTONE_LAUNCHER
        launcher::Startup{!s.key,panel.keys.empty(),s.ready}.apply(s);
#endif
        protection.tick(guard,web::port,
#if ROOMTONE_LAUNCHER
                        life,
#endif
                        [&]{output_port.revoke();},n,s,r,d);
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
        auto backend=[&](auto a,const auto& p,const auto& data,auto& snap){
            return audio::run_output(output_port,a,p,data,snap);
        };
        Input in{};
        if(!output_port.status().running)
            require(capture_output(backend,audio::Action::start,t,job->permit,{},in),"open");
        sink.skip=gap;
        for(unsigned i=0;i<block;++i) {
            const auto n=t.first+i;
            const auto analytic=t.applied*simulation::oscillator(t.hz,n);
            const double x=.12*std::cos(simulation::tau*tone*n/audio::rate+.7)
                +(double(noise())/4294967296.0-.5)*.0002;
            sink.input[i]=float((missing?0:x)+plant.sample({job->output[i],analytic.imag()}));
        }
        const auto writes=sink.written;
        const bool ok=capture_output(backend,audio::Action::tick,t,job->permit,job->output,in);
        require(ok==!gap && sink.written==writes+unsigned(ok),"TX count");
        require(sink.applied==(ok?job->output:audio::Block{}),"TX permit");
        r=worker.process(t,in);
    }
    void step(Fault f=Fault::none,bool gestures=true,unsigned key=0,bool pressed=false) {
        gap=f==Fault::gap;
        prepare(gap?Fault::none:f,gestures,key,pressed);
        require(scheduler.tick(signals,out),"missing tick");
        display();
        if(out.draw && out.frame.lit) ++receipts;
        const bool queued=scheduler.process();
        if(!queued) {
            require(out.ticket.mode==Mode::Locked || out.ticket.mode==Mode::Muted,"lost job");
#if !ROOMTONE_LAUNCHER
            if(out.maintenance) {
                trial::retire(worker,[&](auto action,auto& snap) {
                    return audio::run_muted(output_port,action,snap);
                });
            } else
#endif
            require(output_port.reset(),"withdraw");
            require(output_port.status().digital_clear,"pending DMA");
        }
        if(sink.applied!=audio::Block{}) {
            require(ui::active(guard.mode()),"unarmed TX");
            for(unsigned i=0;i<block;++i) if(sink.applied[i]) last=at*block+i;
        }
    }
};

// Compare semantic fields and every TX sample against the ADV run. This
// temporary stream never leaves the local build directory.
struct Trace {
    std::fstream file;
    bool record;
    Trace(const char* path,bool write):record(write) {
        file.exceptions(std::ios::badbit|std::ios::failbit);
        file.open(path,std::ios::binary|(write?std::ios::out:std::ios::in));
    }
    template<class T> void check(const T& value,const char* field) {
        if(record) file.write(reinterpret_cast<const char*>(&value),sizeof value);
        else {
            T ref{};
            file.read(reinterpret_cast<char*>(&ref),sizeof ref);
            require(value==ref,field);
        }
    }
    void compare(System& s) {
        const auto status=s.guard.snapshot();
        check(status.mode,"mode");
        check(status.grants,"grants");
        check(status.single,"mode selection");
        check(status.calibrated,"calibration");
        check(status.transition,"transition");
        check(s.out.ticket.enable,"authorization");
        check(s.guard.estimate().valid,"lock");
        if(s.guard.estimate().valid) check(s.guard.estimate().hz,"frequency");
        const std::string why=s.guard.reason();
        check(why.size(),"reason length");
        for(char c:why) check(c,"reason");
        check(s.sink.applied,"TX sample");
    }
};
void exercise(Trace& trace,Fault f,bool repeat) {
    scenario=f==Fault::none?(repeat?"continuous":"single"):"reset";
    System s;
    s.continuous=repeat;
    at=0;
    require(s.scheduler.start(),"boot");
    const unsigned end=repeat?duration:f==Fault::none?4500:3800;
    unsigned first_zero=0;
    for(at=0;at<=end;++at) {
        if(at==80) s.connect();
        if(at==event) {
            require(s.guard.mode()==Mode::Controlling && s.last>=(at-1)*block,"inactive before loss");
            require(s.guard.snapshot().single!=repeat,"wrong grant");
            s.disconnect();
        }
        s.missing=f==Fault::none && at>=event && at<event+250;
        s.step(at==event?f:Fault::none);
        trace.compare(s);
        if(at==500) require(s.guard.mode()==Mode::Listening && !s.guard.calibrated(),"boot listen");
        if(at==verified+1) require(s.guard.calibrated(),"calibration");
        if(at>=event && !first_zero && s.sink.applied==audio::Block{}) {
            first_zero=at;
            const auto delay=(at-event)*block;
            require(delay<=(f==Fault::none?32000u:1600u),"V5");
            std::cout<<"V5 "<<(f==Fault::none?"source_loss":names[int(f)])<<" trigger="<<event*block<<" last="<<s.last
                     <<" zero="<<at*block<<" delay_samples="<<delay<<std::endl;
        }
        if(first_zero && at<event+250+warmup_blocks+steady_blocks)
            require(s.sink.applied==audio::Block{},"early rearm");
        if(f!=Fault::none && at>event && at<3350)
            require(s.guard.mode()==Mode::Locked && !s.guard.calibrated(),"fault latch");
    }
    require(first_zero && s.receipts>10,"missing evidence");
    if(f==Fault::none) {
        require(s.guard.mode()==Mode::Controlling && s.sink.written==end,"lost blocks");
        require(std::abs(s.out.ticket.applied)>.1,"empty tail");
    } else require(s.guard.mode()==Mode::Listening && !s.guard.calibrated() &&
                   s.last<event*block,"stale feedback after reset");
#if ROOMTONE_cardputer_adv
    require(s.stalled,"slow SD not exercised");
#endif
    s.stop();
}

#if ROOMTONE_LAUNCHER
void reboot_held_key() {
    scenario="reboot with held key";
    Fixture s;
    launcher::Lifecycle life;
    AudioStart owner;
    Protection<ui::Adv> protection;
    web::Port port;
    unsigned opens=0, resets=0;
    auto backend=[&](audio::Action a,const audio::Permit& p,const audio::Block& b,audio::Snapshot& snap){
        opens+=a==audio::Action::start;
        resets+=a==audio::Action::reset;
        return audio::run_output(s.output_port,a,p,b,snap);
    };
    auto service=[&]{life.service_audio(owner,backend,[&]{return s.output_port.epoch();});};
    auto tick=[&]{
        launcher::Startup{!s.signals.key,true,true}.apply(s.signals);
        protection.tick(s.guard,port,life,[&]{owner.cancel();s.output_port.revoke();},
                        at*block,s.signals,nullptr,s.out);
    };
    at=0;
    tick();
    require(life.view().accept_commands,"release");
    auto request=[&]{
        return owner.request(s.out.ticket,{s.out.ticket.session,true,true},s.output_port.epoch());
    };
    require(request(),"start request");
    service();
    require(opens==1 && s.output_port.status().running,"open before reboot");
    s.signals.key=195;
    for(at=1;at<=8;++at) {
        s.signals.reboot=at==1;
        tick();
        require(life.view().phase==launcher::Phase::Release,"unexpected key release");
        service();
        require(resets==1 && !s.output_port.status().running && s.output_port.status().digital_clear,
                "held key blocked audio cleanup");
    }
    require(request(),"inject pending start while held");
    service();
    require(opens==1 && !s.sink.written && s.output_port.status().digital_clear,"start during release");
}

System* exiting;
bool quiesce() { exiting->revoke(); return !web::port.enabled; }
bool release() { exiting->stop(); return true; }
#endif

void lifecycle() {
    scenario="handoff";
    at=0;
    System s;
    require(s.scheduler.start(),"handoff boot");
    for(;at<450;++at) {
        if(at==80) s.connect();
        if(at==150) {
            web::Response reply{};
            s.site.handle({"POST","/command",origin,s.token,"1","maintain",true},at*block,reply);
            require(reply.code==(model.launcher?403:204),"variant policy");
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
            exiting=&s;
            auto reset=[&](auto a,auto& snap){return audio::run_muted(s.output_port,a,snap);};
            require(s.life.finish(s.worker,reset,{quiesce,release}),"exit");
            require(s.life.view().phase==launcher::Phase::Manual,"manual restart");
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
            require(web::Str(trial::roomtone_update(&package,target,nullptr))=="restart","slot");
            s.stop();
            break;
        }
#endif
    }
    require(at<450 && !s.tasks && !s.slots,"no handoff");
    scenario="reload";
    at=0;
    // A complete application reload reinitializes the global web mailbox.
    require(!web::port.users && !web::port.enabled && !web::port.pending(),"live mailbox");
    web::port.~Port();
    new (&web::port) web::Port{};
    System next;
    require(next.scheduler.start(),"reload");
    next.step(Fault::none,false);
    bool muted=next.sink.applied==audio::Block{} && !next.guard.calibrated() &&
               !next.guard.snapshot().grants && !web::port.enabled && !web::port.pending();
    require(muted,"inherited permission");
#if !ROOMTONE_LAUNCHER
    require(update::first_boot(trial::flash,true,muted)==update::Boot::Confirmed &&
            trial::flash.slot[0]=="prior" && trial::flash.boot==1,"trial boot");
#endif
    ++at;
    next.step(Fault::none,false);
    require(next.guard.mode()==Mode::Listening && !web::port.exclusive &&
            next.sink.written==1 && next.sink.applied==audio::Block{},"stale restart");
    next.stop();
}
}
int main(int argc,char** argv) {
    require(argc==2 || argc==3,"trace path");
    Trace trace(argv[1],argc==3);
    exercise(trace,Fault::none,true);
    exercise(trace,Fault::none,false);
    exercise(trace,Fault::gap,false);
    exercise(trace,Fault::stop,false);
    if(!trace.record) require(trace.file.peek()==std::char_traits<char>::eof(),"unread trace");
#if ROOMTONE_LAUNCHER
    reboot_held_key();
#endif
    lifecycle();
    std::cout<<"scheduled "<<model.board<<" launcher="<<model.launcher<<" blocks="<<duration
             <<" TX, shutdown and reload passed"<<std::endl;
}
