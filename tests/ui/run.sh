#!/usr/bin/env bash
set -eu
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
"${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -pthread -Ifirmware/ui tests/ui/test.cpp -o "$binary"
"$binary"
