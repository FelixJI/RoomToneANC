#pragma once
#include "../../firmware/update/quiesce.h"
#include "../../firmware/update/update.h"
#include "../web/http_fixture.h"

namespace web { extern Port port; }
namespace trial {
#if ROOMTONE_cardputer_adv
using Panel=ui::Adv;
constexpr auto board=runtime::Board::Adv;
constexpr char prefix[]="ADV-";
#else
using Panel=ui::Atom;
constexpr auto board=runtime::Board::Atom;
constexpr char prefix[]="A16-";
#endif
const std::string current=std::string(prefix)+std::string(27,'a');
const std::string target=std::string(prefix)+std::string(27,'b');
const update::Policy policy{prefix,current,target,7,true};
inline runtime::Worker worker;
inline audio::Frame frame;
inline bool parked,clear;
inline unsigned resets;
bool reset(audio::Action action,audio::Snapshot& snap) {
    assert(action==audio::Action::reset);
    ++resets;
    frame={};
    snap.status.digital_clear=true;
    snap.frame=&frame;
    return true;
}
void failed_cleanup() {
    web::Port p;
    p.enabled=true;
    p.exclusive=1;
    assert(!update::acquire(p,[]{return false;})); // task still running
    {
        web::Port::Lease active(p);
        assert(!update::drain(p,worker,reset) && !resets);
        assert(!update::acquire(p,[]{return true;}));
    }
    for(int fault=0;fault<6;++fault) {
        auto fail=[&](audio::Action,audio::Snapshot& snap) {
            frame={};
            if(fault==0) frame.input[0]=.01f;
            if(fault==1) frame.output[0]=.01f;
            snap.frame=fault==2?nullptr:&frame;
            snap.status.running=fault==3;
            snap.status.digital_clear=fault!=4;
            return fault!=5;
        };
        assert(!update::drain(p,worker,fail));
    }
    assert(!update::acquire(p,[&]{p.shutdown();return true;}));
}
template<class Backend>
void retire(runtime::Worker& owner, Backend backend) {
    assert(!parked);
    clear=update::drain(web::port,owner,backend);
    parked=true;
}
void retire() {
    frame.input[0]=frame.output[0]=.01f;
    retire(worker,reset);
}
struct Slots {
    std::string slot[2]{"prior",""};
    unsigned boot{};
    bool confirmed{};
    bool safe() const {return boot==0;}
    bool begin(unsigned n) {return parked && clear && n==4096;}
    bool write(const update::Byte* p,unsigned n) {
        slot[1].append(reinterpret_cast<const char*>(p),n);
        return slot[1].size()<=4096;
    }
    void abort() {}
    bool verify(unsigned n,const update::Policy&) {
        // Inject the verifier result. IDF tool checks run separately on real builds.
        return slot[1].size()==n && slot[1].back()=='V';
    }
    bool select() {boot=1;return true;}
    bool recoverable() const {return boot==1 && slot[0]=="prior";}
    bool confirm() {confirmed=true;return true;}
    bool rollback() {boot=0;return true;}
};
inline Slots flash;
struct Body {
    httpd_req_t* r;
    bool live() const {return web::port.enabled;}
    int read(update::Byte* p,unsigned n) {
        return httpd_req_recv(r,reinterpret_cast<char*>(p),n);
    }
};
extern "C" bool roomtone_can_update(const char* version) {
    return version && version==target && policy.permits();
}
extern "C" const char* roomtone_update(httpd_req_t* r,const char* version,web::Clock (*)()) {
    assert(roomtone_can_update(version));
    if(!update::acquire(web::port,[]{return parked && clear;})) return "audio";
    Body body{r};
    return update::install(flash,body,policy,r->content_len);
}
void reboot(bool resources) {
    assert(!web::port.enabled && parked && resets==1 && flash.boot==1 && !flash.confirmed);
    runtime::Guard<Panel> fresh;
    runtime::Dispatch d{};
    runtime::Signals s{{board,1,audio::rate,1,1,37}};
    fresh.tick(0,s,nullptr,d);
    const bool muted=d.output==audio::Block{} && d.ticket.mode==ui::Mode::Muted &&
                     !fresh.calibrated() && !fresh.snapshot().grants;
    assert(muted);
    auto status=update::first_boot(flash,true,muted && resources);
    assert(status==(resources?update::Boot::Confirmed:update::Boot::Rollback));
    assert(flash.boot==unsigned(resources) && flash.confirmed==resources && flash.slot[0]=="prior");
}
}
