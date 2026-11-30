#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
if ! pkg-config --exists hamlib sqlite3 || ! command -v rigctld >/dev/null; then
   echo 'SKIP: live multirig requires Hamlib, SQLite, and rigctld'
   exit 0
fi
if ! grep -q '^#define USE_HAMLIB' "build/${PROFILE:-rrserver}/build_config.h" ||
   ! grep -q '^#define USE_SQLITE' "build/${PROFILE:-rrserver}/build_config.h"; then
   echo 'SKIP: live multirig requires a Hamlib/SQLite-enabled build profile'
   exit 0
fi
if [[ ! -x bin/rrhamlib ]]; then
   echo 'FAIL: build bin/rrhamlib before the subprocess test'; exit 1
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} ${CFLAGS:-} -pthread -DRR_TEST_HAMLIB_SUBPROCESS -Wl,--export-dynamic -ffunction-sections -fdata-sections -Wl,--gc-sections -std=gnu11 -I. -Iinc -Ibuild/${PROFILE:-rrserver} \
   $(pkg-config --cflags glib-2.0 hamlib sqlite3) \
   rrserver/tests/multirig_live.c rrserver/backend.c \
   rrserver/backend.instance.c rrserver/backend.worker.c \
   rrserver/backend.internal-parts.c rrserver/hardware.c rrserver/hardware.dummy.c rrserver/si5351.c rrserver/hardware.si5351.c \
   rrserver/backend.internal.c rrserver/backend.hamlib-proxy.c rrserver/hamlib.transport.c \
   rrserver/rig.properties.c rrserver/rig.compat.c rrserver/rig.registry.c rrserver/tests/rig_media_stubs.c \
   rrserver/cfg.rig.c rrserver/database.c rrserver/database.rooms.c rrserver/database.users.c rrserver/database.accounting.c rrserver/defconfig.c \
   -L. -Wl,-rpath,"$PWD" -lrrprotocol -lrustyaxe -lfwdspmgr \
   $(pkg-config --libs glib-2.0 sqlite3) ${LDFLAGS:-} \
   -o "$work/multirig-live"
python3 rrserver/tests/multirig_live.py "$work/multirig-live" "$work" --subprocess-worker
