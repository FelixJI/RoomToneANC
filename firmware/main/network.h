#pragma once
#include "../web/station.h"

namespace network {
inline web::Station station;
inline std::atomic<bool> running{}, parked{true}, cancel{}, request{};
inline TaskHandle_t task{};
inline void loop(void*) {
    web::Owner<web::Station> owner(station,web::port);
    while(running || !owner.off()) {
        bool begin=request.exchange(false);
        if (begin && owner.off()) station.reset();
        const bool close=cancel.exchange(false) || !running;
        owner.step(station.clock(),begin,close);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    parked=true;
    vTaskSuspend(nullptr);
}
inline bool start() {
    request=false;
    cancel=false;
    running=true;
    parked=false;
    if(xTaskCreatePinnedToCore(loop,"station",6144,nullptr,2,&task,0)==pdPASS) return true;
    running=false;
    parked=true;
    return false;
}
inline void stop() {
    running=false;
    station.interrupt();
    if(task) {
        while(!parked) vTaskDelay(1);
        vTaskDelete(task);
        task=nullptr;
    }
}
inline void publish(ui::Sample sample,const runtime::Signals& signals,const runtime::Dispatch& out) {
    station.sample=unsigned(sample/runtime::block);
    if(!running || !signals.panel_ok || signals.reboot || signals.stop ||
       out.forget || out.ticket.mode==ui::Mode::Locked) {
        request=false;
        station.code=0;
        station.interrupt();
        cancel=true;
    } else if(out.setup) request=true;
}
inline void decorate(const ui::Frame& frame,ui::Text& text) {
    if(web::port.enabled) web::show_pin(frame,text,station.code.load());
}
}
