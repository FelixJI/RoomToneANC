#include "../../firmware/ui/font5x7.h"
#include "../../firmware/ui/panel.h"
#include "../../firmware/web/owner.h"
#include <cassert>
#include <initializer_list>
#include <cstring>

template<class Board>
void guidance(Board& board, bool atom) {
    ui::Sample now=0;
    ui::Frame frame{};
    for (auto mode : {ui::Mode::Calibrating,ui::Mode::Controlling,ui::Mode::Withdraw,
                      ui::Mode::Waiting,ui::Mode::Recur,ui::Mode::Locked}) {
        for (bool single : {true,false}) {
            ui::Status state{mode};
            state.single=single;
            state.remaining=30;
            state.reason=mode==ui::Mode::Locked?"amplification":"recheck";
            state.summary.events=state.summary.faults=UINT64_MAX;
            state.summary.drops=UINT32_MAX;
            assert(board.frame(now,state,frame));
            now+=8000;
            auto text=ui::render(frame);
            web::show_pin(frame,text,10000001); // synthetic pairing-line layout only
            assert(std::strstr(text.lines,"Pair 10000000") && std::strstr(text.lines,"Fault 9999999+"));
            const bool cancelling=(mode==ui::Mode::Waiting || mode==ui::Mode::Recur)
                                    && (atom || !ui::Adv::capabilities.launcher_exit);
            const char* cue=mode==ui::Mode::Locked ? (atom?"Tap for reset":"4 selects reset")
                            : cancelling ? (atom?"Screen key to cancel":"Esc to cancel")
                            : (atom?"Screen key to stop":"Esc to stop");
            assert(std::strstr(text.lines,cue));
            assert(!std::strstr(text.lines,atom?"Esc":"Screen key"));
            if (mode==ui::Mode::Controlling || mode==ui::Mode::Withdraw)
                assert(std::strstr(text.lines,single?"once":"repeat"));
            assert(ui::raster(text.lines,atom?128:240,atom?128:135,
                              [](unsigned,const auto*,unsigned){return true;}));
        }
    }
}

int main() {
    ui::Atom atom;
    ui::Adv adv;
    guidance(atom,true);
    guidance(adv,false);
    for (unsigned width : {128u, 240u}) {
        unsigned rows = 0, ink = 0;
        auto draw = [&](unsigned y, const std::uint16_t* row, unsigned count) {
            assert(count == width && rows++ == y);
            for (unsigned x = 0; x < count; ++x) ink += row[x] != 0;
            return true;
        };
        assert(ui::raster("A", width, 128, draw));
        assert(rows == 128 && ink == 18);
        rows = ink = 0;
        ui::Frame frame{};
        frame.lit = true;
        frame.status.mode = ui::Mode::Locked;
        frame.choice = ui::Choice::Reset;
        const auto text = ui::render(frame);
        assert(std::strstr(text.lines, "Reset"));
        assert(ui::raster(text.lines, width, 128, draw) && ink > 18);
        assert(!ui::raster(text.lines, width, 128,
            [](unsigned y, const auto*, unsigned) { return y != 5; }));
        rows = ink = 0;
        assert(ui::raster("", width, 128, draw) && !ink);
    }
}
