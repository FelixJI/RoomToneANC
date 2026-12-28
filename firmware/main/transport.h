#pragma once
#include "port.h"
#include "es8311.h"
#include "bus.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_timer.h"
#include "esp_ipc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>

namespace transport {
using audio::Reason;

struct Device {
    i2c_master_dev_handle_t handle{};

    bool attach(i2c_master_bus_handle_t bus, int address) {
        i2c_device_config_t cfg{};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = address;
        cfg.scl_speed_hz = 100000;
        return i2c_master_bus_add_device(bus, &cfg, &handle) == ESP_OK;
    }

    bool write(uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(handle, data, sizeof(data), 20) == ESP_OK;
    }

    bool read(uint8_t reg, uint8_t& actual) {
        return i2c_master_transmit_receive(handle, &reg, 1, &actual, 1, 20) == ESP_OK;
    }

    bool set(uint8_t reg, uint8_t value) {
        uint8_t actual{};
        return write(reg, value) && read(reg, actual) && actual == value;
    }

    void wait_reset() { vTaskDelay(pdMS_TO_TICKS(20) + 1); }

    bool detach() {
        if (handle && i2c_master_bus_rm_device(handle) != ESP_OK) return false;
        handle = nullptr;
        return true;
    }
};

struct Channel {
    i2s_chan_handle_t handle{};
    bool enabled{};

    bool enable() {
        enabled = i2s_channel_enable(handle) == ESP_OK;
        return enabled;
    }

    bool disable() {
        if (enabled && i2s_channel_disable(handle) != ESP_OK) return false;
        enabled = false;
        return true;
    }

    bool destroy() {
        if (handle && i2s_del_channel(handle) != ESP_OK) return false;
        handle = nullptr;
        return true;
    }
};

// A separate bench target can qualify VMID with the clocks running.
// Existing boards always use the original, strict readback.
template<class Board, bool (*start_channels)(Channel&, Channel&, Device&) = es8311::start>
class I2s {
    static constexpr unsigned descriptors = 3;
    // FreeRTOS runs at 1 kHz. Every blocking transfer must stay well inside
    // one 8 ms protection period so a stall is detected, not waited out.
    static constexpr unsigned transfer_ms = 2;
    using Stereo = std::array<int32_t, audio::Block{}.size() * 2>;
    Stereo raw_{}, play_{};
    audio::Block input_{};
    Channel tx_, rx_;
    i2c_master_bus_handle_t bus_{};
    Device amp_, codec_;
    uint64_t generation_{}, sequence_{};
    static_assert(std::atomic<bool>::is_always_lock_free);
    std::atomic<bool> overflow_{false};

    static bool overflow(i2s_chan_handle_t, i2s_event_data_t*, void* context) {
        static_cast<I2s*>(context)->overflow_.store(true);
        return false;
    }

    bool prepare_codec() {
        // Shared I2C0: the panel keyboard holds the same bus (board/bus.h).
        bus_ = shared_bus::I2c<Board>::acquire();
        return bus_ && Board::prepare(bus_, amp_, codec_);
    }

    Reason transfer(esp_err_t result, size_t bytes) const {
        if (overflow_.load()) return Reason::gap;
        if (result == ESP_ERR_TIMEOUT) return Reason::timeout;
        if (result != ESP_OK || bytes != sizeof(Stereo)) return Reason::disconnected;
        return Reason::none;
    }

public:
    bool open(uint64_t generation) {
        if (!prepare_codec()) return false;
        i2s_chan_config_t config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
        config.dma_desc_num = descriptors;
        config.dma_frame_num = input_.size();
        config.auto_clear_after_cb = true;
        if (i2s_new_channel(&config, &tx_.handle, &rx_.handle) != ESP_OK) return false;
        i2s_std_config_t format{};
        format.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(audio::rate);
        format.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
        format.gpio_cfg.mclk = I2S_GPIO_UNUSED;
        format.gpio_cfg.bclk = gpio_num_t(Board::bck);
        format.gpio_cfg.ws = gpio_num_t(Board::ws);
        format.gpio_cfg.dout = gpio_num_t(Board::dout);
        format.gpio_cfg.din = gpio_num_t(Board::din);
        if (i2s_channel_init_std_mode(tx_.handle, &format) != ESP_OK ||
            i2s_channel_init_std_mode(rx_.handle, &format) != ESP_OK) return false;

        i2s_event_callbacks_t callbacks{};
        callbacks.on_recv_q_ovf = overflow;
        callbacks.on_send_q_ovf = overflow;
        if (i2s_channel_register_event_callback(rx_.handle, &callbacks, this) != ESP_OK ||
            i2s_channel_register_event_callback(tx_.handle, &callbacks, this) != ESP_OK)
            return false;

        generation_ = generation;
        sequence_ = 0;
        overflow_.store(false);
        if (!start_channels(rx_, tx_, codec_)) return false;
        // Prime the RX ring with one block so every later read can use the
        // short timeout. The TX ring is zero-filled and stays silent meanwhile.
        vTaskDelay(pdMS_TO_TICKS(audio::period_us / 1000) + 1);
        return true;
    }

    audio::Completion read() {
        size_t bytes{};
        const auto result = i2s_channel_read(rx_.handle, raw_.data(), sizeof(raw_), &bytes, transfer_ms);
        const auto error = transfer(result, bytes);
        if (error != Reason::none) return {generation_, sequence_, nullptr, error};
        for (size_t i = 0; i < input_.size(); ++i)
            input_[i] = raw_[2 * i] / 2147483648.0f;
        return {generation_, sequence_++, &input_, Reason::none};
    }

    // Both scheduler tasks are pinned to core zero. Keep interrupts enabled;
    // defer local task switches only across the final check and zero-timeout
    // copy. No waiting for a DMA descriptor, RX, DSP, or another core.
    bool enter() {
        if (xPortGetCoreID() != 0) return false;
        vTaskSuspendAll();
        return true;
    }
    void leave() { xTaskResumeAll(); }
    bool overflowed() const { return overflow_.load(); }
    Reason write_checked(const audio::Block& block, const audio::Permit* permit,
                         const std::atomic<unsigned>& epoch) {
        audio::stereo(block, play_);
        const auto result = audio::submit_current(*this, permit, epoch, [&] {
            size_t bytes{};
            const auto err = i2s_channel_write(tx_.handle, play_.data(), sizeof(play_), &bytes, 0);
            return transfer(err, bytes);
        });
        play_.fill(0);
        return result;
    }

    // Guard clock for the pre-commit deadline check.
    std::uint64_t now() const { return esp_timer_get_time(); }

    void release(const audio::Block*) {
        input_.fill(0);
        raw_.fill(0);
    }

    bool disable() {
        const bool stopped = tx_.disable();
        return rx_.disable() && stopped;
    }

    bool clear() {
        input_.fill(0);
        raw_.fill(0);
        // Destroy queues and DMA descriptors. Never re-enable an old ring.
        const bool tx_clear = tx_.destroy();
        const bool rx_clear = rx_.destroy();
        const bool codec_clear = codec_.detach();
        const bool amp_clear = amp_.detach();
        if (!codec_clear || !amp_clear) return false;
        if (bus_ && !shared_bus::I2c<Board>::release(bus_)) return false;
        bus_ = nullptr;
        return tx_clear && rx_clear;
    }
};

// One bus and one port per board for the whole process. The serial owner
// alone calls step/step_output; the protection owner alone calls revoke_output.
template<class Board>
struct Port {
    I2s<Board> bus;
    audio::Duplex<I2s<Board>> duplex{bus};
    static Port& instance() {
        static Port port;
        return port;
    }
};

template<class Board>
bool step(audio::Action action, audio::Snapshot& result) {
    auto& port = Port<Board>::instance();
    return audio::run_muted(port.duplex, action, result);
}

// The protection task is always local. A lifecycle owner on the other core
// must serialize its withdrawal with the same task-level commit boundary.
template<class Board>
void revoke_output() {
    auto withdraw = [](void*) { Port<Board>::instance().duplex.revoke(); };
#if !CONFIG_FREERTOS_UNICORE
    if (xPortGetCoreID() != 0) {
        ESP_ERROR_CHECK(esp_ipc_call_blocking(0, withdraw, nullptr));
        return;
    }
#endif
    withdraw(nullptr);
}

// Protection owner reads the generation when it issues a permit.
template<class Board>
std::uint64_t output_epoch() {
    return Port<Board>::instance().duplex.epoch();
}

template<class Board>
bool step_output(audio::Action action, const audio::Permit& permit, const audio::Block& offer,
                 audio::Snapshot& result) {
    auto& port = Port<Board>::instance();
    return audio::run_output(port.duplex, action, permit, offer, result);
}
}  // namespace transport
