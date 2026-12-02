#!/usr/bin/env bash
# Standalone native channel-memory JSON import/export and target selection.
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CC:-cc} ${CFLAGS:-} -std=gnu11 -ffunction-sections -fdata-sections -Iinc \
   $(pkg-config --cflags glib-2.0) \
   rrclient/tests/channel_presets.c rrclient/channel.presets.c \
   -Wl,--gc-sections -L. -Wl,-rpath,"$PWD" -lrustyaxe $(pkg-config --libs glib-2.0) -o "$tmp/channel-presets"
"$tmp/channel-presets" "$tmp/exported.channels.json"
