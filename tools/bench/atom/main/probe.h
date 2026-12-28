#pragma once

#include "atoms3r.h"

namespace bench {
using Board = atoms3r::Board;
enum class Result { bus, codec, expander, key, ready };

template<class Probe>
Result check(Probe probe) {
    if (!probe(Board::codec_address)) return Result::codec;
    if (!probe(Board::expander_address)) return Result::expander;
    return Result::key;
}

// Require stable release, press and release. A held key cannot pass at startup.
struct Button {
    unsigned phase = 0, count = 0;
    Result sample(bool pressed) {
        if (phase < 3) {
            count = pressed == (phase == 1) ? count + 1 : 0;
            if (count == 3) {
                ++phase;
                count = 0;
            }
        }
        return phase == 3 ? Result::ready : Result::key;
    }
};
}
