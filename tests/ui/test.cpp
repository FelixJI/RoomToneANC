#include "panel.h"
#include <cassert>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <thread>
#include <string>

using namespace ui;
constexpr Mode listen = Mode::Listening, lockout = Mode::Locked;
constexpr Mode output = Mode::Controlling, probe = Mode::Calibrating;

Frame draw(Panel& panel, Sample now, Mode mode, bool acknowledge = true) {
    Frame frame{};
    assert(panel.frame(now, {mode, 99.6f, 12, .9f, -24, .25f, 3, "noise", false, false, false, true}, frame));
    assert(frame.status.mode == mode && frame.status.hz == 99.6f);
    assert(frame.status.drops == 3 && frame.status.reason[0] == 'n');
    if (acknowledge) panel.displayed(frame.revision);
    return frame;
}

void adv() {
    Adv board;
    auto press = [&](Sample now, Mode mode, int key, Request expected = Request::None) {
        assert(board.key(now, mode, 128 + key).request == expected);
        assert(board.key(now + 1, mode, 128 + key).request == Request::None);
        assert(board.key(now + 2, mode, key).request == Request::None);
    };
    press(0, listen, 67); // bare Enter
    press(10, listen, 11);
    auto stale = draw(board, 100, listen, false);
    assert(stale.choice == Choice::Calibrate);
    press(200, listen, 15);
    board.displayed(stale.revision);
    press(300, listen, 67); // stale feedback
    press(400, listen, 11);
    Frame skipped{};
    assert(!board.frame(8099, {listen}, skipped));
    auto selected = draw(board, 8100, listen);
    assert(selected.choice == Choice::Calibrate);
    std::string screen = render(selected).lines;
    assert(screen.find("Listening\n> Calibrate\nnoise\n99.60 Hz") == 0);
    press(8200, listen, 67, Request::Calibrate);
    press(8300, listen, 15);
    assert(draw(board, 16100, listen).choice == Choice::Enable);
    press(16200, listen, 67, Request::Enable);
    press(16300, listen, 31);
    assert(draw(board, 24100, listen).choice == Choice::Continuous);
    press(24200, listen, 67, Request::Continuous);
    press(24300, lockout, 21);
    assert(draw(board, 32100, lockout).choice == Choice::Reset);
    press(32200, lockout, 67, Request::Reset);
    press(32300, output, 25);
    auto dark = draw(board, 40100, output);
    assert(!dark.lit && !render(dark).lines[0]);
    press(40200, listen, 15);  // wake only
    assert(draw(board, 48100, listen).choice == Choice::Status);
    press(48200, listen, 67);
    press(48300, listen, 15);
    draw(board, 56100, listen);
    press(56200, lockout, 67);
    press(56300, Mode::Muted, 11);
    assert(draw(board, 64100, Mode::Muted).choice == Choice::Status);
    assert(board.key(64200, listen, 0x8f).request == Request::None);
    draw(board, 72100, listen);
    press(72200, listen, 67); // simultaneous keys
    assert(board.key(72300, listen, 15).request == Request::None);
    press(72400, listen, 67);
    assert(board.key(73000, output, 0x81).request == Request::Stop);
}

struct Button {
    Atom board;
    Sample t = 0;
    Mode mode = listen;

    void ticks(bool high, int count) {
        for (int i = 0; i < count; ++i, t += 160)
            assert(board.poll(t, mode, high).request == Request::None);
    }
    void tap() {
        ticks(false, 5);
        ticks(true, 5);
    }
    void hold(Request expected = Request::None) {
        ticks(false, 80);
        assert(board.poll(t, mode, false).request == expected);
        t += 160;
        ticks(false, 20);
        ticks(true, 5);
    }
    Frame show(bool acknowledge = true) {
        ticks(true, 50);
        return draw(board, t, mode, acknowledge);
    }
};

void rapid_stop(Mode mode, int high_ticks) {
    Button b;
    b.ticks(true, 5);
    b.tap();
    if (mode == output) b.tap();
    b.show();
    b.ticks(false, 80);
    auto expected = mode == output ? Request::Enable : Request::Calibrate;
    assert(b.board.poll(b.t, listen, false).request == expected);
    b.t += 160;
    b.mode = mode;
    if (high_ticks == 1) b.ticks(false, 5); // same press, no new edge
    b.ticks(true, high_ticks);
    auto event = b.board.poll(b.t, mode, false);
    assert(event.request == Request::Stop && event.sample == b.t);
    std::cout << (mode == output ? "control" : "calibration")
              << " release ticks=" << high_ticks << " Stop@" << event.sample << '\n';
    b.t += 160;
    b.ticks(false, 2);
    b.mode = lockout;
    b.ticks(false, 100);
    b.ticks(true, 5);
    assert(b.show().choice == Choice::Status);
}

void atom() {
    Button at_boot;
    assert(at_boot.board.poll(0, output, false).request == Request::Stop);
    Button b;
    b.hold(); // held at startup
    b.tap();
    assert(b.show().choice == Choice::Calibrate);
    b.hold(Request::Calibrate);
    b.tap();
    b.tap();
    assert(b.show().choice == Choice::Enable);
    b.hold(Request::Enable);
    b.tap();
    b.tap();
    b.tap();
    assert(b.show().choice == Choice::Continuous);
    b.tap();
    assert(b.show().choice == Choice::Dark);
    b.hold();
    assert(!b.show().lit);
    b.hold(); // wake only
    assert(b.show().lit);
    b.tap();
    b.hold(); // missing draw
    b.tap();
    auto delayed = b.show(false);
    assert(delayed.choice == Choice::Calibrate);
    b.ticks(false, 50);
    b.board.displayed(delayed.revision); // already pressing when shown
    b.ticks(false, 40);
    b.ticks(true, 5);
    b.tap();
    b.show();
    b.ticks(false, 70);
    b.mode = lockout;
    b.ticks(false, 30);
    b.ticks(true, 5);
    assert(b.show().choice == Choice::Status);
    b.tap();
    assert(b.show().choice == Choice::Reset);
    b.hold(Request::Reset);
    b.mode = Mode::Muted;
    b.tap();
    assert(b.show().choice == Choice::Dark);
    b.tap();
    b.mode = listen;
    b.tap();
    b.show();
    b.ticks(false, 75);
    b.ticks(true, 1); // interrupted hold
    b.ticks(false, 10);
    b.ticks(true, 5);
    b.ticks(false, 4);
    b.t += 16000; // stalled polling cannot stand in for a measured hold
    b.ticks(false, 10);
    b.ticks(true, 5);
}

// No menu progress, draw completion or serial drain until after protection
// has received the input. No optional devices are constructed.
void blocked(Mode mode) {
    std::mutex mutex;
    std::condition_variable changed;
    int waiting = 0;
    bool done = false;
    auto stall = [&] {
        std::unique_lock<std::mutex> guard(mutex);
        ++waiting;
        changed.notify_all();
        changed.wait(guard, [&] { return done; });
    };
    std::thread menu(stall), lcd(stall), serial(stall);
    {
        std::unique_lock<std::mutex> guard(mutex);
        changed.wait(guard, [&] { return waiting == 3; });
    }
    constexpr Sample trigger = 48000;
    Adv a;
    assert(a.key(0, mode, 0x99).request == Request::None); // 5, held
    auto dark = draw(a, 100, mode, false);
    assert(!dark.lit);
    auto esc = a.key(trigger, mode, 0x81);
    assert(esc.request == Request::Stop && esc.sample == trigger);
    assert(a.key(trigger + 1, lockout, 25).request == Request::None);
    assert(a.key(trigger + 2, lockout, 0x81).request == Request::None);
    assert(a.key(trigger + 3, lockout, 1).request == Request::None);
    a.displayed(dark.revision);  // late completion must not confirm another action
    assert(!a.current_selection(dark.revision));
    auto result = draw(a, trigger + 4, lockout, false);
    assert(result.lit && result.choice == Choice::Status);

    Button b;
    b.ticks(true, 5);
    b.tap();
    b.tap();
    b.tap();
    b.tap();
    b.show();
    b.hold();
    b.mode = mode;
    assert(!b.show(false).lit);
    assert(b.t < trigger);
    auto button = b.board.poll(trigger, mode, false);
    assert(button.request == Request::Stop && button.sample == trigger);
    b.t = trigger + 160;
    b.mode = lockout;
    b.ticks(true, 1); // contact bounce
    b.ticks(false, 150);
    b.ticks(true, 5);
    assert(!b.show().lit);
    std::cout << "blocked menu,lcd,serial; optional devices absent; "
              << (mode == output ? "control" : "calibration")
              << " ADV Stop@" << esc.sample << " Atom Stop@" << button.sample << '\n';
    {
        std::lock_guard<std::mutex> guard(mutex);
        done = true;
    }
    changed.notify_all();
    menu.join();
    lcd.join();
    serial.join();
}

void result_priority() {
    // Confirm a visible local choice one tick AFTER the last draw. The
    // detector then changes. Its live data and the prior decision must coexist.
    for (const std::string next : {"live","lock","selection","dark","notice","unseen"}) {
        Adv adv;
        Frame f{};
        assert(adv.key(0,listen,143).request==Request::None);
        assert(adv.key(1,listen,15).request==Request::None);
        Status s{listen};
        assert(adv.frame(8000,s,f));
        if (next!="unseen") adv.displayed(f.revision);
        const auto action=adv.key(8128,listen,195);
        assert(action.request==(next=="unseen"?Request::None:Request::Enable));
        s.reason="uncalibrated";
        assert(!adv.frame(8128,s,f));
        assert(adv.key(8256,listen,67).request==Request::None);
        s.reason="silence";
        if (next=="lock") { s.mode=lockout; s.reason="transport"; }
        if (next=="selection") assert(adv.key(8500,listen,139).request==Request::None);
        if (next=="dark") assert(adv.key(8500,listen,153).request==Request::None);
        if (next=="notice") s.notice="Maintenance";
        assert(adv.frame(16000,s,f));
        const std::string text=render(f).lines;
        assert((text.find("Single blocked")!=std::string::npos)==(next=="live"));
        if (next=="lock") assert(text.find("transport")!=std::string::npos && text.find("Check cause")!=std::string::npos);
        if (next=="selection") assert(text.find("> Calibrate")!=std::string::npos && text.find("Probe may sound")!=std::string::npos);
        if (next=="dark") assert(text.empty());
        if (next=="notice") assert(text=="Maintenance");
        if (next=="live") {
            assert(text.find("silence")!=std::string::npos && text.find("-- Hz")!=std::string::npos);
            assert(std::string(render(f,32000).lines)=="Stale");
            assert(adv.frame(56128,s,f));
            assert(std::string(render(f).lines).find("blocked")==std::string::npos);
        }
    }
}

void trends_ui() {
    Frame f{};
    Adv adv;
    Status s{Mode::Waiting};
    s.single = true;
    s.candidate = true;
    Sample tick = ~Sample(0) - 3999;
    assert(adv.frame(tick, s, f));
    std::string first = render(f).lines;
    assert(first.find("Wait once") == 0 && first.find("-- Hz") != std::string::npos &&
           first.find("Candidate") != std::string::npos);
    assert(std::string(render(f, tick + 16000).lines) == "Stale");
    s.single = false;
    assert(!adv.frame(tick + 7999, s, f));
    assert(adv.frame(tick + 8000, s, f));
    assert(std::string(render(f).lines).find("Wait repeat") == 0);
    s.mode = Mode::Recur;
    s.remaining = 21;
    assert(adv.frame(12000, s, f));
    const std::string recurring=render(f).lines;
    assert(recurring.find("Recur 21s once") == 0);
#if ROOMTONE_LAUNCHER
    assert(recurring.find("Esc to stop and lock")!=std::string::npos);
#else
    assert(recurring.find("Esc to cancel")!=std::string::npos);
#endif
    s.mode = Mode::Listening;
    s.past = {true, true, 99.5f, -18};
    s.summary.count = 2;
    assert(adv.key(13000, s.mode, 163).request == Request::None);
    assert(adv.frame(20000, s, f) && f.choice == Choice::History);
    assert(std::string(render(f).lines).find("Ext 99.50 Hz\nMic -18.0 dBFS") != std::string::npos);
    assert(adv.key(21000, s.mode, 35).request == Request::None);
    assert(adv.key(22000, s.mode, 163).request == Request::None && adv.age() == 1);
    assert(adv.key(23000, s.mode, 35).request == Request::None);
    assert(adv.key(24000, s.mode, 169).request == Request::None);
    assert(adv.key(25000, s.mode, 41).request == Request::None);
    assert(adv.frame(28000, s, f) && f.choice == Choice::Clear);
    adv.displayed(f.revision);
    assert(adv.key(28001, s.mode, 195).request == Request::Clear);
    Button b;
    b.ticks(true, 5);
    for (int i = 0; i < 5; ++i) b.tap();
    assert(b.show().choice == Choice::Clear);
    b.hold(Request::Clear);
    for (int steps : {6,7}) {
        for(int i=0;i<steps;++i) b.tap();
        const auto option=steps==6?Choice::Network:Choice::Forget;
        const auto expected=steps==6?Request::Network:Request::Forget;
        assert(b.show().choice==option);
        b.hold(expected);
        Adv local;
        const unsigned code=steps==6?61:65;
        assert(local.key(0,listen,128+code).request==Request::None);
        assert(local.key(128,listen,code).request==Request::None);
        assert(draw(local,8000,listen).choice==option);
        assert(local.key(8128,listen,195).request==expected);
    }
}

int main() {
    result_priority();
    trends_ui();
    adv();
    atom();
    for (Mode wait : {Mode::Waiting, Mode::Recur, Mode::Withdraw}) {
        // Without a local exit key, expiration or a remote command
        // changes the mode but cannot light the display.
        for (Mode next : {listen, lockout}) {
            Adv asleep;
            assert(asleep.key(0, wait, 128 + 25).request == Request::None);
            assert(!draw(asleep, 100, wait, false).lit);
            assert(!draw(asleep, 8100, next, false).lit);
        }
        Adv a;
        assert(a.key(0, wait, 129).request == Request::Cancel);
        assert(a.key(1, wait, 1).request == Request::None);
        assert(a.key(2, wait, 31).request == Request::None);
        Button b;
        b.ticks(true, 5);
        b.mode = wait;
        auto cancel = b.board.poll(b.t, wait, false);
        assert(cancel.request == Request::Cancel && cancel.sample == b.t);
        b.t += 160;
        b.ticks(true, 5);
        assert(b.show().choice == Choice::Status);
    }
    for (int ticks : {3, 1, 4}) {
        rapid_stop(output, ticks);
        rapid_stop(probe, ticks);
    }
    blocked(output);
    blocked(probe);
}
