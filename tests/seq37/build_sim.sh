#!/bin/sh
# Native build of the browser simulator sources (same flags as tools/Build-Web.ps1).
set -e
cd "$(dirname "$0")/../.."
SRCS=$(find app -name '*.c' ! -path 'app/board/*' | sort; ls web/engine/*.c web/synth/*.c third_party/synth/*.c)
clang -std=c11 -O2 -g -fwrapv -fno-fast-math -ffp-contract=off -DFM1_HOST_TEST -DFM1_OPEN_WEB \
  -Wall -Wextra -Werror -Wno-unused-function -Wno-array-parameter \
  -Iweb/engine -Iweb/synth -Ithird_party/synth -Isdk/include -Iapp/synth -Iapp \
  $SRCS "$@" -lm
