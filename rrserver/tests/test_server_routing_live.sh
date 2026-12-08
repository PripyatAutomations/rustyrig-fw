#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/../.."

# A separately installed or copied rrserver binary can be tested without
# an in-tree generated build_config.h. Missing build metadata does not prove
# that SQLite support is unavailable.
if ! command -v openssl >/dev/null; then
   echo 'SKIP: live routing test requires OpenSSL'
   exit 0
fi
if [[ ! -x bin/rrserver || ! -x bin/rrhashpass ]]; then
   echo 'SKIP: live routing test requires bin/rrserver and bin/rrhashpass; build both first'
   exit 0
fi
config="build/${PROFILE:-radio}/build_config.h"
if [[ -f "$config" ]] && ! grep -Eq '^#define[[:space:]]+USE_SQLITE([[:space:]]|$)' "$config"; then
   echo "SKIP: live routing test: SQLite disabled in $config"
   exit 0
fi
if [[ ! -f "$config" ]]; then
   echo "INFO: $config not present; testing existing rrserver binary directly"
fi
python3 rrserver/tests/server_routing_live.py
python3 rrserver/tests/server_setup_live.py
