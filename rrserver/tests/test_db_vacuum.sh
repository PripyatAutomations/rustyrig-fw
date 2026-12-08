#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -I. -Iinc -Ibuild/${PROFILE:-radio} \
   rrserver/tests/db_vacuum.c -lrustyaxe \
   $(pkg-config --cflags --libs glib-2.0 sqlite3) -o "$work/vacuum"
"$work/vacuum" "$work/fixture.db"
