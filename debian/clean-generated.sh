#!/bin/sh
# Remove only Debian-generated staging trees and helper state. Keep package
# metadata (control, rules, *.install, maintainer scripts, source/, patches/)
# and completed .deb/.changes/.buildinfo files in the parent directory.
set -eu
cd "$(dirname "$0")/.."
[ -f debian/control ] || exit 1

# Include disabled binary packages too: a previous build may have used
# different profiles. Derive names from control rather than a stale list.
packages=$(awk '/^Package:[[:space:]]*/ {print $2}' debian/control)
for package in $packages; do
    case "$package" in
        ''|*[!a-z0-9+.-]*|.*|-*) echo "Invalid Debian package name: $package" >&2; exit 1 ;;
    esac
done

if command -v dh_clean >/dev/null 2>&1; then
    dh_clean
fi
for package in $packages; do
    rm -rf -- "debian/$package" "debian/$package-dbgsym"
done
rm -rf -- debian/tmp debian/.debhelper debian/files debian/debhelper-build-stamp
rm -f -- debian/*.log debian/*.debhelper debian/*.substvars

# Temporary named SysV init input (including stale malformed symlinks).
rm -f -- debian/rustyrig-server.rrserver.init
