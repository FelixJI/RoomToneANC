#pragma once
#include "../web/service.h"
#if ROOMTONE_LAUNCHER
#include "launcher.h"
#endif

namespace runtime {
// Same order for physical and virtual owners. Only the protection task
// touches the guard and the release edge following Atom confirmation.
template<class Panel>
struct Protection {
#if ROOMTONE_STANDALONE
    bool atom_released{};
#endif
    template<class Revoke>
    void tick(Guard<Panel>& guard, web::Port& port,
#if ROOMTONE_LAUNCHER
              launcher::Lifecycle& lifecycle,
#endif
              Revoke revoke, ui::Sample now, const Signals& signals,
              const Result* completed, Dispatch& out) {
#if ROOMTONE_LAUNCHER
        if (lifecycle.view().revoke) port.shutdown();
#endif
#if ROOMTONE_STANDALONE
        if (port.exclusive) {
            revoke();
            guard.maintenance_frame(now,port.notice(),out);
            if (signals.high) atom_released=true;
            if (signals.stop || signals.reboot || signals.command==runtime::Command::Stop ||
                !signals.panel_ok || signals.failure!=audio::Reason::none ||
                (std::is_same_v<Panel,ui::Atom> ? atom_released && !signals.high : signals.key==129))
                port.shutdown();
            return;
        }
#endif
        auto incoming = signals;
        port.receive(now, incoming);
#if ROOMTONE_LAUNCHER
        lifecycle.tick(guard, now, incoming, completed, out);
        if (lifecycle.view().revoke) port.shutdown();
#else
        guard.tick(now, incoming, completed, out);
#endif
        // Atomic revocation: any permit tied to a frame still being read is withdrawn
        // before the serial owner can commit it. Only protection states revoke; a
        // normal zero-output transition keeps the port running.
        if (out.ticket.mode == ui::Mode::Locked || out.ticket.mode == ui::Mode::Muted) revoke();
        port.publish(now, guard, out);
    }
};

inline bool close_station(const Signals& signals,const Dispatch& out) {
    return !signals.panel_ok || signals.reboot || signals.stop || out.forget ||
           out.ticket.mode==ui::Mode::Locked;
}
}
