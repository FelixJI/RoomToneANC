#include "../../dsp/control/control.h"
#include <cmath>
#include <iostream>
#include <random>

namespace {
using namespace roomtone;
constexpr int rate = Tracker::rate;
constexpr double pi = 3.141592653589793;

struct Scene {
    double hz, ratio, crest_s;
    unsigned seed = 1;
    double fan = .025, background = .004, fan_hz = 140;
    double fan_slope = 0, correlation = 0;
};

// Use exactly the same fan and background for the pair and its single-tone control.
float sample(Scene scene, int n, bool split, std::mt19937& rng, double& state) {
    const double gap = split ? .0025 : 0;
    const double x = n * (2*pi) / rate;
    const double phase = -pi * gap * scene.crest_s;
    const double low = std::cos((scene.hz - gap/2)*x + .81*scene.seed - phase);
    const double high = std::cos((scene.hz + gap/2)*x + .81*scene.seed + phase);
    const double sweep = .5 * scene.fan_slope * x * n / rate;
    const double fan = scene.fan * std::cos(scene.fan_hz*x + 1.37*scene.seed + sweep);
    const double rho = scene.correlation;
    state = rho*state + std::sqrt(1 - rho*rho) * (double(rng())/2147483648. - 1.);
    const double noise = scene.background * state;
    const double y = .12 * ((low + scene.ratio*high)/(1 + scene.ratio) + fan) + noise;
    return static_cast<float>(std::round(32768*y)/32768);
}

// Try the real control entry on every report, with a compatible synthetic model.
// After one quiet second the single tone needs fresh evidence to pass.
bool replay(Scene scene) {
    constexpr int split_end = 60*rate, restart = 61*rate;
    Control control;
    const Context context{1,1};
    control.select(context);
    std::mt19937 rng(scene.seed);
    int pending = 0;
    double state = 0;
    Tracker::Block mic;
    for (int first=0; first<restart+25*rate; first+=int(mic.size())) {
        if (first == restart) {
            rng.seed(scene.seed);
            state = 0;
        }
        for (int j=0; j<int(mic.size()); ++j) {
            const int n = first + j;
            if (n < split_end) mic[j] = sample(scene,n,true,rng,state);
            else if (n < restart) mic[j] = 0;
            else mic[j] = sample(scene,n-restart,false,rng,state);
        }
        const bool report = control.ingest(first,mic);
        if (control.fault() || control.enabled() || control.command()!=IQ{}) return false;
        if (!report) continue;
        const auto& e = control.estimate();
        if (e.end_sample <= split_end && e.valid && e.peak_pending &&
            Control::matches(scene.hz,e.hz)) ++pending;
        control.enable({context,scene.hz,0,IQ{1,0}});
        if (control.fault() || control.command()!=IQ{}) return false;
        if (!e.confirmed() && !control.enabled()) continue;
        const double seconds = double(e.end_sample)/rate;
        std::cout << scene.hz << " Hz ratio " << scene.ratio << " seed " << scene.seed
                  << " background " << scene.background << " pending " << pending
                  << " at " << seconds << " s confirmed " << e.confirmed()
                  << " enabled " << control.enabled() << '\n';
        return pending > 0 && e.confirmed() && control.enabled() &&
               e.end_sample >= restart+5*rate && e.end_sample <= restart+25*rate;
    }
    return false;
}
}  // namespace

int main() {
    bool passed = true;
    // Peak of uniform noise for a .12-amplitude sine at 10 dB SNR.
    const double background = .12 * std::sqrt(1.5 / 10);
    const double quieter = .12 * std::sqrt(1.5 / 100);
    // Both equal and unequal pairs reach the cumulative check. The first
    // 100 Hz case also challenges the fast path based on six flat crests.
    for (Scene scene : {Scene{93,1,6}, Scene{93,.85,12.5},
                        Scene{99.6,1,6}, Scene{99.6,.85,12.5},
                        Scene{100,1,3.5,615,.05,.0005},
                        // Near a quiet beat crest the first five seconds can
                        // pass even the single-peak checks. Cover unequal tones
                        // and an off-band companion under 16-bit quantization.
                        Scene{93,1,2.5,1,0,0},
                        Scene{93,.6,3.25,2,0,0},
                        Scene{99.6,1,3,3,0,0},
                        Scene{100,.6,2.5,90212,0,.0002},
                        Scene{94.137,.5,3.5,264381,.0025,.0002,140.125},
                        // A shallow downward bend at a beat maximum can
                        // hide in the scatter left by an off-band tone.
                        Scene{100,1,10,61,.025,.004,50},
                        Scene{94.137,.72,5.5,1540,.03,.0025,184.3},
                        Scene{90.77,1,11.5,1506,.067,.0025,184.3},
                        // A companion near twice the carrier can alternate
                        // between half-second bins and mask the beat crest.
                        Scene{93,1,9,13,.05,.0005,186},
                        Scene{93,.6,8.85,326651,.05,.0015,186.121},
                        Scene{107,.6,9.5,757588,.075,.005,214},
                        // The single tone must survive a drifting companion
                        // in correlated noise, or a slow tilt from an off-band tone.
                        Scene{106.415,.85,13.1,528731,.03,.004,53.1735,.003,.55},
                        Scene{91,1,10.3,576115,.04,.004,49.913,-.003,.85},
                        Scene{93,1,0,137,.08,.0009,50.02},
                        // Adjacent averages share a sample. Underestimating
                        // their noise can cost a whole confirmation cycle.
                        Scene{93,1,0,99,.02,quieter},
                        Scene{100,1,0,89,.02,background},
                        // Check fresh positive evidence near the deadline.
                        Scene{110,1,0,85,.02,background},
                        Scene{93,1,0,99,.02,background}}) {
        if (!replay(scene)) {
            std::cerr << "Unexpected clearance or recovery at " << scene.hz
                      << " Hz, ratio " << scene.ratio << ", seed " << scene.seed
                      << ", background " << scene.background << '\n';
            passed = false;
        }
    }
    return passed ? 0 : 1;
}
