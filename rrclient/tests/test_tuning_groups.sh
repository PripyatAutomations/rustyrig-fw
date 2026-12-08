#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu
cd "$(dirname "$0")/../.."
bin=$(mktemp)
trap 'rm -f "$bin"' EXIT HUP INT TERM
${CC:-cc} -std=c11 -Wall -Wextra -Iinc rrclient/tests/tuning_groups.c $(pkg-config --cflags --libs glib-2.0) -o "$bin"
"$bin"
echo 'PASS: tuning group rename, persistence and deletion of all members'
