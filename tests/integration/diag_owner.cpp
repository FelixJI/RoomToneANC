#include "disk.h"
#include "../../firmware/ui/font5x7.h"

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
    s.past={true,true,105.0f,-200.0f};
    s.summary.low=100; s.summary.high=105; s.summary.drift=-10;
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
            assert(std::strstr(lines,"History -15/16") && std::strstr(lines,"Ext 105.00 Hz"));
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
    std::puts("SD exclusive create, removal, full, stalled, cancellation, reboot, exit OK");
}
