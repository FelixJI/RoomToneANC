#include "sdkconfig.h"
#if !CONFIG_IDF_TARGET_ESP32S3 || !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP || !CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#error "Atom probe requires ESP32-S3 pure RAM and USB Serial/JTAG"
#endif
#include "probe.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdio>

using namespace bench;
static constexpr auto key = static_cast<gpio_num_t>(Board::Keyboard::button);

static Result inspect() {
    i2c_master_bus_config_t bus{};
    bus.i2c_port = I2C_NUM_0;
    bus.sda_io_num = static_cast<gpio_num_t>(Board::sda);
    bus.scl_io_num = static_cast<gpio_num_t>(Board::scl);
    bus.clk_source = I2C_CLK_SRC_DEFAULT;
    bus.glitch_ignore_cnt = 7;
    bus.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t handle{};
    if (i2c_new_master_bus(&bus, &handle) != ESP_OK) return Result::bus;
    const auto result = check([&](int address) {
        return i2c_master_probe(handle, address, 100) == ESP_OK;
    });
    if (i2c_del_master_bus(handle) != ESP_OK) return Result::bus;
    return result;
}

extern "C" void app_main() {
    auto result = inspect();
    gpio_config_t input{};
    input.pin_bit_mask = 1ULL << key;
    input.mode = GPIO_MODE_INPUT;
    input.pull_up_en = GPIO_PULLUP_ENABLE;
    const bool key_error = result == Result::key && gpio_config(&input) != ESP_OK;
    Button button;
    // Repeat status so a monitor opened after RAM loading sees the result.
    for (unsigned tick = 0; ; ++tick) {
        if (!key_error && result == Result::key)
            result = button.sample(gpio_get_level(key) == 0);
        if (tick % 50 == 0) {
            const char* status = "FAIL BUS";
            switch (result) {
            case Result::bus: break;
            case Result::codec: status = "FAIL I2C 0x18"; break;
            case Result::expander: status = "FAIL I2C 0x43"; break;
            case Result::key:
                status = key_error ? "FAIL GPIO41" :
                    button.phase == 1 ? "I2C OK PRESS" : "I2C OK RELEASE";
                break;
            case Result::ready: status = "PASS I2C + KEY"; break;
            }
            std::printf("ATOM RAM | AUDIO OFF | %s\n", status);
            std::fflush(stdout);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
