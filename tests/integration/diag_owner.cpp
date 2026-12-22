#include "../../firmware/diagnostics/owner.h"
#include <cassert>
#include <map>
#include <string>
#include <functional>
using namespace diagnostics;

struct Disk {
    Mount mounted{1};
    bool full{};
    unsigned writes{};
    std::map<unsigned,std::string> files{{1,"sentinel"}};
    std::function<void()> delay;
    bool current(Mount m) {return m && mounted==m;}
    unsigned create(Mount m,unsigned slot) {
        if(!current(m) || !files.emplace(slot+1,"").second) return 0;
        if(delay) delay();
        return slot+1;
    }
    bool write(Mount m,unsigned h,const char* data,unsigned n) {
        if(!current(m) || full) return false;
        ++writes;
        files.at(h).append(data,n);
        return true;
    }
    void close(Mount,unsigned) {}
};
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
    assert(!tick(Record::Start)); // still held
    HistoryDisplay screen;
    ui::Frame frame{};
    frame.lit=true;
    frame.choice=ui::Choice::History;
    frame.revision=7;
    frame.sampled=now;
    auto paint=[&](bool success,bool details) {
        auto text=ui::render(frame);
        unsigned calls=0;
        assert(screen.draw(io,frame,text,[&](const char* lines,bool lit) {
            ++calls;
            assert(lit && (std::strstr(lines,"Battery unknown")!=nullptr)==details);
            return success;
        })==success);
        assert(calls==1);
    };
    paint(true,true);
    frame.sampled=now+8000;
    paint(true,true);
    ++frame.revision;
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
