#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test the *actual* Make recipe shell escaping, without compiling packages.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/config" "$work/debian"
for file in callsign-lookup.cfg rrclient.callsign-lookup.cfg rrserver.callsign-lookup.cfg rrserver.cfg rrclient.cfg receiver-directory.md; do
   printf 'fixture\n' > "$work/config/$file"
done
# Select the first config/*.cfg loop (actual Debian installation recipe).
awk '
   /^\tfor cfg in config\/\*\.cfg config\/\*\.md; do \\$/ && !found {
      print "all:"
      found=1
      printing=1
   }
   printing {
      print
      if ($0 !~ /\\$/) exit
   }
' debian/rules > "$work/Makefile"
grep -Fq 'for cfg in config/*.cfg config/*.md' "$work/Makefile"
(
   cd "$work"
   make -s RR_BUILD_SERVER=yes RR_BUILD_CLIENT=yes CONF_DIR=/etc/rustyrig
)
for pkg in rustyrig-server rustyrig-client rustyrig-common; do
   test ! -e "$work/debian/$pkg/etc/rustyrig/callsign-lookup.cfg"
   test ! -e "$work/debian/$pkg/etc/rustyrig/rrclient.callsign-lookup.cfg"
   test ! -e "$work/debian/$pkg/etc/rustyrig/rrserver.callsign-lookup.cfg"
done
test -f "$work/debian/rustyrig-server/etc/rustyrig/rrserver.cfg"
test -f "$work/debian/rustyrig-client/etc/rustyrig/rrclient.cfg"
test -f "$work/debian/rustyrig-server/etc/rustyrig/receiver-directory.md"
# The common package must not explicitly stage the foreign conffile.
! grep -Fq 'install -Dm644 config/callsign-lookup.cfg debian/rustyrig-common' debian/rules
echo 'PASS: Debian shell config exclusions and sole callsign-lookup conffile ownership'
