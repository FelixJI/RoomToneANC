// Private line protocol for the offline host.evaluate probe command.
#include "probe.h"
#include "path.h"
#include <iomanip>
#include <iostream>
#include <string>

namespace {
using namespace simulation;
constexpr runtime::Config config{runtime::Board::Atom, 1, audio::rate, 1, 1, 37};

Measurement run(const std::string& scene, double hz, unsigned trial) {
    double gain = 1, phase = .8, ambient = .003, split = 0;
    if (scene == "silent") gain = 0;
    else if (scene == "beats" || scene == "moving") {
        split = 4./2.48;
        ambient = scene == "beats" ? .005 : .015;
        if (scene == "beats") gain = 0;
    } else if (scene == "masked") ambient = .013;
    else if (scene == "gain") {
        if (trial == 3) gain = 1.35;
    } else if (scene == "phase" || scene == "wrap") {
        // Put the observed angles on either side of the phase cut.
        const double third = scene == "phase" ? 155 : 180;
        const double angle = trial == 1 ? 179 : trial == 2 ? -179 : third;
        phase = tau*(angle/360 + hz*config.delay/rate);
    } else if (scene != "reference" && scene != "background" && scene != "stop") {
        return {"unknown", 0};
    }

    Path path(std::polar(gain, phase), config.delay);
    const double angle = .7 + tau*(trial-1)/3;
    return measure(config, hz, [&](const runtime::Ticket& t, audio::Block& mic) {
        if (scene == "stop" && trial == 3 && t.probe_index == runtime::probes/2) return false;
        const double change = scene == "background" && t.mode == runtime::Mode::Listening ? .02 : 0;
        for (unsigned i = 0; i < mic.size(); ++i) {
            const int n = int(t.first+i);
            const double time = tau*n/rate;
            double noise = (ambient+change)*std::cos(time*(hz-split/2)+angle);
            if (split) noise += ambient*std::cos(time*(hz+split/2)+angle+tau*.7425);
            const double sample = noise + path.sample(t.applied*oscillator(hz,n));
            mic[i] = float(std::round(sample*32768)/32768.);
        }
        return true;
    });
}
}

int main() {
    std::cout << std::setprecision(17);
    std::string scene;
    unsigned mhz, trial;
    while (std::cin >> scene >> mhz >> trial) {
        const double hz = mhz/1000.;
        if (!roomtone::in_band(hz) || trial < 1 || trial > 3) return 1;
        const auto m = run(scene, hz, trial);
        std::cout << scene << ' ' << mhz << ' ' << trial << ' ' << config.path << ' '
                  << config.revision << ' ' << m.blocks << ' ' << (m.failure ? m.failure : "ok");
        if (!m.failure)
            std::cout << ' ' << m.prominence_db << ' ' << 20*std::log10(std::abs(m.gain))
                      << ' ' << std::arg(m.gain)*360/tau;
        std::cout << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
