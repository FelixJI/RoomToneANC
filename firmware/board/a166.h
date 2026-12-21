#pragma once
#include "port.h"

namespace atoms3r {
using audio::Action;
using audio::Snapshot;
extern "C" bool a166_run_muted(Action action, Snapshot& result);
}  // namespace atoms3r
