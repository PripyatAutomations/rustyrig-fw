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
# The Debian limited-security-support list includes a rust.* source regex:
# RustyRig is C, and must not inherit Rust's statically linked crate warning.
source_name=$(sed -n 's/^Source: //p' debian/control | head -1)
changelog_name=$(sed -n '1s/ .*//p' debian/changelog)
if [ "$source_name" != "rr-fw" ] || [ "$changelog_name" != "$source_name" ]; then
   echo "FAIL: Debian source must be rr-fw and agree with changelog ($source_name/$changelog_name)" >&2
   exit 1
fi
case "$source_name" in
   rust*|golang*) echo "FAIL: source name matches limited security-support pattern" >&2; exit 1 ;;
esac
echo "PASS: Debian source name and changelog match; no spurious Go/Rust security warning"
echo "PASS: Debian control fields unique per source/binary stanza"
