#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
${CC:-cc} ${CFLAGS:-} -std=gnu11 -Wall -Wextra -Werror -Iinc \
   $(pkg-config --cflags glib-2.0) \
   rrclient/tests/soundboard_mix.c \
   $(pkg-config --libs glib-2.0) ${LDFLAGS:-} -o "$work/soundboard-mix"
"$work/soundboard-mix"
