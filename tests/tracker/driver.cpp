#include "tracker.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    std::ifstream file(argv[1], std::ios::binary);
    if (!file) return 2;
    const auto skip = std::stoll(argv[2]);
    roomtone::Tracker tracker;
    roomtone::Tracker::Block block;
    roomtone::Estimate result{};
    std::cout << std::setprecision(15);
    long long sample = 0;
    const auto bytes = block.size() * sizeof(float);
    while (file.read(reinterpret_cast<char*>(block.data()), bytes)) {
        if (sample != skip && tracker.push(sample, block, result))
            std::cout << result.end_sample << ',' << result.hz << ',' << result.raw_hz
                      << ',' << result.prominence_db
                      << ',' << result.confidence << ',' << result.valid << ',' << result.reason
                      << ',' << result.peak_pending << '\n';
        sample += block.size();
    }
    return file.eof() && !file.gcount() && sample ? 0 : 3;
}
