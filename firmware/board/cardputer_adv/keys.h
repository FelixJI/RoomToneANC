#pragma once
#include "../../ui/local.h"
#include "../bus.h"
#include "board.h"
#include "fifo.h"
#include "driver/i2c_master.h"
#include <cstdint>

namespace local_idf {
// TCA8418 keyboard matrix scanner on the codec's I2C0. Raw event bytes
// (bit 7 = press) are queued in order; the protection task decodes them.
template<class Board>
class Tca8418 {
    using Keyboard = typename Board::Keyboard;
    i2c_master_bus_handle_t bus_ = nullptr;
    i2c_master_dev_handle_t dev_ = nullptr;
    static bool write(i2c_master_dev_handle_t d, std::uint8_t reg, std::uint8_t value) {
        const std::uint8_t bytes[2] = {reg, value};
        return i2c_master_transmit(d, bytes, 2, 20) == ESP_OK;
    }
    static bool read(i2c_master_dev_handle_t d, std::uint8_t reg, std::uint8_t* out, size_t n) {
        return i2c_master_transmit_receive(d, &reg, 1, out, n, 20) == ESP_OK;
    }
public:
    static constexpr bool button = false;
    bool start() {
        bus_ = shared_bus::I2c<Board>::acquire();
        if (!bus_) return false;
        i2c_device_config_t cfg{};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = Keyboard::address;
        cfg.scl_speed_hz = 100000;
        if (i2c_master_bus_add_device(bus_, &cfg, &dev_) != ESP_OK) { stop(); return false; }
        return true;
    }
    // Key event mode, read back; pending events discarded before any resync.
    bool self_test() {
        std::uint8_t cfg = 0;
        // Seven rows and eight columns. Clear old overflow before draining.
        return write(dev_, 0x1d, 0x7f) && write(dev_, 0x1e, 0xff) &&
               write(dev_, 0x1f, 0) && write(dev_, 0x02, 0x09) &&
               write(dev_, 0x01, 0x01) && read(dev_, 0x01, &cfg, 1) && cfg == 0x01 && drain(nullptr, 0);
    }
    bool drain(ui::local::Keys* keys, ui::local::Stamp stamp) {
        std::uint8_t status = 0;
        if (!read(dev_, 0x02, &status, 1) || (status & 8) || !read(dev_, 0x03, &status, 1)) return false;
        const unsigned count = status & 0x0f;
        if (!count) return true;
        if (count > 10) return false;
        for (unsigned i = 0; i < count; ++i) {
            std::uint8_t event{};
            if (!read(dev_, 0x04, &event, 1)) return false;
            const unsigned code = event & 127;
            if (!code || code > 68 || (code - 1) % 10 >= 8) return false;
            if (keys && !keys->push(event, stamp)) return false;
        }
        return read(dev_, 0x02, &status, 1) && !(status & 8) && write(dev_, 0x02, 1);
    }
    bool level() const { return true; }
    cardputer_adv::Fifo fifo() {
        return cardputer_adv::recheck([this](std::uint8_t reg, std::uint8_t& value) {
            return read(dev_, reg, &value, 1);
        });
    }
    bool stop() {
        bool ok = !dev_ || i2c_master_bus_rm_device(dev_)==ESP_OK;
#if ROOMTONE_LAUNCHER
        // Retain the lease on failure. Standalone keeps its existing
        // best-effort teardown even when device removal fails.
        if (!ok) return false;
#endif
        dev_ = nullptr;
        if (bus_ && !shared_bus::I2c<Board>::release(bus_)) ok=false;
        bus_ = nullptr;
        return ok;
    }
};
}
