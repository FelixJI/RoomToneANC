#pragma once
#include "audio_start.h"
#include "protection.h"

namespace runtime {
// The scheduler checks readiness before dispatch, including when a reply is due.
template<class Panel>
void preflight(Signals& signals, const Guard<Panel>& guard, StartEvidence proof) {
    signals.ready = signals.ready && proof.valid(guard.snapshot().session);
}

// The original local evidence survives gate() only for requesting a muted open.
// Guard must consume this tick's keys and validate its display first.
template<class Panel, class Epoch, class Revoke>
void protect_audio(Protection<Panel>& protection, Guard<Panel>& guard, web::Port& port,
#if ROOMTONE_LAUNCHER
                   launcher::Lifecycle& lifecycle,
#endif
                   AudioStart& audio_start, StartEvidence proof, Epoch epoch, Revoke revoke,
                   Sample now, const Signals& signals, const Result* completed, Dispatch& out) {
    auto gated = signals;
#if ROOMTONE_LAUNCHER
    if (!lifecycle.view().accept_commands || !signals.path_verified) proof = {};
#endif
    // Preserve path evidence for classifying a cancelled open. Both gate()
    // and request_after_guard() independently require the full ready signal.
    if (!signals.panel_ok) proof = {};
    audio_start.gate(guard.snapshot(), proof, epoch(), gated);
    protection.tick(guard,port,
#if ROOMTONE_LAUNCHER
                    lifecycle,
#endif
                    [&] {
                        if (port.exclusive ||
                            !audio_start.request_after_guard(guard, signals, out, proof, epoch())) {
                            audio_start.cancel();
                            revoke();
                        }
                    },
                    now,gated,completed,out);
}

// Serial owner. Startup may block, so it always precedes processing timed work.
template<class Backend, class Epoch>
void service_audio(
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle& lifecycle,
#else
    web::Port& port,
#endif
    AudioStart& owner, Backend backend, Epoch epoch) {
#if ROOMTONE_LAUNCHER
    lifecycle.service_audio(owner, backend, epoch);
#else
    web::Port::Lease lease(port);
    if (!port.exclusive) owner.service(backend, epoch);
#endif
}

template<class Panel, class Protect>
bool muted_boot(Board board, const Guard<Panel>& guard, Protect protect) {
    Signals boot{{board, 1, audio::rate, 1, 1, 0}};
    Dispatch out{};
    protect(0, boot, nullptr, out);
    return out.ticket.mode == Mode::Muted && out.ticket.applied == IQ{} &&
           out.output == audio::Block{} && !guard.calibrated() && !guard.snapshot().grants;
}
}
