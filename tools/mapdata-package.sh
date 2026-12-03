#!/usr/bin/env bash
# Build one independently installable Natural Earth scale package.
# Usage: tools/mapdata-package.sh 110|50 OUTPUT_DIR LAND.zip COUNTRIES.zip PLACES.zip [ADMIN1.zip]
set -euo pipefail
if (( $# != 5 && $# != 6 )); then
   echo "Usage: $0 110|50 output-dir land.zip countries.zip places.zip [admin1.zip]" >&2
   exit 2
fi
scale=$1 out=$2 land=$3 countries=$4 places=$5
admin1=${6:-}
admin1_args=()
if [[ -n "$admin1" ]]; then admin1_args=(--admin1 "$admin1"); fi
case "$scale" in 110|50) ;; *) echo 'Scale must be 110 or 50' >&2;exit 2;; esac
command -v ogr2ogr >/dev/null || { echo 'Install gdal-bin' >&2;exit 1; }
command -v dpkg-deb >/dev/null || { echo 'Install dpkg-dev' >&2;exit 1; }
root=$(cd "$(dirname "$0")/.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
pkg="rustyrig-mapdata-${scale}m"
mkdir -p "$stage/DEBIAN" "$stage/usr/share/rustyrig/maps" "$out"
python3 "$root/tools/mapdata-import.py" --scale "$scale" \
   --output "$stage/usr/share/rustyrig/maps/${scale}m.sqlite3" \
   --land "$land" --countries "$countries" --places "$places" \
   "${admin1_args[@]}"
bytes=$(stat -c %s "$stage/usr/share/rustyrig/maps/${scale}m.sqlite3")
size=$(( (bytes+1023)/1024 ))
cat >"$stage/DEBIAN/control" <<EOF
Package: $pkg
Version: 1.1.0
Architecture: all
Maintainer: RustyRig contributors
Depends: libsqlite3-mod-spatialite
Section: hamradio
Priority: optional
Installed-Size: $size
Description: Offline Natural Earth 1:${scale}m maps for RustyRig
 Country, optional state/province, land, and populated-place features in SpatiaLite SQLite format.
 No network access is used by the client to read this data.
EOF
dpkg-deb --build --root-owner-group "$stage" "$out/${pkg}_1.1.0_all.deb"
echo "Built $out/${pkg}_1.0.0_all.deb"
