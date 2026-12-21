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
    bool live() const {return connected;}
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
    bool valid=true, aborted=false;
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
        return fail_at!=3 && size==trusted.size() && slots[1-running]==trusted;
    }
    bool select() {
        if (fail_at==4) return false;
        boot=1-running;return true;
    }
    bool recoverable() const {return valid;}
    bool confirm(){return fail_at!=5;}
    bool rollback(){boot=1-running;return true;}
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
        for (unsigned cut:{0u,100u,287u,288u,1312u,2336u,3360u,4095u}) {
            Flash flash(fixture);
            flash.boot=flash.running=slot;
            Stream stream{fixture,0,cut};
            assert(Str(install(flash,stream,policy,4096))!="restart");
            assert(flash.boot==slot && (cut<288 || flash.aborted));
        }
        for (unsigned fail=0;fail<4;++fail) {
            Flash flash(fixture);
            flash.running=flash.boot=1-slot;
            if (fail==2) flash.fail_at=5;
            if (fail==3) flash.valid=false;
            const auto state=first_boot(flash,true,fail!=1);
            assert(state==(fail==0?Boot::Confirmed:fail==3?Boot::Recovery:Boot::Rollback));
            assert(flash.boot==((fail==1 || fail==2)?slot:1-slot));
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
    std::puts("V17 both boards x both slots: faults, interrupted writes, local confirmation, rollback passed");
}
