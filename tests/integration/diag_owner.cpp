#include "disk.h"
#include "../../firmware/ui/font5x7.h"

// Exercise the actual panel formatter and owner across asynchronous
// delivery. A request, an issued ticket and a completed write differ.
static void log_feedback() {
    Owner owner;
    Disk disk;
    Consumers<Disk> io(owner,disk);
    HistoryDisplay screen;
    Peripherals p{};
    Snapshot snap{ui::Mode::Controlling,{},100};
    snap.bands[5]=9;
    ui::Frame f{};
    f.lit=true;
    f.choice=ui::Choice::History;
    f.status.mode=snap.mode;
    f.revision=3;
    auto step=[&](Record action=Record::None) {
        f.sampled+=128;
        p.show=f.lit && f.choice==ui::Choice::History;
        p.record=action;
        return owner.tick(f.sampled,snap,p).recording;
    };
    auto expect=[&](const char* label, bool preview=false) {
        auto text=ui::render(f);
        unsigned painted=0;
        assert(screen.draw(io,f,text,[&](const char* lines,bool lit){
            ++painted;
            if (lit) assert(std::strstr(lines,"Esc to stop"));
            if (label) assert(std::strstr(lines,label));
            else assert(!std::strstr(lines,"SD "));
            if (preview) assert(std::strstr(lines,"90-110 Hz\n.....9.....\nBattery unknown"));
            assert(ui::raster(lines,240,135,[](auto,auto,auto){return true;}));
            return true;
        }));
        assert(painted==1);
    };
    assert(!step()); expect("SD unavailable",true);
    snap.bands.fill(0);  // pending and confirmed draws must reuse the previous preview
    assert(!step(Record::Start)); expect("SD start denied");
    p.mounted=true;
    p.mount=disk.mounted;
    assert(!step(Record::Start) && !io.sd()); // still held
    assert(!step());
    assert(step(Record::Start)); expect("SD pending",true);
    assert(io.sd() && disk.writes==1); expect("SD pending",true);
    assert(step()); expect("SD on, row written",true);
    f.lit=false;
    assert(step()); expect(nullptr);
    f.lit=true;
    f.choice=ui::Choice::Status;
    assert(step()); expect(nullptr);
    f.choice=ui::Choice::History;
    ++f.revision;
    assert(step()); expect("SD on, row written");

    // A write failed after the first good one. Old cached details
    // must not advertise the last good result.
    f.sampled+=audio::rate;
    disk.full=true;
    snap.bands[5]=9;
    assert(step() && io.sd()); expect("SD on, row written",true);
    snap.bands.fill(0);
    assert(!step()); expect("SD interrupted",true);
    disk.full=false;
    assert(step(Record::Start)); expect("SD pending");
    p.mount=disk.mounted=2;
    assert(!step() && io.sd() && disk.writes==1); expect("SD interrupted");
    assert(!step() && step(Record::Start)); expect("SD pending");
    f.sampled+=audio::rate;
    assert(!step()); expect("SD interrupted");

    // The old timeout still revokes the first retry until its consumer
    // releases the slot. It may acknowledge cancellation as successful.
    assert(step(Record::Start)); expect("SD pending");
    assert(io.sd() && disk.writes==1 && !step()); expect("SD interrupted");
    // Stop a fresh request before timeout and re-enable while the old
    // ticket still occupies the slot. Its success cannot confirm a row.
    assert(step(Record::Start) && !step(Record::Stop));
    assert(step(Record::Start)); expect("SD pending");
    assert(io.sd() && disk.writes==1 && step()); expect("SD pending");
    f.sampled+=audio::rate;
    assert(step() && io.sd() && step()); expect("SD on, row written");
    assert(disk.writes==2 && disk.files.at(1)=="sentinel");
    assert(!step(Record::Stop)); expect("SD stopped");
    assert(step(Record::Start) && io.sd());
    assert(!step(Record::Stop)); expect("SD stopped"); // same tick as success
    // An explicit stop must not hide a simultaneous storage failure.
    disk.full=true;
    assert(step(Record::Start) && io.sd() && !step(Record::Stop)); expect("SD interrupted");
    disk.full=false;
    assert(step(Record::Start));
    f.sampled+=audio::rate;
    assert(!step(Record::Stop)); expect("SD interrupted");
    assert(io.sd() && !step());
    assert(step(Record::Start)); expect("SD pending");
    p.reboot=true;
    assert(!step() && io.sd()); expect("SD off");
    p.reboot=false;
    assert(!step() && step(Record::Start) && io.sd() && step());
    owner.revoke();
    expect("SD off");
    assert(!step());
    // A later owner cannot inherit any display or write ticket.
    io.display(f.sampled,false,[](auto&){return false;});
    assert(!step());
}

int main() {
    Owner owner;
    Disk disk;
    Consumers<Disk> io(owner,disk);
    Peripherals p;
    Snapshot snap{ui::Mode::Listening,{},100};
    ui::Sample now{};
    auto tick=[&](Record action=Record::None) {
        p.record=action;
        now+=128;
        return owner.tick(now,snap,p).recording;
    };
    assert(!tick(Record::Start));
    p.mounted=true;
    p.mount=1;
    p.show=true;
    snap.bands.fill(9);
    assert(!tick(Record::Start)); // still held
    HistoryDisplay screen;
    ui::Frame frame{};
    frame.lit=true;
    frame.choice=ui::Choice::History;
    // Keep live controls and protection visible even with a full diagnostic
    // footer, a valid historical sample and the longest summary counters.
    auto& s=frame.status;
    s.mode=ui::Mode::Controlling;
    s.single=true;
    s.past={true,true,110.0f,-200.0f};
    s.summary.low=90; s.summary.high=110; s.summary.drift=20;
    s.summary.total=s.summary.current=s.summary.events=s.summary.faults=UINT64_MAX;
    s.summary.drops=UINT32_MAX;
    s.summary.candidate_only=UINT64_MAX;
    s.age=15; s.summary.count=16;
    frame.revision=7;
    frame.sampled=now;
    auto paint=[&](bool success,bool details) {
        auto text=ui::render(frame);
        unsigned calls=0;
        assert(screen.draw(io,frame,text,[&](const char* lines,bool lit) {
            ++calls;
            assert(lit && (std::strstr(lines,"Battery unknown")!=nullptr)==details);
            if (details) assert(std::strstr(lines,"90-110 Hz\n99999999999\nBattery unknown"));
            if (s.mode==ui::Mode::Locked)
                assert(std::strstr(lines,"Lockout") && std::strstr(lines,"unstable_probe") &&
                       std::strstr(lines,"4 selects reset"));
            else
                assert(std::strstr(lines,s.single?"Control once":"Control repeat") && std::strstr(lines,"Esc to stop"));
            assert(std::strstr(lines,"Cand only 9999999+s") && std::strstr(lines,"Lock runs 9999999+"));
            assert(std::strstr(lines,"Drop 9999999+ Fault 9999999+"));
            assert(std::strstr(lines,"History -15/16") && std::strstr(lines,"Ext 110.00 Hz"));
            assert(std::strstr(lines,"90.00..110.00 Hz") && std::strstr(lines,"Drift +20.000 Hz"));
            assert(ui::raster(lines,240,135,[](auto,auto,auto){return true;}));
            return success;
        })==success);
        assert(calls==1);
    };
    paint(true,true);
    frame.sampled=now+8000;
    s.single=false;
    paint(true,true);
    ++frame.revision;
    s.mode=ui::Mode::Locked;
    s.reason="unstable_probe";
    paint(true,false);
    now+=audio::rate;
    assert(!tick());
    frame.sampled=now;
    paint(false,true);
    assert(owner.tick(now+1,snap,p).display_drops==1);
    assert(!tick() && !io.sd());
    assert(tick(Record::Start) && io.sd());
    assert(disk.files.at(1)=="sentinel" && disk.files.at(2)=="0,1000,1\n");
    assert(tick());
    now+=audio::rate;
    assert(tick());
    p.show=false;
    p.removed=true;
    p.mount=disk.mounted=2;
    assert(!tick() && io.sd() && disk.writes==1);
    p.removed=false;
    assert(!tick());
    assert(tick(Record::Start));
    disk.full=true;
    assert(io.sd() && !tick());
    disk.full=false;
    assert(!tick());
    assert(tick(Record::Start));
    now+=audio::rate;
    assert(!tick() && io.sd());
    assert(!tick() && disk.writes==1);
    disk.delay=[&]{assert(!tick(Record::Stop));};
    assert(tick(Record::Start) && io.sd() && disk.writes==1);
    disk.delay={};
    assert(!tick());
    assert(tick(Record::Start));
    p.reboot=true;
    assert(!tick() && io.sd());
    p.reboot=false;
    assert(!tick());
    assert(tick(Record::Start));
    owner.revoke();
    assert(io.sd() && !tick() && disk.writes==1 && disk.files.at(1)=="sentinel");
    // As in adv_diag::finish, acknowledge the cancelled display ticket
    // before a second owner uses the shared diagnostic channels.
    assert(io.display(now,false,[](auto&){return false;}));
    assert(!tick());
    log_feedback();
    std::puts("SD exclusive create, removal, full, stalled, cancellation, reboot, exit OK");
}
