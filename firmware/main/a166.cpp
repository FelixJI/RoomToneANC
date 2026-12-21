#include "a166.h"
#include "atoms3r.h"
#include "transport.h"

namespace atoms3r {
extern "C" bool a166_run_muted(Action action, Snapshot& result) {
    return transport::step<Board>(action, result);
}
}  // namespace atoms3r
