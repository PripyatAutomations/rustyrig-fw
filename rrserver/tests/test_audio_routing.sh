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
# The server builds the *same* headless routing model as the client.
# Compiling the shared source with only GLib must never require GTK,
# a display, a client session or any graphical backend.
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -I. -Iinc \
   $(pkg-config --cflags glib-2.0) \
   -M rrclient/audio.route.model.c > "$work/model.d"
if grep -E '(/gtk[/-]|/gdk[/-]|/cairo[/-]|/pango[/-])' "$work/model.d"; then
   echo "FAIL: shared routing backend pulled in UI headers" >&2
   exit 1
fi
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -I. -Iinc \
   $(pkg-config --cflags glib-2.0) \
   -c rrclient/audio.route.model.c -o "$work/model.o"
if nm -u "$work/model.o" | grep -E '(gtk_|gdk_|cairo_|pango_)'; then
   echo "FAIL: server patchbay backend depends on GUI symbols" >&2
   exit 1
fi
${CC:-cc} -std=gnu2x -Wall -Wextra -Werror -I. -Iinc \
   $(pkg-config --cflags glib-2.0) \
   -DRR_AUDIO_ROUTING_STANDALONE_TEST -Ideps -Ideps/librustyaxe \
   "$work/model.o" rrclient/audio.graph.c rrserver/audio.routing.c rrserver/tests/audio_routing.c \
   $(pkg-config --libs glib-2.0) -o "$work/audio_routing"
# Validate room eligibility, codec selection and mixer arithmetic without
# linking GTK, radio devices, or the WebSocket stack.
bash rrserver/tests/test_room_voice_policy.sh
# Exercise the identical runtime mixer binary used by rrclient, headlessly.
bash rrserver/tests/test_audio_engine_host.sh
"$work/audio_routing"
