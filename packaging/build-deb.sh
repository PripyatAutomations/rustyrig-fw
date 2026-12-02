#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
jobs=${DEB_BUILD_JOBS:-${NCPU:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}}
# Keep the historical wrapper usable with explicit -jN / -j N.
if (($#)); then
   case "$1" in
      -j)
         (($# == 2)) || { echo "Usage: $0 [-j N|-jN]" >&2; exit 2; }
         jobs=$2 ;;
      -j*)
         (($# == 1)) || { echo "Usage: $0 [-j N|-jN]" >&2; exit 2; }
         jobs=${1#-j} ;;
      *)
         echo "Usage: $0 [-j N|-jN]" >&2; exit 2 ;;
   esac
fi
if [[ $jobs == auto ]]; then
   jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
fi
[[ $jobs =~ ^[1-9][0-9]*$ ]] || {
   echo "Invalid build job count '$jobs' (expected positive integer)" >&2
   exit 2
}

if [[ ! -f .installed_deb_deps ]]; then
   ./install-deps.sh
   touch .installed_deb_deps
fi

echo "Building RustyRig Debian packages using $jobs compiler jobs"
dpkg-buildpackage -us -uc -b -j"$jobs"
