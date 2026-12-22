#pragma once
#include "../diagnostics/card.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <new>

// Optional board hooks. No implementation until electrical validation.
// The first must be a nonblocking, latched generation (0 when unavailable),
// independent of card traffic. The second supplies calibrated percent only.
extern "C" unsigned roomtone_card_generation() __attribute__((weak));
extern "C" int roomtone_battery_percent() __attribute__((weak));

namespace adv_diag {
using namespace diagnostics;
inline Owner owner;
inline Card card;
inline Consumers<Card> consumers(owner,card);
inline std::atomic<unsigned> mounted{};
inline std::atomic<int> battery{-1};
inline std::atomic<bool> parked{true}, clean{true};
inline TaskHandle_t task{};
inline bool history{}, held{};
inline ui::Sample revision{};

inline void worker(void*) {
    unsigned last{};
    while (!owner.revoked()) {
        const unsigned id=card.generation ? card.generation() : 0;
        if (id!=last) {
            mounted=0;
            consumers.forget();
            if (!card.release()) { clean=false; break; }
            last=id;
            card.instance=id;
            if (id && card.mount() && card.current(id)) mounted=id;
        }
        consumers.sd();
        if (roomtone_battery_percent) battery=roomtone_battery_percent();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    mounted=0;
    if (!card.release()) clean=false;
    parked=true;
    vTaskSuspend(nullptr);
}
inline bool start() {
    if (!clean || task) return false;
    owner.~Owner();
    new (&owner) Owner{};
    consumers.forget();
    history=held=false;
    revision=0;
    battery=-1;
    card.generation=roomtone_card_generation;
    if (!card.generation && !roomtone_battery_percent) return true;
    parked=false;
    if (xTaskCreatePinnedToCore(worker,"diag",4096,nullptr,2,&task,0)==pdPASS) return true;
    parked=true;
    return false;
}

// Protection task after Guard. Scan 51 starts only on a displayed History
// page. Stop (55) and panel failure are independent of display progress.
inline void publish(ui::Sample now,const runtime::Signals& s,const runtime::Dispatch& out,
                    const roomtone::Estimate& estimate) {
    if(out.draw) {
        history=out.frame.lit && out.frame.choice==ui::Choice::History;
        revision=out.frame.revision;
    }
    Peripherals p{};
    p.reboot=s.reboot;
#if ROOMTONE_LAUNCHER
    p.reboot |= out.exit_requested;
#endif
    p.show=history && s.panel_ok;
    p.battery=battery.load();
    p.mount=mounted.load();
    p.mounted=p.mount && card.generation && card.generation()==p.mount;
    if(s.key==51) held=false;
    if(s.key==128+51) {
        if(!held && p.show && revision && s.displayed==revision) p.record=Record::Start;
        held=true;
    }
    if(!s.panel_ok || s.stop || s.key==128+55 || out.ticket.mode==ui::Mode::Locked)
        p.record=Record::Stop;
    owner.tick(now,snapshot(out.ticket.mode,estimate),p);
}
inline void decorate(const ui::Frame& frame,ui::Text& text) {
    consumers.display(frame.sampled,frame.lit && frame.choice==ui::Choice::History,
        [&](const ui::Text& detail) {
            const size_t used=std::strlen(text.lines), n=std::strlen(detail.lines);
            if (used+n+2>sizeof text.lines) return false;
            text.lines[used]='\n';
            std::memcpy(text.lines+used+1,detail.lines,n+1);
            return true;
        });
}
// After both scheduler owners and the display have joined, retire all
// outstanding tickets before re-entry. No detached consumer survives.
inline void finish() {
    owner.revoke();
    if(task) {
        while(!parked) vTaskDelay(1);
        vTaskDelete(task);
        task=nullptr;
    }
    owner.tick(0,{},{});
    consumers.sd();
    consumers.display(0,false,[](auto&){return false;});
    owner.tick(0,{},{});
}
}
