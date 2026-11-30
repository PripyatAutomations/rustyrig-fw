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
   rrclient/audio.engine.c rrserver/tests/audio_engine_host.c \
   $(pkg-config --libs glib-2.0) -lm -o "$work/audio_engine_host"
# The very same device recipe must be usable by the headless rrserver and
# rrclient; no GTK or X11 dependencies are allowed.
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -I. -Iinc \
   $(pkg-config --cflags glib-2.0) \
   libfwdspmgr/pipeline.recipe.c rrserver/tests/audio_device_recipe.c \
   $(pkg-config --libs glib-2.0) -o "$work/audio_device_recipe"
"$work/audio_device_recipe"
"$work/audio_engine_host"
