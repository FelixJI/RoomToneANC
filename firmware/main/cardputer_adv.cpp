#include "cardputer_adv/board.h"
#include "transport.h"

#ifndef CONFIG_ESP_CONSOLE_NONE
#error "Cardputer ADV uses GPIO43 for LRCK. Disable the UART console."
#endif

namespace cardputer_adv {
extern "C" bool cardputer_adv_run_muted(audio::Action action, audio::Snapshot& result) {
    return transport::step<Board>(action, result);
}
}  // namespace cardputer_adv
