#pragma once
// Local panel glue for the integrated path (#46): a keyboard task and a
// display task feed ui::local; the protection task is the only consumer.
// Nothing runs unless ROOMTONE_LOCAL_IO=1 and the board's pin table is
// verified. Without it the Signals defaults are left untouched.
#include "../runtime/runtime.h"
#include "../ui/local.h"
#include "network.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>
#include <new>
#if ROOMTONE_cardputer_adv
#include "cardputer_adv/board.h"
#include "cardputer_adv/keys.h"
#include "diagnostic.h"

#else
#include "atoms3r.h"
#include "atoms3r_keys.h"
#endif
#include "../board/screen.h"

#ifndef ROOMTONE_LOCAL_IO
#define ROOMTONE_LOCAL_IO 0
#endif

namespace local {
#if ROOMTONE_cardputer_adv
using Board = cardputer_adv::Board;
using Keys = local_idf::Tca8418<Board>;

#else
using Board = atoms3r::Board;
using Keys = local_idf::Button<Board>;

#endif
using Lcd = local_idf::Lcd<Board::Display>;
constexpr bool keyboard_on = ROOMTONE_LOCAL_IO && Board::Keyboard::verified;
constexpr bool display_on = ROOMTONE_LOCAL_IO && Board::Display::verified;

inline ui::local::Exchange exchange;
inline ui::local::Screen screen;
inline std::atomic<unsigned> current_sample{0};
inline ui::local::Input input{exchange, !Keys::button};
inline std::atomic<bool> running{false}, display_failed{false};
inline TaskHandle_t keys_task{}, display_task{};
inline std::atomic<bool> keys_parked{true}, display_parked{true};

inline ui::local::Stamp stamp() { return ui::local::Stamp(esp_timer_get_time()); }

#if ROOMTONE_LAUNCHER
extern "C" bool roomtone_matrix_idle() __attribute__((weak));
extern "C" bool roomtone_path_verified() __attribute__((weak));
inline std::atomic<bool> released{}, clean{true};
#endif

inline void keys_loop(void*) {
    Keys driver;
    bool ok = driver.start() && driver.self_test();
    if (ok) exchange.resync(driver.level());
    else exchange.fail();
    // The FIFO has no per-key clock. A key can be as old as the previous
    // empty poll. Never label a pending Enter with a post-draw timestamp.
    auto previous = stamp();
    while (running && ok) {
        vTaskDelay(pdMS_TO_TICKS(10));
        const auto started = stamp();
#if ROOMTONE_LAUNCHER
        released=false;
#endif
        if (!driver.drain(&exchange.keys, previous) || exchange.keys.lost()) {
            exchange.fail();
            ok = driver.self_test();
            if (ok) exchange.resync(driver.level());
            continue;
        }
#if ROOMTONE_LAUNCHER
        released=roomtone_matrix_idle && roomtone_matrix_idle() && driver.empty();
#endif
        previous = started;
        exchange.beat(driver.level());
    }
    if (!ok) exchange.fail();
#if ROOMTONE_LAUNCHER
    if (!driver.stop()) clean=false;
#else
    driver.stop();
#endif
    keys_parked = true;
    vTaskSuspend(nullptr);
}

inline void display_loop(void*) {
    Lcd lcd;
#if ROOMTONE_cardputer_adv
    diagnostics::HistoryDisplay history;
#endif
    bool ok = lcd.start();
    if (!ok) display_failed = true;
    while (running && ok) {
        vTaskDelay(1);
        ui::Frame frame{};
        if (!screen.take(frame)) continue;
        if (current_sample.load() - unsigned(frame.sampled) >= 16000) continue;
        ui::Text text = ui::render(frame);
        network::decorate(frame,text);
#if ROOMTONE_cardputer_adv
        const bool complete=history.draw(adv_diag::consumers,frame,text,
            [&](const char* lines,bool lit) {return lcd.paint(lines) && lcd.backlight(lit);});
#else
        const bool complete=lcd.paint(text.lines) && lcd.backlight(frame.lit);
#endif
        if (!complete) { display_failed = true; break; }
        if (frame.lit && current_sample.load() - unsigned(frame.sampled) < 16000)
            screen.displayed(frame.revision, stamp());
    }
#if ROOMTONE_LAUNCHER
    if (!lcd.stop()) clean=false;
#else
    lcd.stop();
#endif
    display_parked = true;
    vTaskSuspend(nullptr);
}

// Protection task, before every scheduler tick.
inline void signals(ui::Sample now, runtime::Signals& s) {
    if constexpr (keyboard_on || display_on) {
        current_sample = unsigned(now);
        const auto t = input.take(now, screen);
        s.panel_ok = t.panel_ok && !display_failed; s.key = t.key; s.high = t.high; s.displayed = t.displayed;
    }
}
// Protection task, after every scheduler tick that produced a frame.
inline void publish(const runtime::Dispatch& out) {
    if (out.draw) { screen.offer(out.frame); input.offered(out.frame.revision); }
}

inline bool start() {
    // Re-entry occurs only after joining both tasks. Discard every old
    // key, fault generation, frame and receipt before revision numbers repeat.
#if ROOMTONE_LAUNCHER
    if (!clean) return false;
    released=false;
#endif
    exchange.~Exchange();
    new (&exchange) ui::local::Exchange{};
    screen.~Screen();
    new (&screen) ui::local::Screen{};
    input.~Input();
    new (&input) ui::local::Input(exchange, !Keys::button);
    keys_parked = display_parked = false;
    display_failed = false;
    running = true;
    if (keyboard_on && xTaskCreatePinnedToCore(keys_loop, "panel keys", 4096, nullptr, 5, &keys_task, 0) != pdPASS) {
        exchange.fail();
        running = false;
        return false;
    }
    if (display_on && xTaskCreatePinnedToCore(display_loop, "panel lcd", 6144, nullptr, 4, &display_task, 0) != pdPASS) {
        running = false;
        return false;
    }
    return true;
}
inline void stop() {
    running = false;
    exchange.fail();
    if (keys_task) { while (!keys_parked) vTaskDelay(1); vTaskDelete(keys_task); keys_task = nullptr; }
    if (display_task) { while (!display_parked) vTaskDelay(1); vTaskDelete(display_task); display_task = nullptr; }
}
}
