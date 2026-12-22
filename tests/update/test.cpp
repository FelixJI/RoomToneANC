#include "../../firmware/update/update.h"
#include "../../firmware/web/service.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace update;
using Blob=std::vector<Byte>;
void word_at(Blob& data,unsigned i,unsigned v) {
    for (unsigned j=0;j<4;++j) data[i+j]=Byte(v>>(8*j));
}
Blob package(Str version) {
    Blob data(4096);
    data[0]=0xe9;
    data[1]=2;
    word_at(data,28,256);
    word_at(data,32,0xabcd5432);
    word_at(data,36,8);
    std::memcpy(data.data()+48,version.data(),31);
    std::memcpy(data.data()+80,"roomtone",9);
    return data;
}
struct Stream {
    Blob bytes;
    unsigned pos{}, limit=4096;
    bool connected=true;
    unsigned live_until=~0u; // authorization drops once this many bytes were consumed
    bool live() const {return connected && pos<live_until;}
    int read(Byte* p,unsigned n) {
        if (pos>=limit || pos>=bytes.size()) return -1;
        n=std::min({n,limit-pos,unsigned(bytes.size())-pos,97u});
        std::memcpy(p,bytes.data()+pos,n);
        pos+=n;
        return int(n);
    }
};

struct Flash {
    Blob trusted;
    Blob slots[2]{{7,8},{9,10}};
    unsigned running{},boot{},writes{},wrong_layout{},fail_at{};
    bool valid=true, aborted=false, rollback_fails=false;
    Stream* disconnect_after_verify{}; // models the 120 s window expiring during esp_ota_end
    explicit Flash(const Blob& fixture):trusted(fixture){}
    bool safe() const {return valid && !wrong_layout && running==boot;}
    bool begin(unsigned n) {
        assert(n<=capacity && safe());
        if (fail_at==1) return false;
        slots[1-running].clear(); return true;
    }
    bool write(const Byte* p,unsigned n) {
        if (++writes==2 && fail_at==2) return false;
        auto& slot=slots[1-running];
        slot.insert(slot.end(),p,p+n); return true;
    }
    void abort(){aborted=true;}
    bool verify(unsigned size,const Policy&) {
        // Inject the platform verifier's verdict. This fixture is never a trust root.
        const bool ok=fail_at!=3 && size==trusted.size() && slots[1-running]==trusted;
        if (ok && disconnect_after_verify) disconnect_after_verify->connected=false;
        return ok;
    }
    bool select() {
        if (fail_at==4) return false;
        boot=1-running;return true;
    }
    bool recoverable() const {return valid;}
    bool confirm(){return fail_at!=5;}
    // A failed rollback neither switches slots nor reboots.
    bool rollback(){if (rollback_fails) return false;boot=1-running;return true;}
};

// Bootloader contract: a reset with an unconfirmed trial discards it.
void power_loss(const Blob& fixture,const Policy& policy) {
    enum Point { BeforeSelect, AfterSelect, DuringCheck, AfterConfirm };
    for (auto cut:{BeforeSelect,AfterSelect,DuringCheck,AfterConfirm}) {
        Flash f(fixture);
        Stream stream{fixture};
        const auto prior=f.slots[0];
        if (cut==BeforeSelect) f.fail_at=4;
        const Str code=install(f,stream,policy,4096);
        if (cut==BeforeSelect) {
            assert(code=="selection" && f.boot==0);
            continue;
        }
        assert(code=="restart" && f.boot==1 && f.slots[0]==prior);
        f.running=f.boot; // NEW -> PENDING_VERIFY
        if (cut==DuringCheck) {
            assert(f.rollback() && f.boot==0);
            continue;
        }
        assert(first_boot(f,true,true)==Boot::Confirmed);
        if (cut==AfterConfirm) assert(first_boot(f,false,false)==Boot::Normal && f.boot==1);
    }
}

void simulate(Str prefix) {
    const auto current=std::string(prefix)+std::string(27,'a');
    const auto target=std::string(prefix)+std::string(27,'b');
    const Policy policy{prefix,current,target,7,true};
    const auto fixture=package(target);
    power_loss(fixture,policy);
    for (unsigned slot:{0u,1u}) {
        for (unsigned fault=0;fault<=15;++fault) {
            Flash flash(fixture);
            flash.running=flash.boot=slot;
            Stream stream{fixture};
            const auto old=flash.slots[slot];
            auto p=policy;
            unsigned size=4096;
            switch (fault) {
            case 1: case 2: case 3: case 4: flash.fail_at=fault;break;
            case 5: p.trusted=false;break;
            case 6: flash.wrong_layout=1;break;
            case 7: flash.valid=false;break;
            case 8: stream.bytes[0]=0xff;break;
            case 9: stream.bytes[48]='x';break;
            case 10: stream.bytes=package("lnc-"+std::string(27,'b'));break;
            case 11: size=capacity+1;break;
            case 12: stream.bytes.back()^=1;break;
            case 13: word_at(stream.bytes,36,6);break;
            case 14: p.target=current;break;
            case 15: stream.connected=false;break;
            }
            const Str status=install(flash,stream,p,size);
            assert(flash.slots[slot]==old && (flash.boot!=slot)==!fault && (status=="restart")==!fault);
            if (fault>=5 && fault!=12) assert(!flash.writes);
            if (fault==2) assert(flash.aborted);
        }
        // Interrupted transmission before the header, between and inside writes: nothing is selected.
        for (unsigned cut:{0u,100u,287u,288u,500u,1312u,2000u,2336u,3000u,3360u,4000u,4095u}) {
            Flash flash(fixture);
            flash.boot=flash.running=slot;
            Stream stream{fixture,0,cut};
            const auto old=flash.slots[slot];
            assert(Str(install(flash,stream,policy,4096))!="restart");
            assert(flash.boot==slot && flash.slots[slot]==old && (cut<288 || flash.aborted));
        }
        // live() is gated before every write; 288/1312/2336/3360 are the byte counts after writes 1..4.
        for (unsigned until:{289u,1312u,1313u,2336u,2337u,3360u,3361u,4096u}) {
            Flash flash(fixture);
            flash.boot=flash.running=slot;
            Stream stream{fixture};
            stream.live_until=until;
            const auto old=flash.slots[slot];
            assert(Str(install(flash,stream,policy,4096))=="write");
            assert(flash.writes && flash.slots[1-slot].size()<fixture.size());
            assert(flash.aborted && flash.boot==slot && flash.slots[slot]==old);
        }
        // Authorization lost after the verifier accepted the full image but before selection.
        {
            Flash flash(fixture);
            flash.boot=flash.running=slot;
            Stream stream{fixture};
            flash.disconnect_after_verify=&stream;
            const auto old=flash.slots[slot];
            assert(Str(install(flash,stream,policy,4096))=="selection");
            assert(flash.slots[1-slot]==fixture && !flash.aborted);
            assert(flash.boot==slot && flash.slots[slot]==old);
        }
        // First boot of the trial in the other slot: confirm, rollback, rollback failure and no recovery.
        for (unsigned fail=0;fail<6;++fail) {
            Flash flash(fixture);
            flash.running=flash.boot=1-slot;
            const auto old=flash.slots[slot], trial=flash.slots[1-slot];
            if (fail==2 || fail==4) flash.fail_at=5;
            if (fail==3) flash.valid=false;
            if (fail>=4) flash.rollback_fails=true;
            const bool rollback=fail==1 || fail==2;
            const auto state=first_boot(flash,true,fail!=1 && fail!=5);
            assert(state==(fail==0?Boot::Confirmed:rollback?Boot::Rollback:Boot::Recovery));
            assert(flash.boot==(rollback?slot:1-slot));
            assert(flash.slots[slot]==old && flash.slots[1-slot]==trial);
        }
    }
}

template<class Panel>
void maintenance(bool launcher) {
    using namespace runtime;
    constexpr bool atom=std::is_same_v<Panel,ui::Atom>;
    web::Port port;
    web::Service service(port,{"board","old",launcher,"target"},
        {[](Str,Str){return true;},[](){},[](void* p,unsigned n){std::memset(p,2,n);return true;}});
    const Str address="https://test";
    assert(service.configure("test","simulated") && service.online(address,true,200000));
    web::Response reply{};
    const std::string pin(service.pair(0));
    service.handle({"POST","/pair",address,"","",pin,true},0,reply);
    assert(reply.code==200);
    std::string token=reply.body;
    web::Request upload{"POST","/firmware",address,token,"","",true};
    assert(!service.authorize_upload(upload,0));
    Guard<Panel> g;
    Signals s{{atom?Board::Atom:Board::Adv,1,audio::rate,1,1,37}};
    s.ready=true;
    Dispatch d{};
    Result r{};
    for (unsigned i=0;i<240;++i) {
        auto now=i*block;
        if (i==65) {
            service.handle({"POST","/command",address,token,"1","maintain",true},now,reply);
            if (launcher) { assert(reply.code==403 && !port.pending());return; }
            assert(reply.code==204 && !service.authorize_upload(upload,now));
        }
        s.high=!(atom && i>=130);
        s.key=!atom && i==130?195:0;
        port.receive(now,s);
        g.tick(now,s,&r,d);
        port.publish(now,g,d);
        assert(d.output==audio::Block{});
        s.displayed=d.draw?d.frame.revision:0;
        r.first=now; r.session=d.ticket.session;
        if (i==126) assert(d.draw && d.frame.choice==ui::Choice::Maintain);
        if (port.exclusive) {
            assert(!g.calibrated() && g.mode()==Mode::Muted && !d.ticket.enable);
            assert(!d.draw);
            for (unsigned j=1; j<=64; ++j) {
                g.maintenance_frame(now+j*block,port.notice(),d);
                assert(d.output==audio::Block{} && d.ticket.mode==Mode::Muted);
                if (d.draw) break;
            }
            assert(d.draw && std::strstr(ui::render(d.frame).lines,"maintenance"));
            port.stage=web::Port::Stage::Recovery;
            g.maintenance_frame(now+128*block,port.notice(),d);
            assert(d.draw && std::strstr(ui::render(d.frame).lines,"USB"));
            port.stage=web::Port::Stage::Restart;
            g.maintenance_frame(now+192*block,port.notice(),d);
            assert(d.draw && std::strstr(ui::render(d.frame).lines,"Restart manually"));
            auto wrong=upload; wrong.auth="another";
            assert(!service.authorize_upload(wrong,now));
            assert(service.authorize_upload(upload,now));
            assert(!service.authorize_upload(upload,now) && !port.request(true,now+1000));
            return;
        }
    }
    assert(false);
}
}

int main(){
    simulate("adv-");
    simulate("a16-");
    simulate("ADV-");
    simulate("A16-");
    for (Str from : {"adv-", "a16-", "ADV-", "A16-"}) {
        for (Str to : {"adv-", "a16-", "ADV-", "A16-", "LNC-"}) {
            const auto current = std::string(from) + std::string(27, 'a');
            const auto target = std::string(to) + std::string(27, 'b');
            const Policy policy{from, current, target, 7, true};
            assert(policy.permits() == (from == to));
        }
    }
    maintenance<ui::Adv>(true);
    maintenance<ui::Adv>(false);
    maintenance<ui::Atom>(false);
    std::puts("V17 both boards x both slots: faults, interrupted writes, lost authorization, local confirmation, rollback passed");
}
