#!/bin/sh
# Build and run the SEQ37 host tests on Linux or macOS with clang.
#   tests/seq37/run.sh [screenshot-directory]
# The engine test checks timing, gates, polyphony, clock and overflow.
# The simulator test runs the whole application (stock instrument included)
# on the browser platform layer and checks panel input, MIDI on all ports,
# the stock clock hand-over and the LCD page.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
out=${TMPDIR:-/tmp}/seq37-tests
mkdir -p "$out"
cd "$root"
clang -std=c11 -O2 -Wall -Wextra -Werror -DFM1_HOST_TEST -Isdk/include -Iapp \
  tests/seq37/core_test.c app/seq37/seq37_core.c -o "$out/core_test"
"$out/core_test"
tests/seq37/build_sim.sh tests/seq37/sim_test.c -o "$out/sim_test"
"$out/sim_test" "$@"
