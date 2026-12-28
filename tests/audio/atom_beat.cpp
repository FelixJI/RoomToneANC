#include "../../tools/bench/atom_mic/main/hum.h"
#include <cassert>
#include <cmath>
#include <random>

namespace {
constexpr double tau = 6.283185307179586, level = .00016;

double tone(double hz, double t, double phase = 0) {
    return std::sin(tau*hz*t + .7 + phase);
}

template<class Wave>
auto run(Wave wave, bool noisy = false, unsigned phase = 0) {
    hum::Scan scan;
    std::mt19937 rng(615u + phase);
    double noise = 0;
    for (unsigned n = 0; n < 800; ++n) {
        audio::Block block{};
        for (unsigned i = 0; i < block.size(); ++i) {
            const double t = (n*block.size()+i)/16000.;
            if (noisy) noise = .975*noise + .22*(double(rng())/4294967296. - .5);
            const double x = wave(t) + 1.2*level*noise;
            block[i] = float(std::round(32768*x)/32768.);
        }
        scan.add(n, block);
    }
    return scan.finish();
}

auto pair(double low, double high, double ratio, unsigned phase = 0, bool noisy = false) {
    return run([=](double t) {
        return level*(tone(low,t) + ratio*tone(high,t,tau*phase/16));
    }, noisy, phase);
}

void expect(double low, double high, double ratio, unsigned phase = 0, bool noisy = false) {
    const auto r = pair(low,high,ratio,phase,noisy);
    assert(!r.stable && !r.beat.uncertain);
    const auto& b = r.beat;
    assert(b.detected() && b.low100 < b.high100);
    assert(std::abs(b.low100 - std::round(100*low)) <= 5);
    assert(std::abs(b.high100 - std::round(100*high)) <= 5);
    const double period100 = std::round(100/(high-low));
    assert(std::abs(b.period100 - period100) <= .1*period100);
}
}

int main() {
    for (unsigned phase = 0; phase < 16; ++phase) {
        for (bool noisy : {false,true}) {
            expect(93,94,1,phase,noisy);
            expect(99.6,100,1,phase,noisy);
        }
    }
    expect(93,94,.6);
    expect(99.6,100,.6);
    assert(!pair(93,94,.4).beat.detected());
    assert(!pair(99.6,100,.4).beat.detected());
    for (unsigned phase = 0; phase < 16; ++phase) {
        // The 8 s beat does not complete in this record. An obvious
        // swing should prompt a recheck, not a period or stable result.
        const auto r = pair(99.875,100,1,phase);
        assert(!r.beat.detected() && !r.stable);
    }
    assert(!pair(89.75,90.75,1).beat.detected());
    assert(!pair(109.5,110.5,1).beat.detected());
    assert(!pair(99.8,100,1).beat.detected());

    assert(!run([](double t) { return level*tone(100,t); }).beat.detected());
    assert(run([](double t) { return level*(1+3*t/6.4)*tone(99.6,t); }).stable);
    // Integrate a linear sweep from 99 to 100 Hz over 6.4 seconds.
    assert(!run([](double t) { return level*tone(99 + .5*t/6.4,t); }).beat.detected());
    for (double hz : {.4,1.}) {
        assert(!run([=](double t) {
            return level*(1 + std::cos(tau*hz*t))*tone(100,t);
        }).beat.detected());
    }
    assert(!run([](double t) { return level*(tone(93,t)+tone(94,t)+tone(96,t)); }).beat.detected());
    // Switch frequencies halfway through the measured interval, preserving phase.
    assert(!run([](double t) {
        return level*tone(93,t,t > 3.4 ? tau*(t-3.4) : 0.);
    }).beat.detected());
    for (bool noisy : {false,true})
        assert(!run([](double) { return 0.; }, noisy).beat.detected());

    // The fan fundamental and higher harmonics must not substitute for
    // the target pair. Keep them present in the positive control too.
    for (bool include : {false,true}) {
        const auto r = run([=](double t) {
            const double fan = 3*tone(46.5,t) + .8*tone(186,t) + .6*tone(188,t) +
                               .35*tone(279,t) + .4*tone(282,t);
            return level*(8*fan + (include ? tone(93,t)+tone(94,t) : 0.));
        },true);
        assert(r.beat.detected() == include);
    }

    // These high tones would fold onto 93/94 Hz after naive 8:1 decimation.
    assert(!run([](double t) { return .2*(tone(2000-93,t)+tone(2000-94,t)); }).beat.detected());
    assert(!run([](double t) { return level*tone(93,t)+.2*tone(2000-94,t); }).beat.detected());
}
