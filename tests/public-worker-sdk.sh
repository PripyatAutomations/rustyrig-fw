#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Public worker API has no dependency on private client/server internals.
cat > "$tmp/check.c" <<'EOF'
#include <rustyrig/modem-worker.h>
#if RR_MODEM_WORKER_ABI_MAJOR != 1
#error unexpected worker ABI
#endif
#if RR_MODEM_FD_EVENTS != 1 || RR_MODEM_FD_PCM_RX != 4
#error unexpected RX descriptor contract
#endif
#if RR_MODEM_WORKER_EVENT_MAX != 512
#error event size contract changed
#endif
int main(void) { return RR_MODEM_FD_PCM_TX != 5; }
EOF
cc -std=c11 -Wall -Wextra -Werror -pedantic -Iinc -o "$tmp/check" "$tmp/check.c"
"$tmp/check"
grep -Fq 'Package: rustyrig-dev' debian/control
grep -Fq 'debian/rustyrig-dev/usr/include/rustyrig/modem-worker.h' debian/rules
grep -Fq 'debian/rustyrig-dev/usr/share/pkgconfig/rustyrig-worker.pc' debian/rules
grep -Fq 'Version: 1.0.0' packaging/rustyrig-worker.pc
echo 'PASS: public GPLv2 RustyRig worker header and Debian SDK manifest'
