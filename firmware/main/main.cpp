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
extern "C" bool cardputer_adv_run_output(audio::Action, const audio::Permit&, const audio::Block&,
                                         audio::Snapshot&);
[[maybe_unused]] constexpr auto backend_output = cardputer_adv_run_output;
extern "C" void cardputer_adv_revoke_output();
[[maybe_unused]] constexpr auto backend_revoke = cardputer_adv_revoke_output;
extern "C" std::uint64_t cardputer_adv_output_epoch();
[[maybe_unused]] constexpr auto backend_epoch = cardputer_adv_output_epoch;
constexpr auto board = runtime::Board::Adv;
#elif ROOMTONE_a166
#include "a166.h"
using Panel = ui::Atom;
constexpr auto backend = atoms3r::a166_run_muted;
extern "C" bool a166_run_output(audio::Action, const audio::Permit&, const audio::Block&,
                               audio::Snapshot&);
[[maybe_unused]] constexpr auto backend_output = a166_run_output;
extern "C" void a166_revoke_output();
[[maybe_unused]] constexpr auto backend_revoke = a166_revoke_output;
extern "C" std::uint64_t a166_output_epoch();
[[maybe_unused]] constexpr auto backend_epoch = a166_output_epoch;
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
#if ROOMTONE_STANDALONE
#include "esp_heap_caps.h"
#include <new>
extern "C" bool roomtone_first_boot(bool test);
#include "../update/quiesce.h"
#endif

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
#if ROOMTONE_STANDALONE
    if (web::port.exclusive) { input={}; input.error=audio::Reason::reset; return false; }
    web::Port::Lease active(web::port);
    if (web::port.exclusive) { input={}; input.error=audio::Reason::reset; return false; }
#endif
    return runtime::capture(backend, action, ticket, input);
}

// #45 integration point. Same single owner and lease checks as roomtone_audio.
// The permit is only honored for the frame read in this call; the transport
// writes zero for a stale, revoked or mismatched permit. Nothing is started
// here: Action::start still requires an explicit authorization path (#46).
extern "C" bool roomtone_audio_output(audio::Action action, const runtime::Ticket& ticket,
                                     const audio::Permit& permit, const audio::Block& output,
                                     runtime::Input& input) {
#if ROOMTONE_LAUNCHER
    launcher::Lifecycle::Lease lease(lifecycle);
    if (!lifecycle.view().accept_commands) {
        input = {};
        input.error = audio::Reason::reset;
        return false;
    }
#endif
#if ROOMTONE_STANDALONE
    if (web::port.exclusive) { input={}; input.error=audio::Reason::reset; return false; }
    web::Port::Lease active(web::port);
    if (web::port.exclusive) { input={}; input.error=audio::Reason::reset; return false; }
#endif
    return runtime::capture_output(backend_output, action, ticket, permit, output, input);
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
#if ROOMTONE_STANDALONE
    if (web::port.exclusive) { result={}; result.fault="maintenance"; return; }
    web::Port::Lease active(web::port);
    if (web::port.exclusive) { result={}; result.fault="maintenance"; return; }
#endif
    result = worker.process(ticket, input);
}

extern "C" void roomtone_protect(ui::Sample now, const runtime::Signals& signals,
                                const runtime::Result* completed, runtime::Dispatch& out) {
#if ROOMTONE_LAUNCHER
    if (lifecycle.view().revoke) web::port.shutdown();
#endif
#if ROOMTONE_STANDALONE
    static bool atom_released=false;
    if (web::port.exclusive) {
#if ROOMTONE_INTEGRATED
        backend_revoke();
#endif
        guard.maintenance_frame(now,web::port.notice(),out);
        if (signals.high) atom_released=true;
        if (signals.stop || signals.reboot || signals.command==runtime::Command::Stop ||
            !signals.panel_ok || signals.failure!=audio::Reason::none ||
            (board==runtime::Board::Atom ? atom_released && !signals.high : signals.key==129))
            web::port.shutdown();
        return;
    }
#endif
    auto incoming = signals;
    web::port.receive(now, incoming);
#if ROOMTONE_LAUNCHER
    lifecycle.tick(guard, now, incoming, completed, out);
    if (lifecycle.view().revoke) web::port.shutdown();
#else
    guard.tick(now, incoming, completed, out);
#endif
    // Atomic revocation: any permit tied to a frame still being read is withdrawn
    // before the serial owner can commit it. Only protection states revoke; a
    // normal zero-output transition keeps the port running.
#if ROOMTONE_INTEGRATED
    if (out.ticket.mode == ui::Mode::Locked || out.ticket.mode == ui::Mode::Muted) backend_revoke();
#endif
    web::port.publish(now, guard, out);
}

static bool self_test(bool resources) {
    // Memory-only startup. No task, key, audio or display I/O is started.
    runtime::Signals boot{{board, 1, audio::rate, 1, 1, 0}};
    runtime::Dispatch out{};
    roomtone_protect(0, boot, nullptr, out);
    const bool muted=out.ticket.mode==ui::Mode::Muted && out.ticket.applied==runtime::IQ{} &&
                     out.output==audio::Block{} && !guard.calibrated() && !guard.snapshot().grants;
#if ROOMTONE_STANDALONE
    // Exercise the real protection branch without invoking a transport.
    static runtime::Guard<Panel> probe;
    boot.stop=true;
    probe.tick(0,boot,nullptr,out);
    const bool healthy=resources && muted && probe.mode()==ui::Mode::Locked && out.output==audio::Block{} &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=128*1024;
    if (!roomtone_first_boot(healthy)) {
        web::port.stage=web::Port::Stage::Recovery;
        web::port.exclusive=1; // fail closed, require external USB recovery
        web::port.shutdown();
        return false;
    }
    return healthy;
#else
    return resources && muted;
#endif
}

#if ROOMTONE_INTEGRATED
#include "../runtime/scheduler.h"
#include "local.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <new>

namespace {
struct IdFPort {
    TaskHandle_t handles[2]{};
    std::atomic<bool> retiring[2]{}, parked[2]{};
    static void run(void*);
#if ROOMTONE_STANDALONE
    std::atomic<bool> drained{};
    bool join_audio() {
        for (unsigned i=0; i<100 && !parked[1]; ++i) vTaskDelay(1);
        if (!parked[1] || !handles[1]) return false;
        join(1);
#if ROOMTONE_cardputer_adv
        for (unsigned i=0; i<100 && !adv_diag::parked; ++i) vTaskDelay(1);
        if (!adv_diag::parked || !adv_diag::clean) return false;
#endif
        return drained.load();
    }
#endif
    bool spawn(unsigned i, unsigned stack) {
        retiring[i] = parked[i] = false;
        return xTaskCreatePinnedToCore(run, i ? "capture" : "protect", stack,
            &handles[i], i ? 10 : 20, &handles[i], 0) == pdPASS;
    }
    void join(unsigned i) {
        if (!handles[i]) return;
        retiring[i] = true;
        while (!parked[i]) vTaskDelay(1);
        vTaskDelete(handles[i]);
        handles[i] = nullptr;
    }
    void* allocate(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
    void erase_free(void* p, size_t n) {
        for (auto b = static_cast<volatile unsigned char*>(p); n; --n) *b++ = 0;
        heap_caps_free(p);
    }
    bool boot(bool resources) {
#if ROOMTONE_cardputer_adv
        resources = resources && adv_diag::start();
#endif
        const bool ok = self_test(resources && network::start() && local::start());
        // The self-test consumed sample zero. Start the real clock from zero.
        guard.~Guard();
        new (&guard) runtime::Guard<Panel>{};
        return ok;
    }
    void revoke() {
        backend_revoke();
#if ROOMTONE_cardputer_adv
        adv_diag::owner.revoke();
#endif
        web::port.shutdown();
        network::stop();
        local::stop();
    }
    void clear() {
#if ROOMTONE_cardputer_adv
        adv_diag::finish();
#endif
        guard.~Guard();
        new (&guard) runtime::Guard<Panel>{};
#if ROOMTONE_STANDALONE
        worker.~Worker();
        new (&worker) runtime::Worker{};
#endif
    }
    ui::Sample now() { return esp_timer_get_time(); }
    // Authorization generation stamped into every permit this task issues.
    std::uint64_t epoch() const { return backend_epoch(); }
    void protect(ui::Sample sample, runtime::Signals signals, const runtime::Result* result,
                 runtime::Dispatch& out) {
        local::signals(sample, signals);
#if ROOMTONE_LAUNCHER
        launcher::Startup{local::released.load(),local::exchange.keys.empty(),signals.path_verified}.apply(signals);
#endif
        roomtone_protect(sample, signals, result, out);
        network::publish(sample,signals,out);
#if ROOMTONE_cardputer_adv
        adv_diag::publish(sample,signals,out,guard.estimate(),guard.history_revision());
#endif
        local::publish(out);
    }
    // The serial owner passes the protection owner's permit and output value
    // copies straight into the same transport call that reads the frame.
    void compute(const runtime::Ticket& t, runtime::Result& result,
                 const runtime::sched::Request* job = nullptr) {
        runtime::Input in{};
        const bool ok = job ? roomtone_audio_output(audio::Action::tick, t, job->permit, job->output, in)
                            : roomtone_audio(audio::Action::tick, t, in);
        if (!ok) in.error = audio::Reason::reset;
        roomtone_process(t, in, result);
    }
};
IdFPort platform;
runtime::sched::Scheduler<IdFPort> scheduler(platform);

void IdFPort::run(void* arg) {
    const unsigned i = arg == &platform.handles[1];
    while (!platform.retiring[i]) {
        if (scheduler.active()) {
#if ROOMTONE_STANDALONE
            if (i && web::port.exclusive) {
#if ROOMTONE_cardputer_adv
                adv_diag::owner.revoke();
#endif
                platform.drained = update::drain(web::port,worker,backend);
                break;
            }
#endif
            if (i) scheduler.process();
            else {
                // Panel readiness is never manufactured: ui::local sets it
                // from the keyboard's own self-test and poll heartbeat.
                runtime::Signals signals{{board, 1, audio::rate, 1, 1, 0}};
                runtime::Dispatch out{};
#if ROOMTONE_LAUNCHER
                // The board hook is a nonblocking per-boot latch, never an I/O probe.
                signals.path_verified = local::display_on && local::roomtone_path_verified &&
                                        local::roomtone_path_verified();
                signals.ready = signals.path_verified;
#endif
                scheduler.tick(signals, out);
            }
        }
        vTaskDelay(1);
    }
    platform.parked[i] = true;
    vTaskSuspend(nullptr);
}
}
extern "C" __attribute__((noinline)) void roomtone_start_integrated() {
    scheduler.start();
}
#endif

#if ROOMTONE_STANDALONE
extern "C" bool roomtone_release_audio() {
#if ROOMTONE_INTEGRATED
    return update::acquire(web::port, [] { return platform.join_audio(); });
#else
    return false; // no running owners or active panel in memory-only builds
#endif
}
#endif

#if ROOMTONE_LAUNCHER
#if ROOMTONE_INTEGRATED
namespace {
bool quiesce();
bool release_peripherals();
bool notify_owner(const char*);
}
#endif
// Called by the lifecycle owner, never from either scheduler task.
extern "C" launcher::View roomtone_launcher_finish(const launcher::Cleanup* hooks) {
    if (hooks && lifecycle.view().phase == launcher::Phase::Stopping) {
        // Lifecycle clears Worker only after external leases have drained.
#if ROOMTONE_INTEGRATED
        lifecycle.finish(worker, backend, {quiesce,release_peripherals,notify_owner});
#else
        lifecycle.finish(worker, backend, *hooks);
#endif
    }
    return lifecycle.view();
}
#endif

#if ROOMTONE_LAUNCHER && ROOMTONE_INTEGRATED
namespace {
// No SDK menu transition is assumed. The independent recovery display
// must not borrow an LCD or bus whose release failed.
extern "C" bool roomtone_launcher_notice(const char*) __attribute__((weak));
bool notify_owner(const char* text) {
    return roomtone_launcher_notice && roomtone_launcher_notice(text);
}
bool quiesce() {
    backend_revoke();
    web::port.shutdown();
    adv_diag::owner.revoke();
    network::running=false;
    network::station.interrupt();
    local::running=false;
    platform.retiring[0]=platform.retiring[1]=true;
    for(unsigned i=0;i<2000;++i) {
        if(platform.parked[0] && platform.parked[1]) return true;
        vTaskDelay(1);
    }
    return false;
}
struct Peripherals {
    void revoke_all() {
        // Reassert cancellation after the final protection tick.
        web::port.shutdown();
        network::station.interrupt();
        adv_diag::owner.revoke();
    }
    bool idle() const {
        return network::parked && adv_diag::parked &&
               (!local::keys_task || local::keys_parked) &&
               (!local::display_task || local::display_parked);
    }
    void wait_tick() { vTaskDelay(1); }
    void join_all() { scheduler.stop(); }
};
bool release_peripherals() {
    Peripherals owners;
    return launcher::retire(owners) && local::clean && adv_diag::clean &&
           !network::task && !adv_diag::task && !local::keys_task && !local::display_task &&
           !platform.handles[0] && !platform.handles[1] && !web::port.enabled &&
           !web::port.pending() && !network::station.code && !adv_diag::mounted;
}
}
#endif

extern "C" void app_main() {
#if ROOMTONE_INTEGRATED
    roomtone_start_integrated();
#if ROOMTONE_LAUNCHER
    if (!scheduler.active()) {
        lifecycle.failed();
        if (roomtone_launcher_notice) roomtone_launcher_notice(lifecycle.view().prompt);
        return;
    }
    while (lifecycle.view().phase==launcher::Phase::Release ||
           lifecycle.view().phase==launcher::Phase::Running) vTaskDelay(1);
    const launcher::Cleanup hooks{quiesce,release_peripherals};
    roomtone_launcher_finish(&hooks);
#endif
#else
    if (!self_test(true)) {
#if ROOMTONE_LAUNCHER
        __builtin_trap();
#endif
    }
#endif
}
