#!/usr/bin/env bash
# Standalone validation of normalized names and per-server metadata.
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CC:-cc} ${CFLAGS:-} -std=gnu11 -Wall -Wextra -Werror -Iinc \
    $(pkg-config --cflags glib-2.0) \
    rrclient/tests/rig_group.c rrclient/rig.group.c \
    $(pkg-config --libs glib-2.0) -o "$tmp/rig-group"
"$tmp/rig-group"
