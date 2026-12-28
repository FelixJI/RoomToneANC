#include "../../tools/bench/atom_mic/main/hum.h"
#include <cassert>
#include <cstdio>

namespace {
constexpr double tau = 6.283185307179586;
using Result = hum::Scan::Result;

// Generate the higher-frequency tone at the original ADC rate. No
// frequency or sample from the estimator is used to label the input.
Result run(hum::Scan& scan, double target, double level, double image, double phase, bool rounded) {
    for (unsigned n = 0; n < hum::total; ++n) {
        audio::Block block{};
        for (unsigned i = 0; i < block.size(); ++i) {
            const double t = tau*(n*block.size()+i)/16000.;
            const double x = .2*std::cos(image*t+phase) + level*std::cos(target*t+.5);
            block[i] = float(rounded ? std::round(32768*x)/32768. : x);
        }
        scan.add(n, block);
    }
    return scan.finish();
}

void expect(const Result& result, double target) {
    assert(result.hits == 3 && result.stable);
    for (const auto& peak : result.peaks)
        assert(peak.candidate && std::abs(peak.frequency-target) <= .02);
}

void interrupted() {
    hum::Scan scan;
    enum class Fault { skip, duplicate, extra, short_record, invalid, none };
    for (auto fault : {Fault::skip, Fault::duplicate, Fault::extra, Fault::short_record,
                       Fault::invalid, Fault::none}) {
        for (unsigned n = 0; n < hum::total; ++n) {
            audio::Block block{};
            for (unsigned j = 0; j < block.size(); ++j)
                block[j] = float(.12*std::sin(tau*93*(n*block.size()+j)/16000.));
            if (n == 302 && fault == Fault::skip) continue;
            if (n == 302 && fault == Fault::duplicate) scan.add(n, block);
            if (n == 302 && fault == Fault::invalid) block[0] = 1;
            if (n+1 == hum::total && fault == Fault::short_record) break;
            scan.add(n, block);
        }
        if (fault == Fault::extra) scan.add(hum::total, {});
        const auto result = scan.finish();
        if (fault == Fault::none) expect(result,93);
        else assert(!result.hits && !result.stable);
    }
    expect(run(scan,100,.0001,0,tau/4,true), 100);
}
}

int main() {
    hum::Scan scan;
    for (bool rounded : {false,true}) {
        int count = 0;
        for (double target : {90.,93.,99.6,100.,110.}) {
            // A low target alone, with no large out-of-band component.
            expect(run(scan,target,.0001,0,tau/4,rounded), target);
            for (int k = 1; k <= 4; ++k) {
                for (int sign : {-1,1}) {
                    const double image = 2000*k + sign*target;
                    if (image >= 8000) continue;
                    for (double phase : {0.,.9,1.8,2.7}) {
                        const auto alone = run(scan,target,0,image,phase,rounded);
                        assert(!alone.hits && !alone.stable);
                        expect(run(scan,target,.0002,image,phase,rounded), target);
                        ++count;
                    }
                }
            }
        }
        assert(count == 140);
        std::printf("PCM16=%d: %d images rejected, %d weak mixtures and 5 low targets detected\n",
                    int(rounded),count,count);
    }
    interrupted();
}
