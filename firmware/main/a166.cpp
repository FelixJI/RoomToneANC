#include "a166.h"
#include "atoms3r.h"
#include "transport.h"

namespace atoms3r {
extern "C" bool a166_run_muted(Action action, Snapshot& result) {
    return transport::step<Board>(action, result);
}
extern "C" bool a166_run_output(Action action, const audio::Permit& permit, const audio::Block& offer,
                                Snapshot& result) {
    return transport::step_output<Board>(action, permit, offer, result);
}
extern "C" void a166_revoke_output() { transport::revoke_output<Board>(); }
extern "C" std::uint64_t a166_output_epoch() { return transport::output_epoch<Board>(); }
}  // namespace atoms3r
