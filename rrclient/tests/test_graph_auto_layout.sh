#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc -std=gnu2x -O1 -Wall -Wextra -ffunction-sections -fdata-sections \
   -I. -Iinc $(pkg-config --cflags gtk+-3.0 librustyaxe librustyui) \
   rrclient/gtk/gtk.graph.c rrclient/tests/graph_auto_layout.c \
   -Wl,--gc-sections \
   $(pkg-config --libs gtk+-3.0 librustyaxe librustyui) -lm \
   -o "$work/graph_auto_layout"
"$work/graph_auto_layout"
echo "PASS: shared patchbay auto-layout leaves room for wires and follows graph flow"
