#include "../../tools/bench/atom/main/probe.h"
#include <cassert>
#include <initializer_list>

int main() {
    using namespace bench;
    for (unsigned devices = 0; devices < 4; ++devices) {
        unsigned calls = 0;
        const auto result = check([&](int address) {
            assert(address == (calls == 0 ? 0x18 : 0x43));
            return devices & (1u << calls++);
        });
        assert(calls == (devices & 1 ? 2u : 1u));
        assert(result == (!(devices & 1) ? Result::codec :
                          !(devices & 2) ? Result::expander : Result::key));
    }
    Button button;
    for (bool pressed : {true,true,true,true, false,false,false,
                         true,true,false,true,true,true, false,true,false,false})
        assert(button.sample(pressed) == Result::key);
    assert(button.sample(false) == Result::ready);
}
