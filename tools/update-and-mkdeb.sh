#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
git pull --ff-only
./tools/update-optional-sources.sh

bash packaging/tests/test_debian_conffiles.sh
# dpkg-buildpackage may otherwise supply parallel=1 to debian/rules.
# Reuse the same explicit job limit as make deb/debs.
jobs=${DEB_BUILD_JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}
if [[ $jobs == auto ]]; then
   jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
fi
if [[ ! $jobs =~ ^[1-9][0-9]*$ ]]; then
   echo "Invalid DEB_BUILD_JOBS: $jobs (expected positive integer or auto)" >&2
   exit 2
fi
echo "Building RustyRig Debian packages with $jobs concurrent compiler jobs"
dpkg-buildpackage -us -uc -b -j"$jobs"
