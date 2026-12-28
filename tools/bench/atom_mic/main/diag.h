#pragma once
#include "muted.h"

namespace diag {
// One owner, one attempt. Preserve the first failure even if teardown fails.
struct Trace {
    const char* failure = nullptr;
    int error = 0;
    int address = -1, reg = -1, expected = -1, actual = -1;
    unsigned step = 0;
    bool clocked = false;
    unsigned vmid_polls = 0;

    int record(const char* operation, int code, int device = -1, int index = -1,
               int value = -1, int readback = -1) {
        if (failure) return code;
        ++step;
        address = device;
        reg = index;
        expected = value;
        actual = code ? -1 : readback;
        error = code;
        if (!code && clocked && address == 0x18 && reg == 0x0d && actual >= 0) {
            expected = 0x02;
            ++vmid_polls;
            if (actual == 1 && vmid_polls < mic::vmid_reads) return code;
        }
        if (code) failure = operation;
        else if (actual >= 0 && actual != expected) failure = "READBACK_MISMATCH";
        return code;
    }
};
void print(bool opened, bool cleared);
}
