#include "../../firmware/main/launcher.h"
#include <cassert>
#include <cstdio>
using namespace launcher;
using namespace runtime;

// Synthetic flash entry points. Any accidental write must be observable.
static std::array<unsigned, 5> sentinels{11, 22, 33, 44, 55};
static unsigned writes;
extern "C" int esp_ota_begin(...) { ++writes; sentinels[0] = 0; return -1; }
extern "C" int esp_ota_set_boot_partition(...) { ++writes; sentinels[1] = 0; return -1; }
extern "C" int nvs_flash_erase(...) { ++writes; sentinels[2] = 0; return -1; }
extern "C" int nvs_set_blob(...) { ++writes; sentinels[3] = 0; return -1; }
extern "C" int esp_partition_write(...) { ++writes; sentinels[4] = 0; return -1; }

namespace {
unsigned step;
int fail;
bool remote;
audio::Frame frame;
bool drain() {
    assert(++step == 1);
    remote = false;
    return fail != 1;
}
bool reset(audio::Action a, audio::Snapshot& snap) {
    assert(++step == 2 && !remote && a == audio::Action::reset);
    snap.status.digital_clear = fail != 2;
    snap.status.running = fail == 3;
    frame = {};
    if (fail == 4) frame.output[1] = .1f;
    snap.frame = &frame;
    return fail != 5;
}
bool release() {
    assert(++step == 3);
    return fail != 6;
}

void replay() {
    Lifecycle app;
    Guard<ui::Adv> guard;
    Worker worker;
    Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
    s.ready = true;
    Result done{};
    Dispatch d{};
    ui::Sample now{};
    auto key = [&](unsigned code) {
        s.key = code;
        app.tick(guard, now, s, &done, d);
        assert(d.output == audio::Block{} && !d.ticket.enable && !guard.calibrated());
        s.displayed = d.draw ? d.frame.revision : 0;
        done.session = d.ticket.session;
        done.first = now;
        now += block;
    };
    remote = true;
    step = 0;
    key(195);
    for (unsigned i = 0; i < 100; ++i) key(0);
    assert(guard.mode() == Mode::Muted && app.view().revoke);
    key(67);
    s.keys_released = true;
    key(0);
    key(0);
    assert(guard.mode() == Mode::Muted); // no verified audio path
    s.path_verified = true;
    key(0);
    assert(guard.mode() == Mode::Listening);
    s.reboot = true;
    key(195);
    assert(guard.mode() == Mode::Muted && !app.view().accept_commands);
    s.reboot = false;
    key(67);
    key(0);
    key(0);
    assert(guard.mode() == Mode::Listening && !guard.snapshot().grants);
    key(129);
    assert(guard.mode() == Mode::Locked && !d.exit_requested);
    key(173); // while Esc is held, cannot select exit
    key(45);
    key(1);
    key(195);
    key(67);
    assert(!app.finish(worker, reset, {drain, release}) && !step);
    key(173);
    key(45);
    while (!d.draw) key(0);
    assert(d.frame.choice == ui::Choice::Exit);
    s.stop = true;
    key(195);
    assert(!d.exit_requested && app.view().phase == Phase::Running);
    s.stop = false;
    key(67);
    key(173);
    key(45);
    while (!d.draw) key(0);
    assert(d.frame.choice == ui::Choice::Exit);
    key(195);
    assert(d.exit_requested && app.view().revoke && !app.view().accept_commands);
    key(67);
    assert(!d.exit_requested && d.ticket.mode == Mode::Locked);
    assert(app.finish(worker, reset, {drain, release}) == !fail);
    assert(app.view().phase == (fail ? Phase::Failed : Phase::Manual));
    assert(fail || std::strstr(app.view().prompt, "Enter"));
    assert(!remote && step == (fail == 1 ? 1u : fail >= 2 && fail <= 5 ? 2u : 3u));
    assert(!app.finish(worker, reset, {drain, release}));
    s.reboot = true;
    key(0);
    assert(d.ticket.mode == Mode::Locked && !app.view().accept_commands);
}
}

int main() {
    const auto before = sentinels;
    for (fail = 0; fail <= 6; ++fail) {
        replay();
        assert(!writes && before == sentinels);
    }
    std::puts("Launcher: re-entry, held keys, stop race, manual return and six cleanup failures passed");
}
