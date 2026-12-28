#include "diag.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include <cstdio>

namespace {
diag::Trace trace;
i2s_chan_handle_t tx{};
// The transport serially attaches and programs the expander, then the codec.
i2c_master_dev_handle_t device{};
int address = -1;
}

// Observe the actual IDF calls without adding transactions or logging while live.
extern "C" {
decltype(i2c_new_master_bus) __real_i2c_new_master_bus;
decltype(i2c_master_bus_add_device) __real_i2c_master_bus_add_device;
decltype(i2c_master_transmit) __real_i2c_master_transmit;
decltype(i2c_master_transmit_receive) __real_i2c_master_transmit_receive;
decltype(i2s_new_channel) __real_i2s_new_channel;
decltype(i2s_channel_init_std_mode) __real_i2s_channel_init_std_mode;
decltype(i2s_channel_register_event_callback) __real_i2s_channel_register_event_callback;
decltype(i2s_channel_enable) __real_i2s_channel_enable;

esp_err_t __wrap_i2c_new_master_bus(const i2c_master_bus_config_t* cfg, i2c_master_bus_handle_t* out) {
    return trace.record("I2C_BUS", __real_i2c_new_master_bus(cfg, out));
}
esp_err_t __wrap_i2c_master_bus_add_device(i2c_master_bus_handle_t bus,
        const i2c_device_config_t* cfg, i2c_master_dev_handle_t* out) {
    auto err = __real_i2c_master_bus_add_device(bus, cfg, out);
    address = cfg->device_address;
    if (err == ESP_OK) device = *out;
    return trace.record("I2C_ATTACH", err, address);
}
esp_err_t __wrap_i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t* data,
                                     size_t n, int timeout) {
    auto err = __real_i2c_master_transmit(dev, data, n, timeout);
    return trace.record("I2C_WRITE", err, dev == device ? address : -1,
                        n == 2 ? data[0] : -1, n == 2 ? data[1] : -1);
}
esp_err_t __wrap_i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t* data,
        size_t n, uint8_t* read, size_t size, int timeout) {
    auto err = __real_i2c_master_transmit_receive(dev, data, n, read, size, timeout);
    return trace.record("I2C_READ", err, dev == device ? address : -1,
                        n == 1 ? data[0] : -1, trace.expected,
                        err == ESP_OK && size == 1 ? read[0] : -1);
}
esp_err_t __wrap_i2s_new_channel(const i2s_chan_config_t* cfg, i2s_chan_handle_t* send,
                                 i2s_chan_handle_t* receive) {
    auto err = __real_i2s_new_channel(cfg, send, receive);
    if (err == ESP_OK && send) tx = *send;
    return trace.record("I2S_NEW", err);
}
esp_err_t __wrap_i2s_channel_init_std_mode(i2s_chan_handle_t ch, const i2s_std_config_t* cfg) {
    return trace.record(ch == tx ? "TX_FORMAT" : "RX_FORMAT", __real_i2s_channel_init_std_mode(ch, cfg));
}
esp_err_t __wrap_i2s_channel_register_event_callback(i2s_chan_handle_t ch,
        const i2s_event_callbacks_t* cb, void* arg) {
    return trace.record(ch == tx ? "TX_CALLBACK" : "RX_CALLBACK",
                        __real_i2s_channel_register_event_callback(ch, cb, arg));
}
esp_err_t __wrap_i2s_channel_enable(i2s_chan_handle_t ch) {
    auto err = __real_i2s_channel_enable(ch);
    if (ch == tx && err == ESP_OK) trace.clocked = true;
    return trace.record(ch == tx ? "TX_ENABLE" : "RX_ENABLE", err);
}
}

void diag::print(bool opened, bool cleared) {
    const char* stage = trace.failure ? trace.failure : opened ? "OPEN_OK" : "UNTRACED_OPEN_FAILURE";
    std::printf("ATOM DIAG | %s | step=%u tx_enabled=%d err=%d (%s)", stage,
                trace.step, trace.clocked, trace.error, esp_err_to_name(trace.error));
    if (trace.address >= 0) std::printf(" addr=0x%02X", unsigned(trace.address));
    if (trace.reg >= 0) std::printf(" reg=0x%02X", unsigned(trace.reg));
    if (trace.expected >= 0) std::printf(" expected=0x%02X", unsigned(trace.expected));
    if (trace.actual >= 0) std::printf(" actual=0x%02X", unsigned(trace.actual));
    std::printf(" vmid_polls=%u", trace.vmid_polls);
    std::printf(" | %s\n", cleared ? "CLEARED" : "FAIL CLEANUP - UNPLUG USB");
    std::fflush(stdout);
}
