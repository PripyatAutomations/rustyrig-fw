#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
if ! pkg-config --exists fftw3; then
   echo "SKIP: waterfall test needs FFTW3 development package"
   exit 0
fi
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror \
   $(pkg-config --cflags fftw3) \
   rrsdr/waterfall.c rrsdr/tests/waterfall.c \
   -o "$tmp/waterfall-test" $(pkg-config --libs fftw3) -lm
"$tmp/waterfall-test"
