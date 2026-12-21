#pragma once
#include "../../ui/local.h"
#include "atoms3r.h"
#include "driver/gpio.h"

namespace local_idf {
// AtomS3R user button on GPIO41, idle high. Nothing to self-test beyond
// configuring the input, so trust comes from the protection task's own
// poll heartbeat rather than from this driver.
template<class Board>
class Button {
    using Keyboard = typename Board::Keyboard;
public:
    static constexpr bool button = true;
    bool start() {
        gpio_config_t cfg{};
        cfg.pin_bit_mask = 1ULL << Keyboard::button;
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en = GPIO_PULLUP_ENABLE;
        cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
        return gpio_config(&cfg) == ESP_OK;
    }
    bool self_test() const { return true; }
    bool drain(ui::local::Keys*, ui::local::Stamp) { return true; }
    bool level() const { return gpio_get_level(gpio_num_t(Keyboard::button)) != 0; }
    void stop() {}
};
}
