#pragma once
#include "service.h"

namespace web {
inline void show_pin(const ui::Frame& frame,ui::Text& text,unsigned pin) {
    if (!frame.lit || !pin || pin>100000000 || frame.choice!=ui::Choice::Status) return;
    const auto used=std::strlen(text.lines), left=sizeof(text.lines)-used;
    // The longest Launcher feedback can leave only 12 printable columns.
    if (left >= sizeof("\nPair 00000000"))
        std::snprintf(text.lines+used,left,"\nPair %08u",pin-1);
    else if (left >= sizeof("\nPIN 00000000"))
        std::snprintf(text.lines+used,left,"\nPIN %08u",pin-1);
}

inline const char* station_hint(StationView state) {
    switch(state) {
    case StationView::Off: return "Web off";
    case StationView::Reading: return "USB: 3 lines";
    case StationView::Starting: return "Web starting";
    case StationView::Online: return "Web: no code";
    case StationView::Closing: return "Web closing";
    case StationView::Unavailable: return "Off: USB n/a";
    case StationView::Failed: return "Off: failed";
    case StationView::Lost: return "Off: dropped";
    }
    return "";
}

// Called on a normal LCD refresh only. Never add the invitation to Report.
inline void decorate(const ui::Frame& frame,ui::Text& text,const Port& port,
                     const std::atomic<unsigned>& code,Clock now) {
    if (!frame.lit || frame.choice!=ui::Choice::Status || frame.status.notice || port.exclusive ||
        frame.status.mode==ui::Mode::Muted || frame.status.mode==ui::Mode::Locked) return;
    const auto generation=port.generation.load();
    auto state=port.station.load();
    if (state==StationView::Online) {
        const unsigned pin=code.load();
        if (pin && port.inviting(now) && generation==port.generation)
            return show_pin(frame,text,pin);
        if (!port.enabled) state=StationView::Closing;
    }
    if (frame.status.mode!=ui::Mode::Listening) return;
    const auto used=std::strlen(text.lines);
    const auto hint=station_hint(state);
    if (used+1+std::strlen(hint)<sizeof(text.lines))
        std::snprintf(text.lines+used,sizeof(text.lines)-used,"\n%s",hint);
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
    Clock input_deadline{};
    StationView closed{StationView::Off};
    enum Phase { Off, Reading, Online, Closing } phase{Off};
public:
    Owner(Platform& h,Port& p):hw(h),port(p){port.station=StationView::Off;}
    bool off() const {return phase==Off;}
    void cancel(StationView result=StationView::Failed) {
        port.station=StationView::Closing;
        closed=result;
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
            cancel(stop?StationView::Off:StationView::Lost);
        if(phase==Closing) {
            auto result=hw.invoke(Action::Close,nullptr);
            if(!result || Str(result)!="off") return;
            input.clear();
            if(!hw.clear()) return;
            config={};
            phase=Off;
            port.station=closed;
            return;
        }
        if(phase==Online) {
            // Joining can take seconds. Use the service's actual issue time.
            if(!port.inviting(now)) hw.display(0);
            return;
        }
        if(phase==Off) {
            if(!start) return;
            port.station=StationView::Starting;
            if(!hw.begin()) return cancel(StationView::Unavailable);
            phase=Reading;
            port.station=StationView::Reading;
            input_deadline=now+60*second;
        }
        if(now>=input_deadline) return cancel();
        for(unsigned i=0;i<128 && input.field<3;++i) {
            int c=hw.read();
            if(c==-1) return;
            if(c<0 || !input.feed(static_cast<unsigned char>(c))) return cancel();
        }
        if(input.field!=3) return;
        port.station=StationView::Starting;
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
        phase=Online;
        port.station=StationView::Online;
    }
};
}
