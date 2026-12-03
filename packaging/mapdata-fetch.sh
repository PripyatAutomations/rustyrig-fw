#!/bin/sh
# Opt-in downloader for the machine-wide RustyRig map dataset.
# No network access occurs unless explicitly invoked or approved in debconf.
set -eu
# Without arguments, install both. Debconf explicitly passes only the
# selected scale(s); --force is optional for replacing existing files.
force=false
scales=
for arg in "$@"; do
    case "$arg" in
        --force) force=true ;;
        110|50)
            case " $scales " in *" $arg "*) ;; *) scales="$scales $arg" ;; esac
            ;;
        *) echo "Usage: $0 [--force] [110] [50]" >&2; exit 2 ;;
    esac
done
[ -n "$scales" ] || scales="110 50"
dest=${RR_MAPDATA_DIR:-/usr/share/rustyrig/maps}
case "$dest" in /*) ;; *) echo "Map destination must be absolute" >&2; exit 2;; esac
for cmd in curl ogr2ogr python3; do
    command -v "$cmd" >/dev/null 2>&1 || {
        echo "Missing $cmd (install curl gdal-bin python3 libsqlite3-mod-spatialite)" >&2
        exit 1
    }
done
# Fail before fetching if spatialite is absent.
python3 - <<'PY'
import sqlite3
db=sqlite3.connect(":memory:")
db.enable_load_extension(True)
db.load_extension("mod_spatialite")
db.close()
PY
# A new XDG user data directory will not exist yet; create it first.
# System installs are still root-owned, and ordinary users cannot create it.
mkdir -p "$dest" || {
    echo "Cannot create map directory $dest" >&2
    exit 1
}
if [ ! -w "$dest" ]; then
    echo "Map directory is not writable: $dest" >&2
    exit 1
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
for scale in $scales; do
    if [ -s "$dest/${scale}m.sqlite3" ] && [ "$force" != true ]; then
        echo "Already installed: $dest/${scale}m.sqlite3 (use --force to replace)"
        continue
    fi
    for layer in land admin_0_countries populated_places admin_1_states_provinces; do
        case "$layer" in land) group=physical;; *)group=cultural;; esac
        name="ne_${scale}m_${layer}.zip"
        url="https://naturalearth.s3.amazonaws.com/${scale}m_${group}/$name"
        echo "Fetching $name from Natural Earth"
        curl --fail --location --silent --show-error --retry 2 \
            --connect-timeout 15 --max-time 180 --max-filesize 26214400 \
            --proto '=https' --proto-redir '=https' \
            --output "$work/$name" "$url"
        [ -s "$work/$name" ] || exit 1
    done
    echo "Building shared ${scale}m SpatiaLite map"
    python3 /usr/lib/rustyrig/mapdata-import --scale "$scale" \
        --output "$work/${scale}m.sqlite3" \
        --land "$work/ne_${scale}m_land.zip" \
        --countries "$work/ne_${scale}m_admin_0_countries.zip" \
        --places "$work/ne_${scale}m_populated_places.zip" \
        --admin1 "$work/ne_${scale}m_admin_1_states_provinces.zip"
    tmp=$(mktemp "$dest/.${scale}m.sqlite3.XXXXXX")
    chmod 0644 "$tmp"
    cat "$work/${scale}m.sqlite3" > "$tmp"
    mv -f "$tmp" "$dest/${scale}m.sqlite3"
    echo "Installed $dest/${scale}m.sqlite3"
done
