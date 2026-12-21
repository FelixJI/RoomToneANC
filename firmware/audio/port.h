#pragma once
#include "duplex.h"

namespace audio {
enum class Action { start, tick, reset };

struct Snapshot {
    audio::Status status;
    const audio::Frame* frame;  // Borrowed until the next call by the owner.
};

// One task only. Call start explicitly, tick once per block and reset on
// withdrawal. Do not start after a fault without an explicit manual reset.
template<class Bus>
bool run_muted(Duplex<Bus>& port, Action action, Snapshot& result) {
    bool ok = false;
    switch (action) {
        case Action::start: ok = port.start(); break;
        case Action::tick:  ok = port.tick(); break;
        case Action::reset: ok = port.reset(); break;
    }
    result = {port.status(), &port.frame()};
    return ok;
}

// Integrated path only. `permit` and `offer` are the protection owner's value
// copies for the ticket being served. start() binds permit.session; tick()
// re-checks session, time, epoch and deadline against the frame read in the
// same call and writes zero or locks on any mismatch.
template<class Bus>
bool run_output(Duplex<Bus>& port, Action action, const Permit& permit, const Block& offer,
                Snapshot& result) {
    bool ok = false;
    switch (action) {
        case Action::start: ok = port.start(permit.session); break;
        case Action::tick:  ok = port.tick(permit, offer); break;
        case Action::reset: ok = port.reset(); break;
    }
    result = {port.status(), &port.frame()};
    return ok;
}
}  // namespace audio
