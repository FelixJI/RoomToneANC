#pragma once
#include "duplex.h"

namespace atoms3r {
enum class Action { start, tick, reset };

struct Snapshot {
    audio::Status status;
    const audio::Frame* frame;  // Borrowed until the next call by the owner.
};

// One task only. Call start explicitly, tick once per block and reset on
// withdrawal. Do not start after a fault without an explicit manual reset.
// C linkage keeps a stable symbol for the linker and offline map check.
extern "C" bool a166_run_muted(Action action, Snapshot& result);
}  // namespace atoms3r
