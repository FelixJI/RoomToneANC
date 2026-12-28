#include "sdkconfig.h"
#if !CONFIG_IDF_TARGET_ESP32S3 || !CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || CONFIG_FREERTOS_HZ != 1000
#error "Requires ESP32-S3, USB Serial/JTAG and 1 ms ticks"
#endif
#if ATOM_HUM_FLASH
#if CONFIG_APP_BUILD_TYPE_RAM || !CONFIG_ESPTOOLPY_FLASHSIZE_8MB || CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH || CONFIG_ESP_COREDUMP_ENABLE_TO_UART
#error "Screen meter requires 8 MB flash without core dumps"
#endif
#include "storage.h"
#include "display.h"
#include "app.h"
#elif !CONFIG_APP_BUILD_TYPE_PURE_RAM_APP
#error "All other probes require pure RAM"
#endif
#include "muted.h"
#include "driver/gpio.h"
#include "transport.h"
#include "session.h"
#include <cstdio>
#if ATOM_HUM
#include "hum.h"
static constexpr auto label = "ATOM HUM";
#elif ATOM_INIT_DIAG
#include "diag.h"
static constexpr auto label = "ATOM DIAG";
#else
static constexpr auto label = "ATOM MIC";
#endif

namespace {
constexpr auto key = static_cast<gpio_num_t>(bench::Board::Keyboard::button);
mic::StopLatch cancel;
void on_press(void*) { cancel.note(); }
bool level() { return gpio_get_level(key) == 0; }
bool pressed() { return cancel.active(level()); }

bool clocked(transport::Channel& rx, transport::Channel& tx, transport::Device& codec) {
    return mic::clocked(rx, tx, codec, [] { vTaskDelay(1); }, pressed);
}

using ZeroBus = mic::ZeroOnly<transport::I2s<mic::MutedBoard, clocked>>;
static ZeroBus bus;

bool configure_key() {
    gpio_config_t input{};
    input.pin_bit_mask = 1ULL << key;
    input.mode = GPIO_MODE_INPUT;
    input.pull_up_en = GPIO_PULLUP_ENABLE;
    // Single owner for the lifetime of this standalone image. No
    // device I/O or FreeRTOS calls in the falling-edge handler.
    return gpio_config(&input) == ESP_OK && gpio_install_isr_service(0) == ESP_OK &&
           gpio_set_intr_type(key, GPIO_INTR_NEGEDGE) == ESP_OK &&
           gpio_isr_handler_add(key, on_press, nullptr) == ESP_OK;
}

#if !ATOM_INIT_DIAG
struct Ticks {
    TickType_t now() const { return xTaskGetTickCount(); }
    bool delay_until(TickType_t& next, unsigned ms) const {
        return xTaskDelayUntil(&next, pdMS_TO_TICKS(ms)) == pdTRUE;
    }
};
using Wait = mic::Cadence<Ticks>;
#endif

#if ATOM_HUM_FLASH
struct Screen {
    bool show(const meter::Page& page) { return meter::show(page); }
    bool progress(unsigned i) { return meter::lcd.progress(i); }
    void blank(bool cleared) {
        // Never acquire I2C0 for the backlight with an uncertain owner.
        if (cleared) meter::light(false);
        meter::lcd.blank();
        std::puts("ATOM HUM | LCD ERROR | STOP");
    }
};

void run() {
    if (xPortGetCoreID() != 0) return;
    if (!meter::lcd.start() || !meter::light(true)) {
        meter::lcd.blank();
        std::puts("ATOM HUM | LCD INIT ERROR | OFF");
        return;
    }
    Screen screen;
    static meter::App<storage::Nvs> app;
    if (!app.start(screen, configure_key())) return;
    while (app.poll(screen, bus, cancel, level, Wait{})) vTaskDelay(pdMS_TO_TICKS(20));
}
#else
bool confirm() {
    if (!configure_key()) return false;
    bench::Button button;
    for (unsigned i = 0; i < 3000; ++i) {
        if (i % 50 == 0) {
            std::printf("%s | OFF | %s\n", label, button.phase == 1 ? "PRESS" : "RELEASE");
            std::fflush(stdout);
        }
        cancel.begin_poll();
        if (button.sample(pressed()) == bench::Result::ready) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

void run() {
    if (xPortGetCoreID() != 0 || !confirm() || pressed()) return;
#if ATOM_INIT_DIAG
    audio::Duplex<ZeroBus> port(bus);
    const bool opened = port.start();
    const bool cleared = opened ? port.reset() : port.status().digital_clear;
    for (;;) {
        diag::print(opened, cleared);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
#else
#if ATOM_HUM
    static hum::Scan scan;
    const auto report = mic::collect<hum::total, hum::settle>(bus, pressed, Wait{},
        [&](unsigned i, const audio::Block& input) { scan.add(i, input); });
    const auto result = scan.finish();
#else
    const auto report = mic::run(bus, pressed, Wait{});
#endif
    const char* status = "FAIL";
    switch (report.result) {
    case mic::Result::complete: status = "RX VARIABLE + TX ZERO + CLEARED"; break;
    case mic::Result::flat: status = "FAIL CONSTANT INPUT"; break;
    case mic::Result::aborted: status = "ABORTED"; break;
    case mic::Result::fault: break;
    case mic::Result::cleanup: status = "FAIL CLEANUP - UNPLUG USB"; break;
    }
    for (;;) {
        std::printf("%s | %s | blocks=%u reason=%u span_ppm=%u", label, status,
                    report.received, unsigned(report.reason),
                    report.high > report.low ? unsigned((report.high-report.low)*1000000) : 0u);
#if ATOM_HUM
        if (report.result == mic::Result::complete) {
            const auto& beat = result.beat;
            if (beat.detected()) {
                std::printf(" | TWO PEAKS %.2fHz %.2fHz | RISE-FALL %.2fs",
                            beat.low100/100., beat.high100/100., beat.period100/100.);
            } else {
                std::printf(" | %s", beat.uncertain ? "UNCERTAIN" : result.stable ? result.companions.label() :
                                    result.hits ? "VARIABLE" : "UNCLEAR");
                for (const auto& p : result.peaks) {
                    if (p.candidate) std::printf(" %.2fHz", double(p.frequency));
                    else std::printf(" --");
                }
                if (!result.stable) std::printf(" RECHECK");
            }
            if (result.stable)
                std::printf(" last-first=%+.1fdB", double(result.peaks[2].level_db-result.peaks[0].level_db));
        }
#endif
        std::puts("");
        std::fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
#endif
}
#endif
}

extern "C" void app_main() {
    run();
    for (;;) {
        std::printf("%s | STOP | UNPLUG USB\n", label);
        std::fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
