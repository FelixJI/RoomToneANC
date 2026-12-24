#include "../../firmware/web/owner.h"
#include <cassert>
#include <string>
using namespace web;
struct Fake {
    Port& port;
    std::string bytes="fixture\nsimulated\nhttps://127.0.0.1\n";
    unsigned index{},pin{},opens{},closed{},attempts{};
    bool verified=true,link=true,low{},available=true,cleared=true;
    Clock now{};
    Service service{port,{"fixture","test",false},
                    {[](Str,Str){return true;},[](){},[](void* data,unsigned n){
                        std::memset(data,1,n);
                        if(n==sizeof(unsigned)) {
                            static unsigned serial=0;
                            ++serial;
                            std::memcpy(data,&serial,n);
                        }
                        return true;
                    }}};
    bool begin() {index=0;return available;}
    int read() {return index<bytes.size()?bytes[index++]:-1;}
    bool verify(Str origin,Local& config) {
        assert(port.station==StationView::Starting);
        config.verified=verified && origin=="https://127.0.0.1";
        return config.verified;
    }
    bool connected(Str) {return link;}
    void display(unsigned digits) {pin=digits;}
    bool clear() {++closed;return cleared;}
    const char* invoke(Action action,const Local* cfg) {
        if(action==Action::Start) {
            assert(cfg && cfg->verified && cfg->password=="simulated");
            if(low) return nullptr;
            ++opens;
            assert(service.configure(cfg->ssid,cfg->password) && service.online(cfg->origin,true,200000));
            return service.address();
        }
        if(action==Action::Pair) return service.pair(now);
        assert(action==Action::Close && !port.enabled && !port.pending() && !pin);
        if(++attempts%2) return nullptr;
        service.close();
        return "off";
    }
};
int main(){
    Port port;
    Fake hw{port};
    Owner<Fake> owner(hw,port);
    ui::Frame frame{};
    frame.lit=true;
    frame.status.mode=ui::Mode::Listening;
    auto readout=[&]{
        auto text=ui::render(frame);
        const auto used=std::strlen(text.lines);
        decorate(frame,text,port,hw.pin,hw.now);
        return std::string(text.lines+used);
    };
    auto close=[&]{
        assert(readout()=="\nWeb closing");
        const auto opens=hw.opens;
        owner.step(100,true,false);
        assert(!owner.off() && !port.enabled && readout()=="\nWeb closing");
        owner.step(101,true,false);
        assert(owner.off() && hw.opens==opens);
    };
    owner.step(0,false,false);
    assert(owner.off() && !port.enabled && readout()=="\nWeb off");
    hw.verified=false;
    owner.step(0,true,false);
    close();
    assert(readout()=="\nOff: failed");
    hw.verified=true;
    hw.low=true;
    owner.step(0,true,false);
    close();
    hw.low=false;
    owner.step(0,true,false);
    assert(port.enabled && hw.pin==2 && port.request(true,second));
    hw.link=false;
    owner.step(1,false,false);
    assert(!port.enabled && !port.pending() && !hw.pin && readout()=="\nWeb closing");
    owner.step(2,true,false);
    assert(owner.off() && hw.opens==1 && readout()=="\nOff: dropped");
    hw.link=true;
    owner.step(0,true,false);
    owner.step(1,false,true);
    assert(!port.enabled && !hw.pin && !owner.off());
    owner.step(2,true,false);
    assert(owner.off() && hw.opens==2);
    hw.bytes="partial";
    owner.step(0,true,false);
    assert(readout()=="\nUSB: 3 lines");
    owner.step(60*second,false,false);
    close();
    assert(hw.closed==5 && readout()=="\nOff: failed");
    hw.available=false;
    owner.step(0,true,false);
    close();
    assert(readout()=="\nOff: USB n/a");

    hw.available=true;
    hw.bytes="fixture\nsimulated\nhttps://127.0.0.1\n";
    auto step=[&](unsigned sec,bool start=false,bool stop=false){
        hw.now=Clock(sec)*second;
        owner.step(hw.now,start,stop);
    };
    // A slow startup enters at 192 s and issues the invitation at 200 s.
    hw.now=200*second;
    owner.step(192*second,true,false);
    const auto invitation=readout();
    assert(invitation.find("\nPair ")==0 && invitation.size()==14);
    step(259);
    assert(readout()==invitation);
    hw.now=260*second; // display refresh before the owner has run
    assert(hw.pin && readout()=="\nWeb: no code");
    step(261,true);
    assert(hw.opens==3 && port.enabled && !hw.pin && readout()=="\nWeb: no code");
    step(262,false,true);
    hw.cleared=false;
    step(263,true);
    assert(!owner.off() && !port.enabled && readout()=="\nWeb closing");
    hw.cleared=true;
    step(264,true);
    step(265,true);
    assert(hw.opens==3 && owner.off() && readout()=="\nWeb off");
    step(266,true);
    const auto fresh=readout();
    assert(fresh!=invitation && fresh.find("\nPair ")==0 && fresh.size()==14 && hw.opens==4);
    Response response{};
    hw.service.handle({"POST","/pair","https://127.0.0.1","","",fresh.substr(6),true},hw.now,response);
    assert(response.code==200 && hw.pin && readout()=="\nWeb: no code");
    step(267,true);
    assert(hw.opens==4 && !hw.pin && readout()=="\nWeb: no code");
    step(567,true);
    assert(hw.opens==4 && port.enabled && readout()=="\nWeb: no code");
    port.shutdown();
    assert(readout()=="\nWeb closing");
    std::puts("station: trust, slow input, resource failure, link loss, busy Close, explicit clear OK");
}
