#include "cardputer_adv/board.h"
#include "transport.h"

#ifndef CONFIG_ESP_CONSOLE_NONE
#error "Cardputer ADV uses GPIO43 for LRCK. Disable the UART console."
#endif

namespace cardputer_adv {
extern "C" bool cardputer_adv_run_muted(audio::Action action, audio::Snapshot& result) {
    return transport::step<Board>(action, result);
}
extern "C" bool cardputer_adv_run_output(audio::Action action, const audio::Permit& permit,
                                         const audio::Block& offer, audio::Snapshot& result) {
    return transport::step_output<Board>(action, permit, offer, result);
}
extern "C" void cardputer_adv_revoke_output() { transport::revoke_output<Board>(); }
extern "C" std::uint64_t cardputer_adv_output_epoch() { return transport::output_epoch<Board>(); }
}  // namespace cardputer_adv
