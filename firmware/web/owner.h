#pragma once
#include "service.h"

namespace web {
inline void show_pin(const ui::Frame& frame,ui::Text& text,unsigned pin) {
    if (!frame.lit || !pin || frame.choice!=ui::Choice::Status) return;
    const auto used=std::strlen(text.lines);
    std::snprintf(text.lines+used,sizeof(text.lines)-used,"\nPair %08u",pin-1);
}

inline void wipe(void* data,size_t size) {
    auto p=static_cast<volatile unsigned char*>(data);
    while(size--) *p++=0;
}

// The local wire can supply a network and an expected IPv4 endpoint only.
// It cannot supply trust policy, certificate, private key or firmware policy.
struct Input {
    char ssid[33]{}, password[64]{}, origin[24]{};
    unsigned field{}, used{};
    bool feed(unsigned char byte) {
        if (field>=3) return false;
        char* dest=field==0?ssid:field==1?password:origin;
        unsigned limit=field==0?32:field==1?63:23;
        if (byte=='\n' && used && (field!=1 || used>=8)) {
            ++field;
            used=0;
            return true;
        }
        if(byte<32 || byte>126 || used==limit) return false;
        dest[used++]=char(byte);
        return true;
    }
    void clear() {wipe(this,sizeof *this);}
};

// Platform::verify must verify the chain, endpoint, name, key and entropy
// against independent local policy. No default trust provider exists.
template<class Platform>
class Owner {
    Platform& hw;
    Port& port;
    Input input{};
    Local config{};
    Clock until{};
    enum Phase { Off, Reading, Online, Closing } phase{Off};
public:
    Owner(Platform& h,Port& p):hw(h),port(p){}
    bool off() const {return phase==Off;}
    void cancel() {
        port.shutdown();
        hw.display(0);
        wipe(input.ssid,sizeof input.ssid);
        wipe(input.password,sizeof input.password);
        phase=Closing;
    }
    // Called only on the low-priority owner, never on the protection task.
    void step(Clock now,bool start,bool stop) {
        if(stop && phase==Off) return;
        if(stop || (phase==Online && (!port.enabled || !hw.connected(input.origin))))
            cancel();
        if(phase==Closing) {
            auto result=hw.invoke(Action::Close,nullptr);
            if(!result || Str(result)!="off") return;
            input.clear();
            if(!hw.clear()) return;
            config={};
            phase=Off;
            return;
        }
        if(phase==Online) {
            if(now>=until) hw.display(0);
            return;
        }
        if(phase==Off) {
            if(!start) return;
            if(!hw.begin()) return cancel();
            phase=Reading;
            until=now+60*second;
        }
        if(now>=until) return cancel();
        for(unsigned i=0;i<128 && input.field<3;++i) {
            int c=hw.read();
            if(c==-1) return;
            if(c<0 || !input.feed(static_cast<unsigned char>(c))) return cancel();
        }
        if(input.field!=3) return;
        if(!hw.verify(input.origin,config) || !config.verified) return cancel();
        config.ssid=input.ssid;
        config.password=input.password;
        config.origin=input.origin;
        auto address=hw.invoke(Action::Start,&config);
        wipe(input.password,sizeof input.password);
        wipe(input.ssid,sizeof input.ssid);
        if(!address || !hw.connected(input.origin)) return cancel();
        auto pin=hw.invoke(Action::Pair,nullptr);
        if(!pin || !port.enabled) return cancel();
        unsigned digits=0;
        for(unsigned i=0;i<8;++i) {
            if(pin[i]<'0'||pin[i]>'9') return cancel();
            digits=10*digits+unsigned(pin[i]-'0');
        }
        hw.display(digits+1);
        until=now+60*second;
        phase=Online;
    }
};
}
