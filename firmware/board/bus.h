#pragma once
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace shared_bus {
// The one I2C0 bus of a board, shared by the codec transport and the panel
// keyboard. First acquire creates it, last release deletes it; every holder
// removes its own devices first. Never call i2c_new_master_bus elsewhere.
template<class Board>
class I2c {
    static i2c_master_bus_handle_t bus_;
    static SemaphoreHandle_t mutex_;
    static StaticSemaphore_t storage_;
    static unsigned holders_;
    static portMUX_TYPE spin_;
public:
    static i2c_master_bus_handle_t acquire() {
        taskENTER_CRITICAL(&spin_);
        if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&storage_);
        taskEXIT_CRITICAL(&spin_);
        if (!mutex_) return nullptr;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (!bus_) {
            i2c_master_bus_config_t cfg{};
            cfg.i2c_port = I2C_NUM_0;
            cfg.sda_io_num = gpio_num_t(Board::sda);
            cfg.scl_io_num = gpio_num_t(Board::scl);
            cfg.clk_source = I2C_CLK_SRC_DEFAULT;
            cfg.glitch_ignore_cnt = 7;
            cfg.flags.enable_internal_pullup = true;
            if (i2c_new_master_bus(&cfg, &bus_) != ESP_OK) bus_ = nullptr;
        }
        const i2c_master_bus_handle_t handle = bus_;
        if (handle) ++holders_;
        xSemaphoreGive(mutex_);
        return handle;
    }
    // False when the bus could not be deleted (a device is still attached);
    // the bus then stays alive for the next holder.
    static bool release(i2c_master_bus_handle_t handle) {
        if (!mutex_) return false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        bool ok = handle && handle == bus_ && holders_;
        if (ok && --holders_ == 0) {
            ok = i2c_del_master_bus(bus_) == ESP_OK;
            if (ok) bus_ = nullptr; else ++holders_;
        }
        xSemaphoreGive(mutex_);
        return ok;
    }
};
template<class Board> i2c_master_bus_handle_t I2c<Board>::bus_ = nullptr;
template<class Board> SemaphoreHandle_t I2c<Board>::mutex_ = nullptr;
template<class Board> StaticSemaphore_t I2c<Board>::storage_ = {};
template<class Board> unsigned I2c<Board>::holders_ = 0;
template<class B> portMUX_TYPE I2c<B>::spin_ = portMUX_INITIALIZER_UNLOCKED;
}  // namespace shared_bus
