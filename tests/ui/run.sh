#!/usr/bin/env bash
set -eu
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
"${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -pthread -Ifirmware/ui tests/ui/test.cpp -o "$binary"
"$binary"
# Local panel exchange through the real Guard and Worker: trust, receipts,
# queued keys, blocked display, overflow, bus fault and stalled polling.
"${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -O2 -pthread tests/ui/local.cpp \
    firmware/runtime/runtime.cpp dsp/control/control.cpp dsp/tracker/tracker.cpp -o "$binary"
"$binary"
# Shared board evidence adapter, including Launcher-specific signal fields.
for variant in STANDALONE LAUNCHER; do
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -DROOMTONE_"$variant"=1 \
        tests/ui/raster.cpp -o "$binary"
    "$binary"
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -DROOMTONE_"$variant"=1 \
        tests/ui/proof.cpp firmware/runtime/runtime.cpp dsp/control/control.cpp dsp/tracker/tracker.cpp -o "$binary"
    "$binary"
done
