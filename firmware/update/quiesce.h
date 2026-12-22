#pragma once
#include "../web/service.h"
#include <new>

namespace update {
// The serial owner performs its last reset before parking. The protection
// task stays alive to observe Stop, panel faults and link loss.
template<class Backend>
bool drain(web::Port& port, runtime::Worker& worker, Backend backend) {
    if (!port.exclusive || port.users.load()) return false;
    worker.~Worker();
    new (&worker) runtime::Worker{};
    audio::Snapshot snap{};
    return backend(audio::Action::reset,snap) && !snap.status.running && snap.status.digital_clear &&
           snap.frame && snap.frame->input==audio::Block{} && snap.frame->output==audio::Block{};
}

// One upload per boot. A timeout never authorizes deletion of a live task.
template<class Join>
bool acquire(web::Port& port, Join join) {
    return port.exclusive && port.enabled && join() && !port.users.load() && port.enabled;
}
}
