#include "../../firmware/main/launcher.h"
#include <cassert>
#include "../../firmware/web/service.h"
#include <string>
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
const char* shown{};
bool notice(const char* message) {
    shown=message;
    return fail!=13 || std::strstr(message,"failed");
}
bool reset(audio::Action, audio::Snapshot&);
Lifecycle* late{};             // a lease arriving after the owner began stopping
runtime::Worker* late_worker{};
Lifecycle::Lease* held{};
audio::Frame frame;
bool drain() {
    assert(++step == 1);
    remote = false;
    if (late) {
        Lifecycle::Lease straggler(*late);
        assert(!late->finish(*late_worker, reset, {}) && step == 1); // repeated exit during cleanup never re-enters
        if (fail == 8) held = new Lifecycle::Lease(*late);
    }
    return fail != 1;
}
bool reset(audio::Action a, audio::Snapshot& snap) {
    assert(++step == 2 && !remote && a == audio::Action::reset);
    if (late) { Lifecycle::Lease straggler(*late); assert(!late->view().accept_commands); } // past the drain check: still refused
    snap.status.digital_clear = fail != 2;
    snap.status.running = fail == 3;
    frame = {};
    if (fail == 4) frame.output[1] = .1f;
    snap.frame = &frame;
    return fail != 5;
}
struct Owners {
    bool revoked{},joined{};
    unsigned ticks{}, active=4;
    void revoke_all() { revoked=true; }
    bool idle() const { return !active; }
    void wait_tick() {
        assert(revoked && !joined);
        ++ticks;
        // Network, card, keyboard and display each get a turn to stall.
        if (active && unsigned(fail)!=active+8) --active;
    }
    void join_all() { assert(!active && revoked); joined=true; }
};
bool release() {
    assert(++step == 3);
    Owners owners;
    bool ok=retire(owners);
    assert(owners.revoked && owners.joined==ok && ok==(fail<9 || fail==13));
    assert(owners.ticks==(ok?4u:2000u));
    return ok && fail != 6;
}

void reentry(bool escape) {
    static_assert(ui::Adv::capabilities.launcher_exit && !ui::Atom::capabilities.launcher_exit);
    Lifecycle app;
    Guard<ui::Adv> g;
    Signals s{{Board::Adv, 1, audio::rate, 1, 1, 37}};
    s.ready = s.keys_released = s.path_verified = true;
    Dispatch d{};
    Result done{};
    const unsigned end = escape ? 128 : 70;
    bool wait_drawn = false;
    for (unsigned i = 0; i <= end; ++i) {
        s.key = i == 5 ? 143 : i == 6 ? 15 : i == 65 ? 195 : i == 66 ? 67 : 0;
        if (escape && i == end) s.key = 129;
        s.reboot = !escape && i == 70;
        app.tick(g, i * block, s, &done, d);
        done.first = i * block;
        done.session = d.ticket.session;
        done.calibrated = true; // inject compatible session from the calibration owner
        s.displayed = d.draw ? d.frame.revision : 0;
        if (i == 69) assert(g.calibrated() && g.mode() == Mode::Waiting && g.snapshot().grants == 1);
        if (escape && i>69 && d.draw && g.mode()==Mode::Waiting) {
            wait_drawn = true;
            const auto text = ui::render(d.frame);
            assert(std::strstr(text.lines,"Esc to stop") && !std::strstr(text.lines,"cancel"));
        }
    }
    if (escape) {
        assert(wait_drawn && g.mode()==Mode::Locked && !g.calibrated() && std::string(g.reason())=="stop" &&
               !g.summary().faults && d.output==audio::Block{} && !d.ticket.enable && !d.exit_requested);
        return;
    }
    assert(g.mode() == Mode::Muted && !g.calibrated() && !g.snapshot().grants &&
           !d.ticket.enable && d.output == audio::Block{} && app.view().revoke);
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
    web::Port port;
    web::Service session(port, {"ADV","test",true},
                         {[](web::Str,web::Str){return true;}, [](){},
                          [](void* p,unsigned n){std::memset(p,1,n);return true;}});
    remote = true;
    step = 0;
    key(195);
    for (unsigned i = 0; i < 100; ++i) key(0);
    assert(guard.mode() == Mode::Muted && app.view().revoke);
    key(67);
    Startup{false,true,false}.apply(s);
    key(0);
    assert(app.view().phase==Phase::Release);
    Startup{true,false,true}.apply(s);
    key(0);
    assert(app.view().phase==Phase::Release);
    Startup{true,true,false}.apply(s);
    key(0);
    key(0);
    assert(guard.mode() == Mode::Muted); // no verified audio path
    Startup{true,true,true}.apply(s);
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
    assert(session.configure("fixture","simulated") && session.online("https://room.local",true,200000));
    web::Response reply{};
    const std::string pin(session.pair(now));
    session.handle({"POST","/pair","https://room.local","","",pin,true},now,reply);
    assert(reply.code==200);
    const std::string old(reply.body);
    key(129);
    assert(guard.mode() == Mode::Locked && !d.exit_requested);
    key(173); // while Esc is held, cannot select exit
    key(45);
    key(1);
    key(195);
    key(67);
    assert(!app.finish(worker, reset, {drain, release, notice}) && !step);
    key(173);
    key(45);
    while (!d.draw) key(0);
    assert(d.frame.choice == ui::Choice::Exit);
    assert(std::strstr(ui::render(d.frame).lines, "Exit? Enter"));
    key(129);
    key(1);
    key(195);
    assert(!d.exit_requested && app.view().phase == Phase::Running);
    key(67);
    key(173);
    key(45);
    while (!d.draw) key(0);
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
    if (app.view().revoke) port.shutdown();
    session.handle({"GET","/state","",old,"","",true},now,reply);
    assert(reply.code==403);
    session.close();
    key(67);
    assert(!d.exit_requested && d.ticket.mode == Mode::Locked);
    shown=nullptr;
    late = &app; late_worker = &worker;
    if (fail == 7) {
        Lifecycle::Lease busy(app);
        assert(!app.finish(worker, reset, {drain, release, notice}));
    } else assert(app.finish(worker, reset, {drain, release, notice}) == !fail);
    late = nullptr;
    assert((held != nullptr) == (fail == 8)); // late lease held across the hook blocks worker and backend
    delete held;
    held = nullptr;
    {
        Lifecycle::Lease straggler(app); // lease after cleanup cannot resurrect commands
        assert(!app.view().accept_commands && app.view().revoke);
    }
    assert(app.view().phase == (fail ? Phase::Failed : Phase::Manual));
    assert(shown && !std::strcmp(app.view().prompt,shown));
    assert(std::strstr(shown,fail?"USB recovery":"Enter"));
    const unsigned stopped = fail == 1 || fail == 7 || fail == 8 ? 1u : fail >= 2 && fail <= 5 ? 2u : 3u;
    assert(!remote && step == stopped);
    assert(!app.finish(worker, reset, {drain, release, notice}) && step == stopped); // repeated exit: no second pass
    s.reboot = true;
    key(0);
    assert(d.ticket.mode == Mode::Locked && !app.view().accept_commands);
    for (int i = 0; !d.draw && i < 64; ++i) key(0);
    assert(d.draw && std::strstr(ui::render(d.frame).lines, fail ? "failed" : "Launcher: Enter"));
    // A fresh load must reject the previous token even after going online again.
    if (!fail) {
        Lifecycle next;
        Guard<ui::Adv> fresh;
        assert(session.configure("fixture","simulated") && session.online("https://room.local",true,200000));
        session.handle({"GET","/state","",old,"","",true},0,reply);
        assert(reply.code==403 && !port.pending() && !port.exclusive);
        Signals boot{{Board::Adv,1,audio::rate,1,1,37}};
        boot.key=195;
        boot.displayed=d.frame.revision;
        Startup{true,true,true}.apply(boot);
        next.tick(fresh,0,boot,nullptr,d);
        assert(next.view().revoke && !fresh.snapshot().grants && !fresh.calibrated());
        assert(!d.exit_requested && !d.ticket.enable && d.output==audio::Block{});
        session.close();
    }
}
}

int main() {
    reentry(false);
    reentry(true);
    const auto before = sentinels;
    for (fail = 0; fail <= 13; ++fail) {
        replay();
        assert(!writes && before == sentinels);
    }
    std::puts("Launcher: re-entry, held keys, stop race, manual return, late lease, repeated exit and thirteen cleanup failures passed");
}
