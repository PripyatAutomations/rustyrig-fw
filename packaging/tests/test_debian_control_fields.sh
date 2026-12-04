#!/bin/sh
# Reject duplicate Debian control fields before dependency resolution/build.
set -eu
cd "$(dirname "$0")/../.."
awk '
  /^[[:space:]]*$/ { delete seen; stanza++; next }
  /^[A-Za-z0-9][A-Za-z0-9-]*:/ {
    key=$1; sub(/:$/, "", key);
    if (seen[key]++) {
      printf "debian/control:%d: duplicate field %s in stanza %d\n", NR, key, stanza+1 > "/dev/stderr";
      bad=1;
    }
  }
  END { exit bad?1:0 }
' debian/control
echo "PASS: Debian control fields unique per source/binary stanza"
