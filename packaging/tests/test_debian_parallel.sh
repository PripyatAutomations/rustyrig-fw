#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
command -v jq >/dev/null || { echo 'SKIP: Debian parallel build test requires jq'; exit 0; }
cpu=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
if [[ ! $cpu =~ ^[1-9][0-9]*$ ]]; then
   echo 'FAIL: cannot discover positive host CPU count' >&2
   exit 1
fi
# Inspect only make's chosen build concurrency; never build or run debhelper.
rule='print-parallel-jobs:;@echo $(DEB_BUILD_JOBS)'
jobs=$(env -u DEB_BUILD_OPTIONS make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == "$cpu" ]] || { echo "FAIL: default jobs=$jobs, expected $cpu" >&2; exit 1; }
jobs=$(DEB_BUILD_OPTIONS=parallel=2 make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == 2 ]] || { echo "FAIL: parallel=2 yielded $jobs" >&2; exit 1; }
jobs=$(DEB_BUILD_OPTIONS=parallel=auto make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == "$cpu" ]] || { echo "FAIL: parallel=auto yielded $jobs" >&2; exit 1; }
jobs=$(DEB_BUILD_JOBS=3 env -u DEB_BUILD_OPTIONS make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == 3 ]] || { echo "FAIL: DEB_BUILD_JOBS=3 yielded $jobs" >&2; exit 1; }
jobs=$(DEB_BUILD_OPTIONS=parallel=1 make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == 1 ]] || { echo "FAIL: parallel=1 yielded $jobs" >&2; exit 1; }
# The caller's explicit -j4 takes priority over stale inherited parallel=1.
jobs=$(DEB_BUILD_OPTIONS=parallel=1 make -s -j4 -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == 4 ]] || { echo "FAIL: make -j4 overridden by parallel=1: $jobs" >&2; exit 1; }
jobs=$(DEB_BUILD_OPTIONS=parallel=1 DEB_BUILD_JOBS=3 make -s -j4 -f debian/rules \
   --eval "$rule" print-parallel-jobs)
[[ $jobs == 3 ]] || { echo "FAIL: explicit DEB_BUILD_JOBS=3 overridden: $jobs" >&2; exit 1; }
if DEB_BUILD_OPTIONS=parallel=invalid make -s -f debian/rules \
   --eval "$rule" print-parallel-jobs >/dev/null 2>&1; then
   echo 'FAIL: invalid concurrency limit was accepted' >&2
   exit 1
fi
echo 'PASS: Debian multicore default, explicit parallel limits and invalid job rejection'
