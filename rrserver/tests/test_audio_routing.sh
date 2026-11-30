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
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -I. -Iinc \
   $(pkg-config --cflags glib-2.0) \
   rrclient/audio.route.model.c rrserver/audio.routing.c rrserver/tests/audio_routing.c \
   $(pkg-config --libs glib-2.0) -o "$work/audio_routing"
"$work/audio_routing"
