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
if [[ ! -f bin/rrserver-hamlib.so ]]; then
   echo 'FAIL: build bin/rrserver-hamlib.so before the module suite'; exit 1
fi
# An instrumented backend module is dlopen()ed by the diagnostic.
# Put libasan in the executable's initial dependency list, rather than
# loading it after libc from the module (which ASan refuses).
sanitizer_ldflags=()
if readelf -d bin/rrserver-hamlib.so 2>/dev/null | grep -q 'Shared library: \[libasan'; then
   sanitizer_ldflags=(-fsanitize=address)
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} ${CFLAGS:-} -pthread -DRR_TEST_HAMLIB_MODULE -Wl,--export-dynamic -ffunction-sections -fdata-sections -Wl,--gc-sections -std=gnu11 -I. -Iinc -Ibuild/${PROFILE:-rrserver} \
   $(pkg-config --cflags glib-2.0 hamlib sqlite3) \
   rrserver/tests/multirig_live.c rrserver/backend.c \
   rrserver/backend.instance.c rrserver/backend.worker.c \
   rrserver/backend.internal-parts.c rrserver/hardware.c rrserver/hardware.dummy.c rrserver/si5351.c rrserver/hardware.si5351.c \
   rrserver/backend.internal.c \
   rrserver/rig.properties.c rrserver/rig.compat.c rrserver/rig.registry.c rrserver/tests/rig_media_stubs.c \
   rrserver/cfg.rig.c rrserver/database.c rrserver/database.rooms.c rrserver/database.users.c rrserver/database.accounting.c rrserver/defconfig.c \
   -L. -Wl,-rpath,"$PWD" -lrrprotocol -lrustyaxe -lfwdspmgr \
   $(pkg-config --libs glib-2.0 sqlite3) "${sanitizer_ldflags[@]}" \
   -Wl,--no-as-needed $(pkg-config --libs hamlib) -Wl,--as-needed ${LDFLAGS:-} \
   -o "$work/multirig-live"
# Also keep libhamlib itself mapped by linking it as a non-as-needed
# executable dependency above. Otherwise dlclose makes *its* allocation
# sites <unknown module> at process-exit leak checking.
# Keep the backend module mapped during LeakSanitizer's intermediate scan,
# otherwise post-dlclose stack frames appear as <unknown module>.
if [[ ${#sanitizer_ldflags[@]} -ne 0 ]]; then
   export RR_TEST_LSAN_DIAG=1
fi
python3 rrserver/tests/multirig_live.py "$work/multirig-live" "$work" "$@"
