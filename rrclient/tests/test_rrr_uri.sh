#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=gnu11 -ffunction-sections -fdata-sections -I. -Iinc \
  $(pkg-config --cflags glib-2.0) \
  rrclient/rrr.uri.c rrclient/tests/rrr_uri.c \
  -Wl,--gc-sections $(pkg-config --libs glib-2.0) -lm \
  -o "$work/test_rrr_uri"
"$work/test_rrr_uri"
printf 'PASS: receive-only rrr URI validation\n'
