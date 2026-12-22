#pragma once
#include "../ui/font5x7.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace local_idf {
// ST7789V2 and ST7735 share these DCS commands. Orientation, offsets and
// backlight must be verified per panel before enabling its board profile.
template<class Display>
class Lcd {
    spi_device_handle_t spi_{};
    bool owned_{};
    static bool pin(int gpio, bool high) {
        return gpio_set_level(gpio_num_t(gpio), high) == ESP_OK;
    }
    bool send(bool data, const void* bytes, unsigned count) {
        if (!pin(Display::dc, data)) return false;
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        while (count) {
            const unsigned chunk = count > 64 ? 64 : count;
            spi_transaction_t tx{};
            tx.length = 8 * chunk;
            tx.tx_buffer = p;
            if (spi_device_polling_transmit(spi_, &tx) != ESP_OK) return false;
            p += chunk;
            count -= chunk;
        }
        return true;
    }
    bool command(std::uint8_t cmd) { return send(false, &cmd, 1); }
    bool window(std::uint8_t cmd, unsigned start, unsigned end) {
        const std::uint8_t range[] = {std::uint8_t(start >> 8), std::uint8_t(start),
                                      std::uint8_t(end >> 8), std::uint8_t(end)};
        return command(cmd) && send(true, range, sizeof range);
    }
public:
    bool start() {
        if (!Display::verified) return false;
        gpio_config_t cfg{};
        cfg.pin_bit_mask = (1ULL << Display::dc) | (1ULL << Display::reset);
        if constexpr (Display::backlight >= 0) cfg.pin_bit_mask |= 1ULL << Display::backlight;
        cfg.mode = GPIO_MODE_OUTPUT;
        if (gpio_config(&cfg) != ESP_OK || !backlight(false) || !pin(Display::reset, false)) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
        if (!pin(Display::reset, true)) return false;
        vTaskDelay(pdMS_TO_TICKS(120));
        spi_bus_config_t bus{};
        bus.mosi_io_num = Display::mosi;
        bus.sclk_io_num = Display::sclk;
        bus.miso_io_num = bus.quadwp_io_num = bus.quadhd_io_num = -1;
        if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED) != ESP_OK) return false;
        owned_ = true;
        spi_device_interface_config_t dev{};
        dev.clock_speed_hz = Display::hz;
        dev.spics_io_num = Display::cs;
        dev.queue_size = 1;
        if (spi_bus_add_device(SPI2_HOST, &dev, &spi_) != ESP_OK || !command(0x11)) return false;
        vTaskDelay(pdMS_TO_TICKS(120));
        const std::uint8_t format = Display::width == 240 ? 0x55 : 0x05;
        const std::uint8_t orientation = Display::width == 240 ? 0x60 : 0;
        return command(0x3a) && send(true, &format, 1) && command(0x36) &&
               send(true, &orientation, 1) && command(0x29);
    }
    bool paint(const char* text) {
        return ui::raster(text, Display::width, Display::height,
            [&](unsigned y, const std::uint16_t* pixels, unsigned width) {
                return window(0x2a, 0, width - 1) && window(0x2b, y, y) &&
                       command(0x2c) && send(true, pixels, 2 * width);
            });
    }
    bool backlight(bool on) {
        if constexpr (Display::backlight >= 0) return pin(Display::backlight, on);
        return !on; // LP5562 route is unverified
    }
    bool stop() {
        bool ok = !spi_ || spi_bus_remove_device(spi_) == ESP_OK;
        if (owned_ && spi_bus_free(SPI2_HOST) != ESP_OK) ok=false;
        if (Display::verified && !backlight(false)) ok=false;
        return ok;
    }
};
}
