#include "../../firmware/web/owner.h"
#include <cassert>
#include <string>
using namespace web;
struct Fake {
    Port& port;
    std::string bytes="fixture\nsimulated\nhttps://127.0.0.1\n";
    unsigned index{},pin{},opens{},closed{},attempts{};
    bool verified=true,link=true,low{};
    bool begin() {index=0;return true;}
    int read() {return index<bytes.size()?bytes[index++]:-1;}
    bool verify(Str origin,Local& config) {
        config.verified=verified && origin=="https://127.0.0.1";
        return config.verified;
    }
    bool connected(Str) {return link;}
    void display(unsigned digits) {pin=digits;}
    bool clear() {++closed;return true;}
    const char* invoke(Action action,const Local* cfg) {
        if(action==Action::Start) {
            assert(cfg && cfg->verified && cfg->password=="simulated");
            if(low) return nullptr;
            ++opens;
            port.enabled=true;
            return "https://127.0.0.1";
        }
        if(action==Action::Pair) return "00000001";
        assert(action==Action::Close && !port.enabled && !port.pending() && !pin);
        return ++attempts%2==0?"off":nullptr;
    }
};
int main(){
    Port port;
    Fake hw{port};
    Owner<Fake> owner(hw,port);
    auto close=[&]{
        const auto opens=hw.opens;
        owner.step(100,true,false);
        assert(!owner.off() && !port.enabled);
        owner.step(101,true,false);
        assert(owner.off() && hw.opens==opens);
    };
    owner.step(0,false,false);
    assert(owner.off() && !port.enabled);
    hw.verified=false;
    owner.step(0,true,false);
    close();
    hw.verified=true;
    hw.low=true;
    owner.step(0,true,false);
    close();
    hw.low=false;
    owner.step(0,true,false);
    assert(port.enabled && hw.pin==2 && port.request(true,second));
    hw.link=false;
    owner.step(1,false,false);
    assert(!port.enabled && !port.pending() && !hw.pin);
    owner.step(2,true,false);
    assert(owner.off() && hw.opens==1);
    hw.link=true;
    owner.step(0,true,false);
    owner.step(1,false,true);
    assert(!port.enabled && !hw.pin && !owner.off());
    owner.step(2,true,false);
    assert(owner.off() && hw.opens==2);
    hw.bytes="partial";
    owner.step(0,true,false);
    owner.step(60*second,false,false);
    close();
    assert(hw.closed==5);
    std::puts("station: trust, slow input, resource failure, link loss, busy Close, explicit clear OK");
}
