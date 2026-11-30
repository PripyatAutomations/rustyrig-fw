#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
if ! pkg-config --exists glib-2.0; then
   echo "SKIP: glib-2.0 development files not installed"
   exit 0
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -Iinc \
   $(pkg-config --cflags glib-2.0) \
   rrclient/audio.engine.c rrserver/tests/audio_engine_host.c \
   $(pkg-config --libs glib-2.0) -lm -o "$work/audio_engine_host"
"$work/audio_engine_host"
