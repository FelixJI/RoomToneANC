#include "duplex.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
using namespace audio;

void zero(const Block& block) {
    assert(std::all_of(block.begin(), block.end(), [](float x) { return x == 0; }));
}

int main() {
    static_assert(rate == 16000 && period_us == 8000);
    SilentDuplex port;
    Block signal{};
    signal.fill(0.25f);
    auto stopped = [&](Reason reason) {
        assert(!port.status().running && port.status().reason == reason);
        zero(port.frame().input);
        zero(port.frame().output);
        assert(!port.tick(0, &signal, 1));
        assert(port.status().reason == reason);
    };
    auto start = [&] {
        assert(port.start(true));
        assert(port.status().blocks == 0 && port.status().samples == 0);
        zero(port.frame().input);
        zero(port.frame().output);
        assert(port.tick(0, &signal, period_us));
        assert(port.frame().input == signal);
        zero(port.frame().output);
    };

    stopped(Reason::reset);
    start();
    port.reset();
    stopped(Reason::reset);
    start();
    assert(!port.start(false));
    stopped(Reason::initialization);
    start();
    start();
    assert(!port.tick(2, &signal, 0));
    stopped(Reason::gap);
    start();
    assert(!port.tick(0, &signal, 0));
    stopped(Reason::gap);
    start();
    assert(!port.tick(1, &signal, period_us + 1));
    stopped(Reason::timeout);
    start();
    assert(!port.tick(1, nullptr, 0));
    stopped(Reason::disconnected);
    start();
    Block bad = signal;
    bad.back() = std::numeric_limits<float>::quiet_NaN();
    assert(!port.tick(1, &bad, 0));
    stopped(Reason::invalid);

    // No status consumer during the entire simulated minute.
    start();
    for (unsigned i = 1; i < 7500; ++i) {
        signal.front() = i / 8000.0f;
        assert(port.tick(i, &signal, period_us));
        const auto& f = port.frame();
        assert(f.sequence == i && f.first_sample == i * 128 && f.input == signal);
        zero(f.output);
    }
    assert(port.status().blocks == 7500 && port.status().samples == 960000);
    std::puts("7500 duplex blocks, TX silent; reset, init, gap, timeout, disconnect, invalid OK");
}
