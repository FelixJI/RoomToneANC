#include "../../host/plant/probe.h"
#include "../../host/plant/path.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
using namespace simulation;
constexpr runtime::Config route{runtime::Board::Atom, 1, audio::rate, 1, 1, 37};

void rejected(const Measurement& m, const char* expected) {
    assert(m.failure && !std::strcmp(m.failure, expected));
    assert(m.gain == IQ{} && !m.prominence_db);
}

void sequence() {
    // Exercise the very first block, both sides of the hand-off to
    // silence, the last verification block and a complete session.
    auto direct = route;
    direct.delay = 0;
    for (unsigned stop : {0u, 1u, 109u, 219u, 220u, 288u, 289u}) {
        unsigned next = 0;
        auto out = measure(direct, 93, [&](const runtime::Ticket& t, audio::Block& mic) {
            assert(t.first == next*128 && !t.enable && t.config == direct);
            assert(t.config.format == 16000);
            const IQ commands[] = {{.04,0},{-.04,0},{0,.04},{0,-.04},{}};
            const auto command = commands[std::min(4u,next/55)];
            assert(t.applied == command && t.probe_index == std::min(next,220u));
            assert(t.mode == (next < 220 ? runtime::Mode::Calibrating : runtime::Mode::Listening));
            if (next++ == stop) return false;
            for (unsigned i = 0; i < 128; ++i)
                mic[i] = float(std::real((command+.003)*oscillator(93,int(t.first+i))));
            return true;
        });
        assert(out.blocks == stop);
        if (stop == 289) {
            assert(next == 289 && !out.failure && std::abs(out.gain-1.) < 1.e-6);
            assert(std::abs(out.prominence_db-20*std::log10(.04/.003)) < .001);
        } else {
            assert(next == stop+1);
            rejected(out, "cancelled");
        }
    }
    auto clip = [](const auto&, audio::Block& a) { a[0] = 1; return true; };
    rejected(measure(route,93,clip), "clipping");
    for (double hz : {89.999,110.001}) rejected(measure(route,hz,clip), "invalid_config");
    auto changed = route;
    changed.format = 1;
    rejected(measure(changed,93,clip), "invalid_config");
    changed = route;
    changed.revision = 0;
    rejected(measure(changed,93,clip), "invalid_config");
}

// The gain and the ambient waveforms live only in the simulated room.
Measurement replay(double hz, double delta, double amp, double phase, bool linked, bool offset, bool out_of_band = false) {
    auto config = route;
    if (offset) config.delay = 1557;
    Path path(std::polar(linked ? 1. : 0., .8), config.delay);
    const double relative = delta > 1.6 ? tau*.7425 : tau*(.5-delta*.48);
    return measure(config, hz, [&](const auto& t, audio::Block& mic) {
        for (unsigned j = 0; j < mic.size(); ++j) {
            const int n = int(t.first+j);
            const double time = tau*(n/16000. + (offset ? .417 : 0));
            double x = amp*(std::cos(time*(hz-delta/2)+phase) +
                            std::cos(time*(hz+delta/2)+phase+relative));
            if (out_of_band) x += .06*std::sin(46.5*time) + .02*std::cos(188*time+phase);
            x += path.sample(t.applied*oscillator(hz,n));
            mic[j] = float(offset ? std::round(32768*x)/32768. : x);
        }
        return true;
    });
}

void controls() {
    for (double hz : {90.,93.,99.1,100.,110.}) {
        for (bool offset : {false,true}) {
            const auto m = replay(hz,0,0,0,true,offset);
            const double delay = offset ? 1557 : 37;
            assert(!m.failure && m.blocks == 289 && m.prominence_db > 10);
            assert(std::abs(m.gain - std::polar(1., .8-tau*hz*delay/16000.)) < (offset ? .0001 : 1.e-6));
            rejected(replay(hz,0,0,0,false,offset), "weak_path");
        }
    }
}

void check_refusal(const Measurement& m) {
    assert(!std::strcmp(m.failure,"weak_path") ||
           !std::strcmp(m.failure,"unstable_probe") ||
           !std::strcmp(m.failure,"background"));
    assert(m.gain == IQ{} && !m.prominence_db);
}

void beats(bool offset) {
    int pairs = 0, false_accept = 0, response = 0;
    for (double hz : {93.,99.1,100.}) {
        for (double gap : {1.1,4./2.48}) {
            for (double level : {.005,.015,.035}) {
                for (int p = 0; p < 16; ++p) {
                    const double angle = tau*p/16;
                    const auto absent = replay(hz,gap,level,angle,false,offset,offset);
                    const auto present = replay(hz,gap,level,angle,true,offset,offset);
                    ++pairs;
                    if (!absent.failure) ++false_accept;
                    else check_refusal(absent);
                    if (present.failure) check_refusal(present);
                    else {
                        ++response;
                        assert(present.blocks == 289 && std::isfinite(present.prominence_db));
                    }
                }
            }
        }
    }
    std::printf("Offset %d: %d paired backgrounds, %d false accepts, %d linked calibrations, %d rejected\n",
                int(offset), pairs, false_accept, response, pairs-response);
    // Preserve at least the linked results observed on both reference builds.
    assert(pairs == 288 && !false_accept && response >= (offset ? 45 : 76) && response < pairs);
}
}

int main() {
    sequence();
    controls();
    beats(false);
    beats(true);
}
