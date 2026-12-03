#!/usr/bin/env python3
"""Build a self-contained Natural Earth SpatiaLite map-data package database.

Inputs are locally obtained Natural Earth SHP files or ZIPs. The application
does not fetch map tiles or phone home. Install gdal-bin and
libsqlite3-mod-spatialite to run this tool.
"""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys

LAYERS = {"land": "land", "countries": "admin_0_countries",
          "places": "populated_places", "admin1": "admin_1_states_provinces"}

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scale", choices=["110", "50"], required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--land", type=Path)
    p.add_argument("--countries", type=Path)
    p.add_argument("--places", type=Path)
    p.add_argument("--admin1", type=Path, help="Natural Earth admin-1 state/province polygons")
    args = p.parse_args()
    if not any((args.land, args.countries, args.places, args.admin1)):
        p.error("provide at least one local Natural Earth file")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists():
        args.output.unlink()
    db = sqlite3.connect(args.output)
    try:
        db.enable_load_extension(True)
        db.load_extension("mod_spatialite")
        db.enable_load_extension(False)
        db.execute("SELECT InitSpatialMetaData(1)")
        db.execute("""CREATE TABLE rr_map_layers(
            name TEXT PRIMARY KEY,scale INTEGER NOT NULL,
            kind TEXT NOT NULL,source TEXT NOT NULL DEFAULT 'Natural Earth',
            installed_at INTEGER NOT NULL DEFAULT (unixepoch()))""")
        db.commit()
    finally:
        db.close()
    for kind in LAYERS:
        src = getattr(args, kind)
        if src is None:
            continue
        if not src.is_file():
            p.error(f"missing {kind} source: {src}")
        table = f"ne{args.scale}_{kind}"
        source = f"/vsizip/{src.resolve()}" if src.suffix.lower() == ".zip" else str(src.resolve())
        cmd = ["ogr2ogr", "-f", "SQLite", "-update", "-overwrite",
               "-t_srs", "EPSG:4326", "-nln", table,
               "-lco", "GEOMETRY_NAME=geometry"]
        if kind != "places":
            cmd += ["-nlt", "PROMOTE_TO_MULTI"]
        cmd += [str(args.output), source]
        print(f"Importing {kind} from {src}", file=sys.stderr)
        subprocess.run(cmd, check=True)
        db = sqlite3.connect(args.output)
        try:
            db.execute("INSERT OR REPLACE INTO rr_map_layers(name,scale,kind) VALUES(?,?,?)",
                       (table, int(args.scale), kind))
            db.commit()
        finally:
            db.close()
    print(args.output)

if __name__ == "__main__":
    main()
