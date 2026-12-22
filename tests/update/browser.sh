#!/usr/bin/env bash
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for board in cardputer_adv a166; do
    prefix=ADV-
    if [ "$board" = a166 ]; then prefix=A16-; fi
    c++ -std=c++17 -O2 -Wall -Wextra -Werror -DROOMTONE_STANDALONE=1 -DROOMTONE_"$board"=1 \
        tests/web/loop.cpp firmware/web/https.cpp firmware/web/service.cpp firmware/runtime/runtime.cpp \
        dsp/control/control.cpp dsp/tracker/tracker.cpp -o "$tmp/trial"
    timeout 90 node tests/web/loop.cjs "$tmp/trial" "$prefix"
done
