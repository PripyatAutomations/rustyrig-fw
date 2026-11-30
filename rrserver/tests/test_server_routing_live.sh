#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."
if ! grep -q '^#define USE_SQLITE' "build/${PROFILE:-rrserver}/build_config.h" ||
   ! command -v openssl >/dev/null || [[ ! -x bin/rrserver ]] ||
   [[ ! -x bin/rrhashpass ]]; then
   echo 'SKIP: live routing dispatch test requires SQLite, rrserver, rrhashpass and OpenSSL'
   exit 0
fi
python3 rrserver/tests/server_routing_live.py
