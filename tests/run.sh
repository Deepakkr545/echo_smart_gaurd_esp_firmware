#!/bin/sh
# Builds and runs the firmware logic tests on a PC. No device is needed.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/esg_logic_test"
${CXX:-g++} -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -Istubs -I../shared/EsgShared/src test_logic.cpp -o "$out"
"$out"
