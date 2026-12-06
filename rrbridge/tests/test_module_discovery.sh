#!/usr/bin/env bash
# No network access required: verify module loading from the same source build.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cat > "$work/bridge.cfg" <<'CFG'
[bridge]
modules=auto
[bridge:local]
driver=kiwi
host=example.invalid
port=8073
frequency=7100000
mode=USB
CFG
# --probe validates the registered driver and ABI without opening a socket.
./bin/rrbridge --config "$work/bridge.cfg" --bridge local --probe > "$work/output" 2>"$work/errors" || {
   cat "$work/errors" >&2
   exit 1
}
grep -q 'driver=kiwi rx=1' "$work/output"

# Explicit module directories must not silently fall back to another tree.
sed 's/^modules=auto$/modules=\/nonexistent\/rrbridge-modules/' "$work/bridge.cfg" > "$work/explicit.cfg"
if ./bin/rrbridge --config "$work/explicit.cfg" --bridge local --probe > /dev/null 2>"$work/explicit.err"; then
   echo 'Explicit bad module directory was unexpectedly accepted' >&2
   exit 1
fi
grep -q 'bridge module directory missing or inaccessible' "$work/explicit.err"
echo 'PASS: source-built Kiwi rrbridge module discovery and explicit-path failure'
