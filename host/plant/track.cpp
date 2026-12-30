// Offline listening only. Each length-prefixed float32 clip starts with empty history.
#include "../../dsp/tracker/tracker.h"
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <string_view>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main() {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 1;
#endif
    static_assert(sizeof(float) == 4);
    std::cout << std::fixed << std::setprecision(3);
    unsigned clip = 0;
    std::uint32_t length;
    while (std::cin.read(reinterpret_cast<char*>(&length), sizeof length)) {
        roomtone::Tracker tracker;
        roomtone::Tracker::Block block;
        roomtone::Estimate estimate{};
        if (!length || length % block.size()) return 2;
        for (std::size_t i = 0; i < length; i += block.size()) {
            if (!std::cin.read(reinterpret_cast<char*>(block.data()), block.size() * sizeof(float)))
                return 3;
            if (!tracker.push(i, block, estimate)) continue;
            std::cout << clip << ' ' << estimate.end_sample << ' ';
            if (estimate.confirmed()) std::cout << "confirmed " << estimate.hz;
            else if (estimate.valid) std::cout << "pending";
            else {
                std::cout << estimate.reason;
                if (std::string_view{estimate.reason} == "ambiguous") {
                    // Explicit absence distinguishes ordinary rejection from a truncated line.
                    using roomtone::PeakDeadline;
                    switch (estimate.peak_deadline) {
                    case PeakDeadline::none: std::cout << " none"; break;
                    case PeakDeadline::recent_trend: std::cout << " recent_trend"; break;
                    case PeakDeadline::jitter_and_crest: std::cout << " jitter_and_crest"; break;
                    case PeakDeadline::envelope: std::cout << " envelope"; break;
                    }
                }
            }
            std::cout << '\n';
        }
        ++clip;
    }
    return clip && std::cin.eof() && !std::cin.gcount() && std::cout ? 0 : 4;
}
