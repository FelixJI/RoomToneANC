#include "../../host/plant/path.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
using namespace simulation;
using roomtone::Control;
using roomtone::Tracker;

enum class Change { glide, swing, outside, phase, path, missing, rival, modulated, jump, biased, slow_level, swell, gentle, close_rival, drop, step, edge, beyond };

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// The source phase is integrated sample by sample, independently of the
// control oscillator. A constant lead-in allows single-tone confirmation.
bool trial(double hz, double shift, int delay, Change change) {
    constexpr int start = 16*rate, event = 30*rate, end = 36*rate;
    const roomtone::Context context{1, 1};
    const IQ gain = std::polar(1., 0.8);
    Path plant(gain, delay);
    Control control;
    control.select(context);
    std::mt19937 noise(615);
    double angle = 0.7, base = 0, off = 0, on = 0;
    int stop = end;
    for (int first = 0; first < end; first += 128) {
        if (first == start) {
            require(control.enabled() && std::abs(control.command()) > .08, "no control before drift");
        }
        if (first == event) {
            if (change == Change::phase) angle += 0.8;
            if (change == Change::path) plant.transfer = -gain;
        }
        const IQ u = control.command();
        Tracker::Block mic;
        for (int i = 0; i < 128; ++i) {
            const int n = first+i;
            const double t = std::max(0., double(n-start)/rate);
            const double offset = change == Change::swing ? shift*std::sin(tau*t/16)
                                                         : shift*std::min(1., t/6);
            double source = 0.12*std::cos(angle);
            if (change == Change::step && n >= event) source *= 1.05;
            if (change == Change::modulated) source *= 1 + .001*std::sin(tau*t*2);
            if (change == Change::slow_level) source *= 1 + .001*std::sin(tau*t/8);
            if (change == Change::gentle) source *= 1 + .05*std::min(t/2, 1.);
            if (change == Change::drop) source *= 1 - .05*std::min(t/2, 1.);
            if (change == Change::swell) source *= 1 + .25*std::min(t/4, 1.);
            angle += tau*(hz+offset+(change == Change::jump && n >= event ? .12 : 0.))/rate;
            if (change == Change::missing && n >= event) source = 0;
            if (change == Change::close_rival && n >= event) source += .12*oscillator(hz+.04, n).real();
            if (change == Change::rival && n >= event) source += .12*oscillator(hz+1, n).real();
            const bool boundary = change == Change::edge || change == Change::beyond;
            source += (boundary ? 0 : .012)*(double(noise())/4294967296.0 - .5);
            mic[i] = static_cast<float>(source + plant.sample(u*oscillator(base,n)));
            if (n >= start+4*rate && n < event) {
                off += source*source;
                on += double(mic[i])*mic[i];
            }
        }
        const bool report = control.ingest(first, mic);
        if (control.fault()) {
            stop = first+128;
            require(!control.enabled() && control.command() == IQ{}, "fault left active output");
            break;
        }
        if (!base && report && control.estimate().confirmed()) {
            base = control.estimate().hz;
            control.enable(calibrate(plant, context, base - (change == Change::biased ? .04 : 0.), delay), true);
        }
        require(std::abs(control.command()) <= Control::limit+1e-12 &&
                std::abs(control.command()-u) <= Control::slew+1e-12, "limits");
    }
    std::cout << hz << " Hz shift=" << shift << " delay=" << delay << " case=" << int(change)
              << " end=" << double(stop)/rate << "s " << (control.fault()?control.fault():"active");
    if (stop >= event) std::cout << " paired=" << 10*std::log10(off/on) << " dB";
    std::cout << '\n';
    if (change == Change::swell)
        return stop > start && stop < event && control.fault() && !std::strcmp(control.fault(), "lost_lock");
    if (change == Change::beyond)
        return stop > start && stop < event && control.fault() && !std::strcmp(control.fault(), "frequency");
    if (change == Change::outside || change == Change::biased)
        return stop > start && stop <= start+5*rate && control.fault() &&
               !std::strcmp(control.fault(), "frequency");
    if (change == Change::glide || change == Change::swing || change == Change::modulated ||
        change == Change::slow_level || change == Change::gentle || change == Change::drop ||
        change == Change::edge)
        return control.enabled() && !control.fault() && off > 10*on;
    return control.fault() && stop > event && stop <= event+2*rate;
}
}

int main() {
    bool ok = true;
    for (int delay : {37, 1557}) {
        ok &= trial(99.1, .04, delay, Change::glide);
        ok &= trial(99.1, .050, delay, Change::edge);
        ok &= trial(99.1, .051, delay, Change::beyond);
        ok &= trial(93, -.04, delay, Change::glide);
        ok &= trial(100, .02, delay, Change::swing);
        ok &= trial(99.1, .08, delay, Change::outside);
        ok &= trial(99.1, .03, delay, Change::biased);
        ok &= trial(99.1, .02, delay, Change::modulated);
        ok &= trial(99.1, .02, delay, Change::slow_level);
        ok &= trial(99.1, .02, delay, Change::swell);
        ok &= trial(99.1, .03, delay, Change::gentle);
        ok &= trial(99.1, -.03, delay, Change::drop);
        for (auto fault : {Change::phase, Change::path, Change::missing, Change::rival, Change::jump, Change::close_rival, Change::step})
            ok &= trial(99.1, .03, delay, fault);
    }
    return ok ? 0 : 1;
}
