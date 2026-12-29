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

enum class Change {
    glide, swing, outside, phase, path, missing, rival, modulated, jump, biased,
    slow_level, swell, gentle, close_rival, drop, step, edge, beyond,
    fade_in, split, band_excursion, at_limit, muted_input, weak_echo, quiet_path, small_step, first_step,
    noisy_onset, ramp_step, steady, noisy_steady, coherent_echo, grid_echo, quiet_control
};

enum class Background { uniform, gaussian, correlated };
enum class FollowUp { none, step, silence, split, flat_split, tilted_split, rising_split, second_ramp };

struct Variation {
    unsigned seed = 615;
    double level = 0;   // Fractional step, or ramp before splitting the source.
    double neighbour = 0;  // Offset from the original carrier, in Hz.
    int start_ms = 16000;
    double background = .0002;  // Uniform noise width after the microphone fades.
    double noise = .012;        // Uniform noise width before any fade.
    double scale = 1;           // Scale the source and path together, keeping the command comparable.
    double prior = 0;           // Earlier 2 s level ramp, as a fraction of the original amplitude.
    double ramp_start = 13.9;
    int enable_ms = 0;     // Earliest time the user grants permission.
    int step_ms = 0;       // From first TX for ramp_step, otherwise from grant.
    Background kind = Background::uniform;
    double phase = .7;
    double neighbour_level = .0003;
    bool same_background = false;
    int before_event = 14;  // Seconds between start and withdrawal.
    unsigned pcm_bits = 0;
    double modulation_hz = 0;
    FollowUp follow_up = FollowUp::none;
};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// The source phase is integrated sample by sample, independently of the
// control oscillator. A constant lead-in allows single-tone confirmation.
bool trial(double hz, double shift, int delay, Change change, const char* name, Variation v) {
    static_assert(rate % 1000 == 0);
    const int start = v.start_ms*(rate/1000), event = start+v.before_event*rate, end = event+6*rate;
    require(v.pcm_bits <= 24, "unsupported rounding depth");
    const double scale = v.pcm_bits ? 1u << (v.pcm_bits - 1) : 0;
    const int scoring = std::max(start, event-10*rate);
    require(start % 128 == 0, "lead-in must end on a block boundary");
    const roomtone::Context context{1, 1};
    const IQ gain = std::polar(v.scale, 0.8);
    Path plant(gain, delay);
    Control control;
    control.select(context);
    std::mt19937 noise(v.seed);
    double angle = v.phase, base = 0, off = 0, on = 0, colored = 0;
    const int ramp_after = v.step_ms*(rate/1000);
    const int step_after = ramp_after / 128 * 128;
    const double bias = change == Change::biased ? .04 : change == Change::at_limit ? .05 : 0;
    const bool coherent = change == Change::coherent_echo || change == Change::grid_echo;
    const bool fade = change == Change::muted_input || change == Change::weak_echo ||
                      change == Change::quiet_path || coherent;
    int stop = end, first_tx = -1, last_tx = -1, armed = -1;
    int reductions = 0;
    double peak_change = 0;
    for (int first = 0; first < end; first += 128) {
        if (first == start) {
            require(control.enabled() && std::abs(control.command()) > .08, "no control before drift");
        }
        if (first == event) {
            if (change == Change::phase) angle += 0.8;
            if (change == Change::path) plant.transfer = -gain;
        }
        const IQ u = control.command();
        if (u != IQ{}) {
            if (first_tx < 0) first_tx = first;
            last_tx = first + 127;
        }
        if (first >= start && (first < event || v.follow_up == FollowUp::second_ramp))
            require(u != IQ{} && control.estimate().confirmed(), "uncontrolled scoring block");
        Tracker::Block mic;
        for (int i = 0; i < 128; ++i) {
            const int n = first+i;
            const double t = std::max(0., double(n-start)/rate);
            const double offset = change == Change::band_excursion ? (n >= start && t < 2 ? shift : 0.)
                                : change == Change::swing ? shift*std::sin(tau*t/16)
                                : shift*std::min(1., t/6);
            double source = 0.12*v.scale*std::cos(angle);
            // The same total amplitude and phase at the split. No noise step.
            if (change == Change::split) {
                // The ramp ends one report before the split, at 15.9 s.
                const double ramp = std::clamp((double(n)/rate-13.9)/2, 0., 1.);
                source *= (1 + v.level*ramp)*std::cos(tau*.0025*t);
            }
            if (change == Change::small_step) {
                const double ramp = std::clamp((double(n)/rate-v.ramp_start)/2, 0., 1.);
                source *= 1 + v.prior*ramp + (n >= start ? v.level : 0.);
            }
            if ((change == Change::first_step || change == Change::noisy_onset) &&
                armed >= 0 && n >= armed + step_after)
                source *= 1 + v.level;
            // Choose the first command before changing the source.
            // Keep sub-block offsets, including the half-report cases.
            if (change == Change::ramp_step && first_tx >= 0 && n >= first_tx + ramp_after)
                source *= 1 + v.level;
            if (change == Change::step && n >= event) source *= 1.05;
            if (change == Change::quiet_control) {
                if (v.prior)
                    source *= 1 + v.prior*std::clamp((double(n)/rate-v.ramp_start)/2, 0., 1.);
                if (v.level) source *= 1 + v.level*std::sin(tau*t*v.modulation_hz);
                if (n >= event && v.follow_up != FollowUp::none) {
                    const double elapsed = double(n-event)/rate;
                    // Two symmetric tones start at the same total pressure.
                    // Add a quadrature term to start away from the beat maximum.
                    const double slope = tau*.000397887*elapsed;
                    switch (v.follow_up) {
                    case FollowUp::step: source *= 1.01; break;
                    case FollowUp::silence: source = 0; break;
                    case FollowUp::split: source *= std::cos(tau*.0025*elapsed); break;
                    case FollowUp::flat_split: source *= std::cos(tau*.00065*elapsed); break;
                    case FollowUp::tilted_split: source *= std::cos(slope) - std::sin(slope); break;
                    case FollowUp::rising_split: source *= std::cos(slope) + std::sin(slope); break;
                    case FollowUp::second_ramp: source *= 1 + .02*std::min(1., elapsed/3); break;
                    case FollowUp::none: break;
                    }
                }
            }
            if (change == Change::modulated) source *= 1 + .001*std::sin(tau*t*2);
            if (change == Change::slow_level) source *= 1 + .001*std::sin(tau*t/8);
            if (change == Change::gentle) source *= 1 + .05*std::min(t/2, 1.);
            if (change == Change::drop) source *= 1 - .05*std::min(t/2, 1.);
            if (change == Change::swell) source *= 1 + .25*std::min(t/4, 1.);
            angle += tau*(hz+offset+(change == Change::jump && n >= event ? .12 : 0.))/rate;
            if (change == Change::missing && n >= event) source = 0;
            if (change == Change::close_rival && n >= event) source += .12*oscillator(hz+.04, n).real();
            if (change == Change::rival && n >= event) source += .12*oscillator(hz+1, n).real();
            const double elapsed = double(n-event)/rate;
            if (change == Change::fade_in && n >= event)
                source += .12*std::min(1., elapsed/2)*oscillator(hz+1, n).real();
            const bool boundary = change == Change::edge || change == Change::beyond;
            // Keep the same expected power as uniform noise. Explicit
            // transforms keep these trials comparable across standard libraries.
            double draw = double(noise())/4294967296.0 - .5;
            if (v.kind == Background::gaussian) {
                const double radius = std::sqrt(-std::log(1 - (noise()+.5)/4294967296.0)/6.);
                draw = radius * std::cos(tau * draw);
            } else if (v.kind == Background::correlated) {
                colored = .6*colored + .8*draw;
                draw = colored;
            }
            source += (boundary ? 0 : v.noise)*draw;
            const double echo = plant.sample(u*oscillator(base,n));
            double sample = source + echo;
            if (fade && n >= event) {
                const double f = std::min(1., elapsed);
                const bool weak = change == Change::weak_echo || coherent;
                const double path = weak ? .002 : .006;
                const double floor = change == Change::muted_input ? 0. :
                    path * echo + v.background*(v.same_background ? draw : double(noise())/4294967296.0 - .5);
                const double neighbour = coherent
                    ? v.neighbour_level*std::real(oscillator(hz, n)*std::polar(1., v.phase))
                    : v.neighbour ? v.neighbour_level*oscillator(hz + v.neighbour, n).real() : 0.;
                sample = (1-f)*sample + f*(floor + neighbour);
            }
            if (scale) sample = std::round(scale*sample) / scale;
            mic[i] = static_cast<float>(sample);
            if (n >= scoring && n < event) {
                off += source*source;
                on += double(mic[i])*mic[i];
            }
        }
        const bool report = control.ingest(first, mic);
        if (control.fault()) {
            stop = first+128;
            require(!control.enabled() && control.command() == IQ{}, "fault left active output");
            const auto fault = control.fault();
            control.enable({context, base, delay, gain});
            require(control.fault() == fault && !control.enabled() && control.command() == IQ{},
                    "fault did not latch");
            break;
        }
        if (!base && report && control.estimate().confirmed() && first+128 >= v.enable_ms*(rate/1000)) {
            base = control.estimate().hz;
            control.enable(calibrate(plant, context, base - bias, delay), true);
            if (control.enabled()) armed = first+128;
        }
        if (change == Change::quiet_control && first >= start &&
            (!v.prior || first+128 < v.ramp_start*rate))
            peak_change = std::max(peak_change, std::abs(control.command()-u));
        if (change == Change::steady && first_tx >= 0 && first >= first_tx + 12*rate)
            require(std::abs(control.command()-u) < .002, "unexpected steady modulation");
        if (change == Change::swing && first >= start && std::abs(control.command()) < .97*std::abs(u))
            require(++reductions <= 1, "repeated gain dips during a slow sweep");
        if (change == Change::noisy_steady && first >= start)
            require(std::abs(std::abs(control.command())-std::abs(u)) < .002,
                    "unexpected amplitude check on a steady input");
        require(std::abs(control.command()) <= Control::limit+1e-12 &&
                std::abs(control.command()-u) <= Control::slew+1e-12, "limits");
    }
    std::cout << hz << " Hz shift=" << shift << " delay=" << delay
              << " " << name << " seed=" << v.seed << " level=" << v.level
              << " neighbour=" << v.neighbour << " start_ms=" << v.start_ms
              << " background=" << v.background << " noise=" << v.noise << " scale=" << v.scale
              << " enable_ms=" << v.enable_ms << " step_ms=" << v.step_ms << " kind=" << int(v.kind)
              << " phase=" << v.phase << " pcm_bits=" << v.pcm_bits << " modulation_hz=" << v.modulation_hz
              << " neighbour_level=" << (v.neighbour || coherent ? v.neighbour_level : 0)
              << " prior=" << v.prior << " ramp_start=" << v.ramp_start << " armed=" << armed << " tx=[" << first_tx << "," << last_tx << "]"
              << " end=" << double(stop)/rate << "s " << (control.fault()?control.fault():"active");
    if (change == Change::quiet_control)
        std::cout << " peak_change=" << peak_change << " follow_up=" << int(v.follow_up);
    if (stop >= event) std::cout << " residual=" << on/(event-scoring)
                                 << " paired=" << 10*std::log10(off/on) << " dB";
    std::cout << '\n';
    if (change == Change::ramp_step) {
        const int onset = first_tx + ramp_after;
        // In the added 10 dB Gaussian mid-ramp cases, allow 1.5 s.
        // Keep the original 1 s bound for every first-command step.
        const int timeout = v.kind == Background::gaussian && ramp_after ? 3*rate/2 : rate;
        return armed >= 0 && first_tx > armed && first_tx <= armed+5*rate+128 &&
               stop > onset && stop <= onset+timeout && last_tx == stop-1 &&
               control.fault() && !std::strcmp(control.fault(), "lost_lock");
    }
    if (change == Change::first_step)
        return armed >= 0 && stop > armed && stop <= armed+rate/10+128 && first_tx < 0 &&
               control.fault() && !std::strcmp(control.fault(), "lost_lock");
    if (change == Change::noisy_onset) {
        const int deadline = armed + (v.kind == Background::uniform ? 2 : 5)*rate + 128;
        if (v.level != 0)
            return armed >= 0 && stop > armed + step_after && stop <= deadline && first_tx < 0 &&
                   control.fault() && !std::strcmp(control.fault(), "lost_lock");
        require(armed >= 0 && first_tx > armed+rate/10+128 && first_tx <= deadline,
                "missing silent verification or late start");
    }
    require(first_tx >= 0 && last_tx == stop-1, "missing output before stop");
    if (change == Change::split)
        return stop > start && stop <= start+43*rate/10 && control.fault() &&
               !std::strcmp(control.fault(), "lost_lock");
    if (change == Change::small_step)
        return stop > start && stop <= start+rate && control.fault() &&
               !std::strcmp(control.fault(), "lost_lock");
    if (change == Change::band_excursion)
        return stop > start && stop <= start+2*rate && control.fault();
    if (change == Change::grid_echo)
        return stop > event+rate && stop < event+3*rate && control.fault() &&
               !std::strcmp(control.fault(), "mismatch");
    if (change == Change::coherent_echo) return stop > event && stop < event+3*rate && control.fault();
    if (change == Change::quiet_control) {
        if (v.follow_up == FollowUp::second_ramp)
            return control.enabled() && !control.fault() && stop == end;
        if (v.follow_up != FollowUp::none) {
            const bool slow = v.follow_up == FollowUp::flat_split || v.follow_up == FollowUp::rising_split;
            const int deadline = slow ? 43*rate/10 :
                                 v.follow_up == FollowUp::split ? rate : rate/4;
            return stop > event && stop <= event+deadline && control.fault() &&
                   !std::strcmp(control.fault(), "lost_lock");
        }
        if (control.enabled() && !control.fault() && off > 2400*on &&
            peak_change < (v.noise ? .00008 : .00001)) return true;
        std::cerr << "FAILED " << name << " " << hz << " Hz seed=" << v.seed
                  << " delay=" << delay << " ramp=" << v.prior << " peak_change=" << peak_change << '\n';
        return false;
    }
    if (fade) return stop > event && stop <= event+3*rate && control.fault();
    if (change == Change::swell)
        return stop > start && stop < event && control.fault() && !std::strcmp(control.fault(), "lost_lock");
    if (change == Change::beyond)
        return stop > start && stop < event && control.fault() && !std::strcmp(control.fault(), "frequency");
    if (change == Change::outside || change == Change::biased)
        return stop > start && stop <= start+5*rate && control.fault() &&
               !std::strcmp(control.fault(), "frequency");
    if (change == Change::steady || change == Change::noisy_steady || change == Change::noisy_onset ||
        change == Change::glide || change == Change::swing ||
        change == Change::modulated ||
        change == Change::slow_level || change == Change::gentle || change == Change::drop ||
        change == Change::edge || change == Change::at_limit)
        return control.enabled() && !control.fault() && off > 10*on;
    return control.fault() && stop > event && stop <= event+2*rate;
}

// Isolate the decision to request a response check. A small alternating
// command reaches the microphone for six seconds, then may stop reaching
// it. Each report supplies its actual carrier projections to the observer.
enum class Response { normal, flat, disconnected, finer, off_grid, reset, level, phase };

void observe_response(unsigned bits, Response scene, double fixed_codes = 0) {
    roomtone::QuantizedResponse observer;
    const double scale = 1u << (bits-1);
    const IQ tone = std::polar(.12, .7);
    const double ratio = 1 / (1 + 50 / 1.000001);
    const IQ residual = tone * ratio;
    bool requested = false;
    for (int r = 0, n = 0; r < 90; ++r) {
        const IQ echo = residual - tone + (r%2 ? 1. : -1.) * IQ{.02, .02} / scale;
        roomtone::Projection mic, source;
        const int count = r%2 ? 1536 : 1664;
        for (int j = 0; j < count; ++j, ++n) {
            const IQ carrier = oscillator(97.8, n);
            const bool flat = scene == Response::flat || (r >= 60 && scene != Response::normal);
            double x = std::round(std::real((flat ? residual : tone + echo)*carrier)*scale) / scale;
            if (r == 65 && j == 71) {
                if (scene == Response::finer) x += .5 / scale;
                if (scene == Response::off_grid) x += 1. / 16777216;
            }
            IQ predicted = echo;
            if (r >= 60 && (scene == Response::level || scene == Response::phase)) {
                // A gradual change in one quadrature can explain a flat mic.
                const double amount = (n - 6*rate) * .05 / scale / rate;
                const double direction = scene == Response::level ? .7 : .7+tau/4;
                predicted = residual - tone - std::polar(amount, direction)
                            - (fixed_codes/scale) * std::polar(1., direction+tau/4);
            }
            const double d = x - std::real(predicted * carrier);
            observer.observe(x, d, carrier);
            mic.add(x, carrier);
            source.add(d, carrier);
        }
        const IQ e = mic.value(), d = source.value();
        if (r == 65 && scene == Response::reset) observer.reset();
        if (observer.suspect(e, d, e/d - ratio)) {
            require(r >= 60 && scene == Response::disconnected, "unjustified response check");
            requested = true;
            break;
        }
    }
    require(requested == (scene == Response::disconnected), "missed response check");
}
}

int main() {
    bool ok = true;
    for (int delay : {37, 1557}) {
        auto run = [&](const char* name, Change change, double hz, double shift = 0, Variation v = {}) {
            if (!trial(hz, shift, delay, change, name, v)) {
                std::cerr << "FAILED " << name << " " << hz << " Hz shift=" << shift
                          << " delay=" << delay << " seed=" << v.seed << " level=" << v.level
                          << " neighbour=" << v.neighbour << " start_ms=" << v.start_ms
                          << " background=" << v.background << " noise=" << v.noise << " scale=" << v.scale
                          << " enable_ms=" << v.enable_ms << " step_ms=" << v.step_ms << " kind=" << int(v.kind)
                          << " phase=" << v.phase << " pcm_bits=" << v.pcm_bits << " neighbour_level=" << v.neighbour_level
                          << " prior=" << v.prior << " ramp_start=" << v.ramp_start << '\n';
                ok = false;
            }
        };
        for (double hz : {93., 99.6}) {
            run("up", Change::glide, hz, .04);
            run("down", Change::glide, hz, -.04);
            run("sweep_up", Change::swing, hz, .04);
            run("sweep_down", Change::swing, hz, -.04);
            run("louder", Change::gentle, hz);
            run("quieter", Change::drop, hz);
        }
        for (double hz : {93., 99.6, 100.}) {
            for (double width : {.003, .006}) {
                Variation v;
                v.noise = width;
                run("rise_background", Change::gentle, hz, 0, v);
                run("drop_background", Change::drop, hz, 0, v);
            }
        }
        for (double hz : {93., 100.}) {
            for (double width : {.0002, .006, .012}) {
                for (double step : {-.01, .01}) {
                    Variation v{615, step};
                    v.noise = width;
                    run("first_step", Change::first_step, hz, 0, v);
                }
            }
            // At 20 and 10 dB a single projection can be too noisy to
            // distinguish a 1% step. Pair each refusal with a real start.
            for (unsigned seed : {615u, 6200u}) {
                for (double width : {.12*std::sqrt(.06), .12*std::sqrt(.6)}) {
                    Variation fade{seed, 0., 0., 32000};
                    fade.background = fade.noise = width;
                    run("noisy_fade", Change::weak_echo, hz, 0, fade);
                    for (double step : {0., -.01, .01}) {
                        Variation v{seed, step, 0, 32000};
                        v.noise = width;
                        run("noisy_onset", Change::noisy_onset, hz, 0, v);
                        if (step != 0) {
                            run("uniform_ramp", Change::ramp_step, hz, 0, v);
                            for (int ms : {500, 1950, 3050}) {
                                v.step_ms = ms;
                                run("delayed_step", Change::ramp_step, hz, 0, v);
                            }
                            v.step_ms = width > .05 ? 1496 : 96;
                            run("late_onset", Change::noisy_onset, hz, 0, v);
                        }
                    }
                }
            }
            for (auto kind : {Background::gaussian, Background::correlated}) {
                for (double step : {0., -.01, .01}) {
                    Variation v{615, step, 0, 32000};
                    v.kind = kind;
                    v.noise = .12*std::sqrt(.06);
                    run("other_noise", Change::noisy_onset, hz, 0, v);
                    if (step != 0) {
                        v.step_ms = 96;
                        run("other_late", Change::noisy_onset, hz, 0, v);
                        // The paired steady inputs start after 896,
                        // 3000 or 3200 ms. Change the last one or two reports.
                        const int start = kind == Background::gaussian ? 896 : hz == 93. ? 3000 : 3200;
                        for (int lead : {104, 200}) {
                            v.step_ms = start - lead;
                            run("final_reports", Change::noisy_onset, hz, 0, v);
                        }
                    }
                }
            }
            for (unsigned seed : {1u, 61u}) {
                for (double scale : {2./3., .75, .8}) {
                    for (double offset : {.0025, .0035}) {
                        Variation v{seed, 0, offset};
                        v.scale = scale;
                        v.background = v.noise;
                        run("in_phase_leak", Change::weak_echo, hz, 0, v);
                    }
                }
            }
            // The faint nearby tone can look nearly in phase with
            // the reconstructed source as the microphone fades.
            for (unsigned seed : {1u, 61u, 615u}) {
                for (double scale : {2./3., .8, 1.}) {
                    for (double level : {.0006, .00075}) {
                        Variation v{seed, 0., .0035};
                        v.scale = scale;
                        v.neighbour_level = level;
                        v.background = v.noise;
                        run("louder_neighbour", Change::weak_echo, hz, 0, v);
                    }
                }
                for (double scale : {.375, .4}) {
                    Variation v{seed, 0., .003, 22000};
                    v.scale = scale;
                    v.noise = v.background = .006;
                    run("later_neighbour", Change::weak_echo, hz, 0, v);
                    for (double level : {.0009, .001}) {
                        v.neighbour_level = level;
                        // The residual can be close to the expected 1/51.
                        // Check independent and unchanged background noise.
                        v.same_background = false;
                        run("near_residual", Change::weak_echo, hz, 0, v);
                        v.same_background = true;
                        run("same_floor", Change::weak_echo, hz, 0, v);
                        Variation g = v;
                        g.kind = Background::gaussian;
                        run("gaussian_floor", Change::weak_echo, hz, 0, g);
                        // Mid-report delay splits each projection nearly in half.
                        if (delay == 37 && !trial(hz, 0, 800, Change::weak_echo, "mid_report", g)) {
                            std::cerr << "FAILED mid_report " << hz << " seed=" << seed
                                      << " scale=" << scale << " level=" << level << '\n';
                            ok = false;
                        }
                        g.kind = Background::correlated;
                        run("correlated_floor", Change::weak_echo, hz, 0, g);
                    }
                    v.kind = Background::gaussian;
                    v.neighbour = 0;
                    run("no_neighbour", Change::weak_echo, hz, 0, v);
                    // Same seed, path and background through the 39 s deadline.
                    v.start_ms = 19000;
                    run("gaussian_steady", Change::noisy_steady, hz, 0, v);
                }
                // The residual can grow past 4% while the reconstructed
                // source still looks like an allowed slow rise.
                for (double level : {.00215, .00220}) {
                    Variation v{seed, 0., .003, 22000};
                    v.kind = Background::gaussian;
                    v.scale = .4;
                    v.neighbour_level = level;
                    v.noise = v.background = .006;
                    v.same_background = true;
                    run("rising_echo", Change::weak_echo, hz, 0, v);
                    v.start_ms = 15000;
                    v.before_event = 3;
                    run("converging_echo", Change::weak_echo, hz, 0, v);
                }
            }
            // The microphone can lose its path in a nearly silent room.
            // At .001035 the neighbour is close to the expected residual.
            for (double width : {0., .00001}) {
                Variation v{615, 0., .003, 22000};
                v.scale = .4;
                v.noise = v.background = width;
                v.kind = Background::gaussian;
                v.same_background = true;
                for (double level : {.001035, .00104, .0011, .0012, .00215, .00220}) {
                    v.neighbour_level = level;
                    run("quiet_echo", Change::weak_echo, hz, 0, v);
                    if (level == .0012 || level == .00215) {
                        auto rounded = v;
                        rounded.pcm_bits = 16;
                        run("rounded_echo", Change::weak_echo, hz, 0, rounded);
                    }
                }
                v.neighbour = 0;
                run("quiet_steady", Change::noisy_steady, hz, 0, v);
                run("quiet_up", Change::glide, hz, .04, v);
                run("quiet_down", Change::glide, hz, -.04, v);
                run("quiet_rise", Change::gentle, hz, 0, v);
                run("quiet_drop", Change::drop, hz, 0, v);
                // Fade at 66 s after the command has settled. Choose the
                // coherent residue to match the steady microphone error
                // when the path has only 0.2% of its original gain left.
                const double g2 = v.scale*v.scale;
                const double cancelled = .05*g2 / (.001*(g2 + .000001) + .05*g2);
                const double balanced = .12*v.scale*(1 - .998*cancelled);
                v.start_ms = 52000;
                for (bool rounded : {false, true}) {
                    v.pcm_bits = rounded ? 16 : 0;
                    run("balanced_control", Change::quiet_control, hz, 0, v);
                    for (double level : {.001035, .00104, .0011, .0012, .00215, .00220, balanced}) {
                        v.neighbour_level = level;
                        run("coherent_echo", Change::coherent_echo, hz, 0, v);
                    }
                }
            }
            for (double onset : {13., 13.9}) {
                for (unsigned seed : {69u, 80u, 615u}) {
                    Variation v{seed};
                    v.start_ms = seed == 615 ? 16800 : 16000;
                    v.prior = seed == 69 ? -.05 : .05;
                    v.ramp_start = onset;
                    // Reverse direction by 1% of the new level.
                    v.level = (seed == 69 ? .01 : -.01) * (1 + v.prior);
                    run("reverse_step", Change::small_step, hz, 0, v);
                }
            }
            for (unsigned seed : {1u, 69u, 80u, 615u}) {
                for (double sign : {-1., 1.}) {
                    Variation v{seed, sign*.01};
                    v.prior = sign*.04;
                    run("same_step", Change::small_step, hz, 0, v);
                }
            }
            run("ramp_tail", Change::gentle, hz, 0, {1});
            run("drop_tail", Change::drop, hz, 0, {1});
            run("split", Change::split, hz);
            for (double level : {-.05, .05})
                run("split_after_ramp", Change::split, hz, 0, {615, level});
            for (double level : {-.015, -.01, .01, .015})
                run("small_step", Change::small_step, hz, 0, {615, level});
            for (unsigned seed : {61u, 69u, 615u, 808u, 905u})
                run("noisy_echo", Change::weak_echo, hz, 0, {seed, 0, 0, 16000, .012});
            for (double noise : {.004, .006, .012})
                run("noisy_neighbour", Change::weak_echo, hz, 0, {615, 0, 1., 16000, noise});
            for (double offset : {.4, 1., 1.5})
                run("faint_neighbour", Change::weak_echo, hz, 0, {615, 0, offset});
            run("at_limit", Change::at_limit, hz);
            run("weak_echo", Change::weak_echo, hz);
            run("quiet_path", Change::quiet_path, hz);
            run("muted_input", Change::muted_input, hz);
        }
        // Delay the key press, keeping the very same signal and noise.
        for (int when : {22500, 23000, 23500}) {
            for (double step : {0., -.01, .01}) {
                Variation v{615, step, 0, 32000};
                v.noise = .12*std::sqrt(.6);
                v.enable_ms = when;
                run("delayed_key", Change::noisy_onset, 93, 0, v);
            }
        }
        // Paired runs. A plateau can hide the step in a local line fit.
        for (unsigned seed : {2u, 104u, 111u, 37u, 62u}) {
            const double hz = seed == 62 ? 100. : 93.;
            Variation v{seed, seed == 37 ? -.01 : .01};
            run("isolated_step", Change::small_step, hz, 0, v);
            v.prior = 4 * v.level;
            run("step_after_plateau", Change::small_step, hz, 0, v);
        }
        // The edge and the previous plateau both fall between reports.
        Variation between{211, .01, 0., 16048};
        run("between_reports", Change::small_step, 93, 0, between);
        between.ramp_start = 13.864;
        between.prior = .04;
        run("between_reports", Change::small_step, 93, 0, between);
        for (double offset : {.4, 1., 1.5}) {
            Variation v{615, 0, offset};
            v.background = .012;
            v.scale = .5;
            run("faint_source", Change::weak_echo, 93, 0, v);
        }
        // Larger reference, lower relative projection noise. Keep the
        // input noise and the weak competing tone after the fade.
        Variation stronger{42949, 0, 1.5, 16712, .012};
        stronger.scale = 1.25;
        run("stronger_source", Change::weak_echo, 100, 0, stronger);
        for (unsigned seed : {12521u, 6017u}) {
            Variation v{seed, 0., 0., 40000};
            v.phase = (seed == 12521 ? .8541 : .0401)*tau;
            v.kind = Background::gaussian;
            v.enable_ms = seed == 12521 ? 20800 : 19600;
            v.noise = .12*std::sqrt(.6);
            run("noisy_ramp", Change::noisy_onset, 99.6, 0, v);
            for (double step : {-.01, .01}) {
                v.level = step;
                v.step_ms = 0;
                run("ramp_step", Change::ramp_step, 99.6, 0, v);
                for (int ms : {500, 1500, 1950}) {
                    v.step_ms = ms;
                    run("delayed_gaussian", Change::ramp_step, 99.6, 0, v);
                }
            }
        }
        // A stable tone between two millihertz bins rotates slowly.
        // It must not trigger periodic backoffs even at low SNR.
        Variation stable{44236, 0., 0., 160000};
        stable.phase = .9025*tau;
        stable.noise = .12*std::sqrt(.6);
        run("between_bins", Change::steady, 99.60045, 0, stable);
        run("late_drop", Change::drop, 93, 0, {704, 0, 0, 30000});
        run("early_drop", Change::drop, 93, 0, {704});
        run("early_rise", Change::gentle, 93, 0, {69});
        run("step_up", Change::small_step, 100, 0, {69, .01});
        run("step_down", Change::small_step, 100, 0, {80, -.01});
        run("step_late", Change::small_step, 100, 0, {615, -.01, 0, 16800});
        run("split_noise", Change::split, 100, 0, {61});
        run("fan", Change::rival, 93);
        run("fan_fade_in", Change::fade_in, 93);
        run("below_band", Change::band_excursion, 90.02, -.04);
        run("above_band", Change::band_excursion, 109.98, .04);
        run("glide", Change::glide, 99.1, .04);
        run("edge", Change::edge, 99.1, .050);
        run("beyond", Change::beyond, 99.1, .051);
        run("swing", Change::swing, 100, .02);
        run("outside", Change::outside, 99.1, .08);
        run("biased", Change::biased, 99.1, .03);
        run("modulated", Change::modulated, 99.1, .02);
        run("slow_level", Change::slow_level, 99.1, .02);
        run("swell", Change::swell, 99.1, .02);
        run("gentle", Change::gentle, 99.1, .03);
        run("drop", Change::drop, 99.1, -.03);
        run("phase", Change::phase, 99.1, .03);
        run("path", Change::path, 99.1, .03);
        run("missing", Change::missing, 99.1, .03);
        run("rival", Change::rival, 99.1, .03);
        run("jump", Change::jump, 99.1, .03);
        run("close_rival", Change::close_rival, 99.1, .03);
        run("step", Change::step, 99.1, .03);
    }
    for (unsigned bits : {16u, 20u, 24u})
        for (auto scene : {Response::normal, Response::flat, Response::disconnected, Response::finer,
                           Response::off_grid, Response::reset, Response::level, Response::phase})
            observe_response(bits, scene);
    // The fixed coordinate need not be zero, even for a valid slow ramp.
    for (double offset : {-.07, .07})
        for (auto scene : {Response::level, Response::phase})
            observe_response(16, scene, offset);
    // Values close enough to leakage equilibrium that the valid carrier
    // and a disabled path can leave almost the same code pattern.
    struct Residue {
        double hz, scale, phase, amplitude;
        int delay, start_ms;
        unsigned bits;
    };
    for (auto m : {Residue{99.6, 1.575, .2587*tau, .00407673641644, 2, 92824, 16},
                   Residue{93., .5, .7081*tau, .00129424061984, 829, 71688, 16},
                   Residue{97.8, 1.6, .2989*tau, .00414115420423, 1559, 70824, 16},
                   Residue{97.8, .65, .6703*tau, .00168250674502, 1471, 90552, 16},
                   Residue{97.8, .65, .6703*tau, .00168250674502, 1471, 90552, 20},
                   Residue{99.1, .925, .1053*tau, .00239401178764, 972, 53128, 20},
                   Residue{109., .45, .9003*tau, .00116479859270, 1228, 71640, 20},
                   Residue{90.05, 1.125, .6377*tau, .00291131432259, 945, 54960, 16},
                   Residue{93., .625, .2163*tau, .00161738989598, 217, 45328, 16},
                   Residue{99.1, 1.2, .6212*tau, .00310626740152, 227, 68792, 18},
                   Residue{101.25, 1.4, .3477*tau, .00362311079651, 139, 27488, 16}}) {
        Variation v;
        v.noise = v.background = 0;
        v.phase = m.phase;
        v.scale = m.scale;
        v.start_ms = m.start_ms;
        v.pcm_bits = m.bits;
        v.neighbour_level = m.amplitude;
        if (!trial(m.hz, 0, m.delay, Change::quiet_control, "grid_control", v)) ok = false;
        if (!trial(m.hz, 0, m.delay, Change::grid_echo, "grid_withdrawal", v)) ok = false;
    }
    // Near-constant microphone levels also occur under normal slow
    // modulation. Some checks can initiate a series of much larger dips.
    struct Modulation {
        unsigned seed;
        double hz, scale, phase, depth, rate_hz;
        int delay, start_ms, seconds;
    };
    for (auto m : {Modulation{615, 93., .4, .7, 8.e-6, 1., 1557, 48000, 44},
                   Modulation{9851, 100., .49, .99*tau, 4.13999675e-6, .034040819, 33, 52464, 36},
                   Modulation{7029, 100., .73, .8774*tau, 3.4434993e-6, .172981636, 540, 46800, 36},
                   Modulation{13984, 96., 1.01, .7803*tau, 1.11429453e-5, .066680677, 531, 62336, 36},
                   Modulation{675, 100., 1.25, .8198*tau, 5.61048e-7, .020558906, 221, 57416, 36},
                   Modulation{16581, 100., .57, .2324*tau, .00010519619, .01552387, 591, 41688, 36},
                   Modulation{7902, 93., 1.46, .6564*tau, 8.55067e-6, .11455129, 336, 46784, 36},
                   Modulation{889, 100., 1.13, .9712*tau, std::pow(10., -5.311), std::pow(10., -.988),
                              1161, 71160, 36},
                   Modulation{12520, 100., .44, .7103*tau, std::pow(10., -4.509), std::pow(10., -1.483),
                              182, 59472, 36}}) {
        Variation v{m.seed, m.depth, 0., m.start_ms};
        v.phase = m.phase;
        v.scale = m.scale;
        v.noise = 0;
        v.pcm_bits = 16;
        v.before_event = m.seconds;
        v.modulation_hz = m.rate_hz;
        if (!trial(m.hz, 0, m.delay, Change::quiet_control, "slight_modulation", v)) ok = false;
    }
    // The same quiet plateau can lose clearance either just after the
    // ramp stops or four seconds later when its start has left the window.
    struct Plateau {
        double hz, amount, onset;
        int delay, follow_up_s;
        unsigned bits;
    };
    for (auto p : {Plateau{93., .0048, 37.84, 37, 5, 16},
                   Plateau{99.6, .005, 37.88, 1557, 9, 20}}) {
        for (double ramp : {-p.amount, p.amount}) {
            Variation v{615, 1e-6, 0., 36000};
            v.prior = ramp;
            v.ramp_start = p.onset;
            v.pcm_bits = p.bits;
            v.noise = 0;
            v.modulation_hz = .08;
            v.before_event = 18;
            if (!trial(p.hz, 0, p.delay, Change::quiet_control, "settled_ramp", v)) ok = false;
            // Keep the entire prefix identical, then perturb the plateau.
            v.before_event = p.follow_up_s;
            for (auto after : {FollowUp::step, FollowUp::silence, FollowUp::split,
                               FollowUp::flat_split, FollowUp::tilted_split}) {
                v.follow_up = after;
                if (!trial(p.hz, 0, p.delay, Change::quiet_control, "after_plateau", v)) ok = false;
            }
            // Once the frozen level has expired, contrast an ongoing beat
            // flank with a fresh three-second change.
            v.before_event = 15;
            for (auto after : {FollowUp::rising_split, FollowUp::second_ramp}) {
                v.follow_up = after;
                if (!trial(p.hz, 0, p.delay, Change::quiet_control, "late_plateau", v)) ok = false;
            }
        }
    }
    // A normal 0.5% ramp can start during a suspected plateau. Without
    // the ramp, rounding alone must not introduce a command dip.
    for (double ramp : {0., -.005, .005}) {
        Variation v{2697, std::pow(10., -4.86), 0., 43352};
        v.phase = .2487*tau;
        v.scale = .87;
        v.noise = 0;
        v.pcm_bits = 16;
        v.before_event = 36;
        v.modulation_hz = std::pow(10., -1.221);
        v.prior = ramp;
        v.ramp_start = 46.4;
        if (!trial(101., 0, 1295, Change::quiet_control, "overlapping_ramp", v)) ok = false;
    }
    // Rounding and carrier mismatch can each look like repeated motion.
    Variation quiet{1887, 0., 0., 160000};
    quiet.phase = .8322*tau;
    quiet.noise = 0;
    if (!trial(93.00036, 0, 92, Change::steady, "quiet_between_bins", quiet)) ok = false;
    Variation rounded{3580, 0., 0., 160000};
    rounded.phase = .16*tau;
    rounded.noise = .000001;
    rounded.pcm_bits = 16;
    if (!trial(99.6, 0, 170, Change::steady, "rounded_steady", rounded)) ok = false;
    Variation settled{615, 0., 0., 52000};
    settled.scale = .4;
    settled.noise = 0;
    settled.pcm_bits = 16;
    settled.before_event = 122;
    if (!trial(93., 0, 1557, Change::quiet_control, "coherent_steady", settled)) ok = false;
    return ok ? 0 : 1;
}
