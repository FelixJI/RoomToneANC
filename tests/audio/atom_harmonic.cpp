#include "../../tools/bench/atom_mic/main/meter.h"
#include <cassert>
#include <cmath>
#include <cstring>

namespace {
constexpr double tau = 6.283185307179586;

template<class Wave>
meter::Page expect(const char* title, Wave wave, bool pcm = false) {
    hum::Scan scan;
    for (unsigned n = 0; n < hum::total; ++n) {
        audio::Block block{};
        const unsigned part = n < hum::settle ? 0 : (n-hum::settle)/hum::segment;
        for (unsigned i = 0; i < block.size(); ++i) {
            const double t = tau*(n*block.size()+i)/audio::rate;
            const auto x = wave(t, part);
            block[i] = float(pcm ? std::round(32768*x)/32768 : x);
        }
        scan.add(n, block);
    }
    const auto value = meter::reading(scan.finish());
    const auto page = meter::result(value, meter::Saved::memory);
    assert(!std::strcmp(page.rows[1], title));
    return page;
}

constexpr const char* labels[]{"REPEATED", "ALSO 0.5X", "ALSO 2X", "0.5X + 2X"};
}

int main() {
    for (double f : {90., 93., 99.6, 100., 110.}) {
        for (bool pcm : {false, true}) {
            for (double phase : {0., .7, 2.3, 4.4}) {
                for (unsigned mask = 0; mask < 4; ++mask) {
                    expect(labels[mask], [=](double t, unsigned) {
                        return .08*std::cos(f*t+phase) +
                               (mask&1 ? .025*std::cos(.5*f*t+.3-phase) : 0.) +
                               (mask&2 ? .04*std::cos(2*f*t+1+phase) : 0.);
                    }, pcm);
                }
            }
        }
    }
    // Nearby unrelated components and weak lines should not add a label.
    for (double other : {50., 200., 199.05, 49.63}) {
        expect("REPEATED", [=](double t, unsigned) {
            return .08*std::cos(99.6*t) + .04*std::cos(other*t+.2);
        });
    }
    expect("REPEATED", [](double t, unsigned) {
        return .08*std::cos(93*t) + .04*std::cos(188*t) +
               .003*(std::cos(46.5*t)+std::cos(186*t));
    });
    for (unsigned active = 0; active < 3; ++active) {
        expect("REPEATED", [=](double t, unsigned w) {
            return .08*std::cos(93*t) +
                   (active == w ? .04*(std::cos(46.5*t)+std::cos(186*t)) : 0.);
        });
    }
    // A 1780 Hz tone can alias near 220 Hz with more power than a
    // genuine 2x peak. Include a real weak anchor in each trial.
    for (double f : {90., 99.6, 110.}) {
        for (double ratio : {.5, 2.}) {
            for (double image : {2000-ratio*f, 2000+ratio*f}) {
                expect("REPEATED", [=](double t, unsigned) {
                    return .0003*std::cos(f*t)+.2*std::cos(image*t+.3);
                }, true);
            }
        }
    }
    expect("VARIABLE", [](double t, unsigned w) {
        return (w ? .08*std::cos(93*t) : 0.)+.04*std::cos(186*t);
    });
    expect("UNCERTAIN", [](double t, unsigned w) {
        return .08*std::cos((w ? 93 : 97)*t)+.04*std::cos(186*t);
    });
    expect("UNCERTAIN", [](double t, unsigned) {
        return .08*(std::cos(99.875*t)+std::cos(100*t))+.04*std::cos(200*t);
    });
    for (double f : {93., 99.6}) {
        expect("TWO PEAKS", [=](double t, unsigned) {
            return .08*(std::cos(f*t)+std::cos((f == 93 ? 94 : 100)*t)) +
                   .04*(std::cos(.5*f*t)+std::cos(2*f*t));
        });
    }
    // The strongest line can be below the anchor band.
    for (double f : {90., 110.}) {
        expect(labels[3], [=](double t, unsigned) {
            return .04*std::sin(f*t)+.12*std::sin(.5*f*t)+.025*std::sin(2*f*t);
        });
    }
    // Only 2x persists throughout the two follow-up windows.
    expect("ALSO 2X", [](double t, unsigned w) {
        return .04*std::sin(96*t) + (w < 2 ? .03*std::sin(48*t) : 0.) +
               (w > 0 ? .03*std::sin(192*t) : 0.);
    });
    // A much stronger line places a Hann sidelobe at the expected peak.
    expect("REPEATED", [](double t, unsigned) {
        return .01*std::sin(96*t)+.40*std::sin(193.18*t);
    });
    // Symmetric sidebands may look like one central peak over 2 s.
    // With no carrier at 48 or 192 Hz, the wide crest is inconclusive.
    for (double side : {.25, .30}) {
        expect("REPEATED", [=](double t, unsigned) {
            const double u = t - .4*tau;
            const double mod = side == .25 ? std::sin(side*u) : std::cos(side*u);
            return .04*std::sin(96*u)+.04*mod*(std::cos(48*u)+std::cos(192*u));
        });
    }
    expect("UNCERTAIN", [](double t, unsigned) {
        return .04*(1+.9*std::cos(t))*std::sin(96*t) +
               .03*std::sin(48*t) + .02*std::sin(192*t);
    });
    expect("TWO PEAKS", [](double t, unsigned) {
        return .04*std::sin(96*t)+.035*std::sin(97*t)+.05*std::sin(48*t)+.04*std::sin(194*t);
    });
    // A DC offset and two quantization codes manufacture a strong 2x.
    expect("REPEATED", [](double t, unsigned) {
        return std::round(.4+.2*std::sin(96*t))/32768.;
    });
    for (bool pcm : {false,true}) {
        // With a null at the boundary, each 2 s window has an apparently
        // narrow line but the two observations are opposite in phase.
        for (double side : {.16, .20, .22}) {
            expect("REPEATED", [=](double t, unsigned) {
                const double u = t - .4*tau;
                return .08*std::cos(99.6*u) + .04*std::sin(side*(u-4*tau)) *
                       (std::cos(49.8*u)+std::cos(199.2*u));
            }, pcm);
        }
        // A broken 2x line must not discard the continuous half-frequency.
        expect("ALSO 0.5X", [](double t, unsigned w) {
            return .08*std::cos(93*t)+.03*std::cos(46.5*t)+(w == 2 ? -.03 : .03)*std::cos(186*t);
        }, pcm);
        // Keep near matches despite sub-bin motion. Quantize the small
        // negative change once so the display and serial output agree.
        const auto page = expect(labels[3], [](double t, unsigned w) {
            return (w == 2 ? .997 : 1.)*.08*std::cos(99.6*t) +
                   .03*(std::cos(49.88*t)+std::cos(199.12*t));
        }, pcm);
        assert(!std::strcmp(page.rows[5], "+0.0 DB"));
    }
    // A gently drifting set of three lines under changing amplitude.
    expect(labels[3], [](double t, unsigned) {
        const double phase = t * (99.4 + .03*t/tau);
        return .00016 * (1+.2*std::cos(.25*t)) *
               (std::cos(phase)+.5*std::cos(.5*phase)+.6*std::cos(2*phase));
    }, true);
}
