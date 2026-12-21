#include "atoms3r.h"
#include "a166.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>

namespace {
using namespace atoms3r;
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

    bool set(uint8_t reg, uint8_t value) {
        uint8_t actual{};
        return write(reg, value) &&
               i2c_master_transmit_receive(handle, &reg, 1, &actual, 1, 20) == ESP_OK &&
               actual == value;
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

class A166 {
    static constexpr unsigned descriptors = 3;
    using Stereo = std::array<int32_t, audio::Block{}.size() * 2>;
    static constexpr Stereo silence{};
    Stereo raw_{};
    audio::Block input_{};
    Channel tx_, rx_;
    i2c_master_bus_handle_t bus_{};
    Device amp_, codec_;
    uint64_t generation_{}, sequence_{};
    static_assert(std::atomic<bool>::is_always_lock_free);
    std::atomic<bool> overflow_{false};

    static bool overflow(i2s_chan_handle_t, i2s_event_data_t*, void* context) {
        static_cast<A166*>(context)->overflow_.store(true);
        return false;
    }

    bool prepare_codec() {
        i2c_master_bus_config_t cfg{};
        cfg.i2c_port = I2C_NUM_0;
        cfg.sda_io_num = gpio_num_t(sda);
        cfg.scl_io_num = gpio_num_t(scl);
        cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        cfg.glitch_ignore_cnt = 7;
        cfg.flags.enable_internal_pullup = true;
        return i2c_new_master_bus(&cfg, &bus_) == ESP_OK &&
               amp_.attach(bus_, expander_address) && mute_amp(amp_) &&
               codec_.attach(bus_, codec_address) && configure_adc(codec_);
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
        format.gpio_cfg.bclk = gpio_num_t(bck);
        format.gpio_cfg.ws = gpio_num_t(ws);
        format.gpio_cfg.dout = gpio_num_t(dout);
        format.gpio_cfg.din = gpio_num_t(din);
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
        // Fresh zero-allocated TX ring. Arm the receiver before starting BCLK.
        return rx_.enable() && tx_.enable();
    }

    audio::Completion read() {
        size_t bytes{};
        const auto result = i2s_channel_read(rx_.handle, raw_.data(), sizeof(raw_), &bytes, 16);
        const auto error = transfer(result, bytes);
        if (error != Reason::none) return {generation_, sequence_, nullptr, error};
        for (size_t i = 0; i < input_.size(); ++i)
            input_[i] = raw_[2 * i] / 2147483648.0f;
        return {generation_, sequence_++, &input_, Reason::none};
    }

    Reason write(const audio::Block& block) {
        for (float sample : block)
            if (sample != 0) return Reason::invalid;
        size_t bytes{};
        const auto result = i2s_channel_write(tx_.handle, silence.data(), sizeof(silence), &bytes, 16);
        return transfer(result, bytes);
    }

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
        if (bus_ && i2c_del_master_bus(bus_) != ESP_OK) return false;
        bus_ = nullptr;
        return tx_clear && rx_clear;
    }
};
}  // namespace

namespace atoms3r {
extern "C" bool a166_run_muted(Action action, Snapshot& result) {
    static A166 board;
    static audio::Duplex<A166> port(board);
    bool ok = false;
    switch (action) {
        case Action::start: ok = port.start(); break;
        case Action::tick:  ok = port.tick(); break;
        case Action::reset: ok = port.reset(); break;
    }
    result = {port.status(), &port.frame()};
    return ok;
}
}  // namespace atoms3r
