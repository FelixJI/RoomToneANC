#include "../../firmware/ui/font5x7.h"
#include "../../firmware/ui/panel.h"
#include <cassert>
#include <initializer_list>
#include <cstring>

int main() {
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
