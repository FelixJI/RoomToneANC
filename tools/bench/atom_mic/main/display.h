#pragma once
#include "meter.h"
#include "transport.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"

namespace meter {
// Isolated, fixed AtomS3R V1B / ST7735 bench profile. No main firmware
// profile is enabled here. The SPI peripheral is owned until power-off.
class Panel {
    using Display = bench::Board::Display;
    spi_device_handle_t spi_{};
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
        static_assert(Display::width == 128 && Display::height == 128);
        gpio_config_t cfg{};
        cfg.pin_bit_mask = (1ULL << Display::dc) | (1ULL << Display::reset);
        cfg.mode = GPIO_MODE_OUTPUT;
        if (gpio_config(&cfg) != ESP_OK || !pin(Display::reset, false)) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
        if (!pin(Display::reset, true)) return false;
        vTaskDelay(pdMS_TO_TICKS(120));
        spi_bus_config_t bus{};
        bus.mosi_io_num = Display::mosi;
        bus.sclk_io_num = Display::sclk;
        bus.miso_io_num = bus.quadwp_io_num = bus.quadhd_io_num = -1;
        if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED) != ESP_OK) return false;
        spi_device_interface_config_t dev{};
        dev.clock_speed_hz = Display::hz;
        dev.spics_io_num = Display::cs;
        dev.queue_size = 1;
        if (spi_bus_add_device(SPI2_HOST, &dev, &spi_) != ESP_OK || !command(0x11)) return false;
        vTaskDelay(pdMS_TO_TICKS(120));
        const std::uint8_t format = 0x05;
        const std::uint8_t orientation = 0xdc;
        if (!command(0x21)) return false;
        return command(0x3a) && send(true, &format, 1) && command(0x36) &&
               send(true, &orientation, 1) && command(0x29);
    }
    // Each segment is a single 60-byte SPI data transfer on the meter.
    bool progress(unsigned segment) {
        if (segment >= steps) return false;
        const unsigned left = 5 + 14*segment;
        static_assert(3 + (steps-1)*14 + 10 <= Display::width);
        std::uint16_t pixels[30];
        for (auto& pixel : pixels) pixel = 0xff07;
        return window(0x2a, left, left+9) && window(0x2b, 89, 91) &&
               command(0x2c) && send(true, pixels, sizeof pixels);
    }
    bool line(unsigned y, const std::uint16_t* pixels, unsigned width) {
        constexpr unsigned x0 = 2, y0 = 3;
        return y < Display::height && width == Display::width &&
               window(0x2a, x0, x0+width-1) && window(0x2b, y0+y, y0+y) &&
               command(0x2c) && send(true, pixels, 2 * width);
    }
    void blank() {
        if (spi_) command(0x28);
    }
};

inline Panel lcd;
struct InternalPins { static constexpr int sda = 45, scl = 0; };

// Access LP5562 only when the shared I2C0 has no external codec owner.
inline bool light(bool on) {
    using Bus = shared_bus::I2c<InternalPins>;
    auto handle = Bus::acquire();
    if (!handle) return false;
    transport::Device chip;
    bool ok = chip.attach(handle, 0x30);
    if (ok && on) {
        ok = chip.write(0, 0x40);
        vTaskDelay(pdMS_TO_TICKS(2));
        ok = ok && chip.set(8, 1) && chip.set(0x70, 0);
    }
    ok = ok && chip.set(0x0e, on ? 100 : 0);
    if (!chip.detach()) return false;
    return Bus::release(handle) && ok;
}

inline bool show(const Page& page) {
    return page.paint([](unsigned y, const std::uint16_t* line, unsigned width) {
        return lcd.line(y, line, width);
    });
}
}
