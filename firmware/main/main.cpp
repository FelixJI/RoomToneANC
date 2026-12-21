#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_SPIRAM)
#error "Audio requires ESP32-S3 with PSRAM disabled"
#endif

#include "../runtime/runtime.h"
#include "../web/service.h"
namespace web { extern Port port; }
#if ROOMTONE_LAUNCHER
#if !ROOMTONE_cardputer_adv || CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "Launcher apps cannot manage standalone boot state"
#endif
#elif !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE || !CONFIG_PARTITION_TABLE_CUSTOM
#error "Standalone requires dual-slot layout and rollback"
#endif
#if ROOMTONE_cardputer_adv
#include "cardputer_adv/board.h"
using Panel = ui::Adv;
constexpr auto backend = cardputer_adv::cardputer_adv_run_muted;
constexpr auto board = runtime::Board::Adv;
#elif ROOMTONE_a166
#include "a166.h"
using Panel = ui::Atom;
constexpr auto backend = atoms3r::a166_run_muted;
constexpr auto board = runtime::Board::Atom;
#else
#error "Select a board"
#endif

#if ROOMTONE_LAUNCHER
#include "launcher.h"
static launcher::Lifecycle lifecycle;
#endif
static runtime::Guard<Panel> guard;
static runtime::Worker worker;

// Separate single-owner entry points. Pass value copies across task boundaries.
extern "C" bool roomtone_audio(audio::Action action, const runtime::Ticket& ticket, runtime::Input& input) {
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle::Lease lease(lifecycle);
    if (!lifecycle.view().accept_commands) {
        input = {};
        input.error = audio::Reason::reset;
        return false;
    }
#endif
    return runtime::capture(backend, action, ticket, input);
}

extern "C" void roomtone_process(const runtime::Ticket& ticket, const runtime::Input& input,
                                runtime::Result& result) {
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle::Lease lease(lifecycle);
    if (!lifecycle.view().accept_commands) {
        result = {};
        result.fault = "stopped";
        return;
    }
#endif
    result = worker.process(ticket, input);
}

extern "C" void roomtone_protect(ui::Sample now, const runtime::Signals& signals,
                                const runtime::Result* completed, runtime::Dispatch& out) {
#if ROOMTONE_LAUNCHER
    if (lifecycle.view().revoke) web::port.shutdown();
#endif
    auto incoming = signals;
    web::port.receive(now, incoming);
#if ROOMTONE_LAUNCHER
    lifecycle.tick(guard, now, incoming, completed, out);
    if (lifecycle.view().revoke) web::port.shutdown();
#else
    guard.tick(now, incoming, completed, out);
#endif
    web::port.publish(now, guard, out);
}

#if ROOMTONE_LAUNCHER
extern "C" launcher::View roomtone_launcher_finish(const launcher::Cleanup* hooks) {
    if (hooks) lifecycle.finish(worker, backend, *hooks);
    return lifecycle.view();
}
#endif

extern "C" void app_main() {
    // Memory-only startup. No task, key, audio or display I/O is started.
    runtime::Signals boot{{board, 1, audio::rate, 1, 1, 0}};
    runtime::Dispatch out{};
    roomtone_protect(0, boot, nullptr, out);
    if (out.ticket.mode != ui::Mode::Muted || out.ticket.applied != runtime::IQ{})
        __builtin_trap();
    for (float x : out.output) if (x != 0) __builtin_trap();
}
