#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} ${CFLAGS:-} -std=gnu11 -Iinc rrclient/tests/map_store.c \
  rrclient/map.store.c $(pkg-config --cflags --libs glib-2.0 sqlite3) \
  -lm ${LDFLAGS:-} -o "$work/map_store"
"$work/map_store" "$work"
