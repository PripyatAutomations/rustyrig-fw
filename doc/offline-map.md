# Offline world map and decoded station spots

Use the **globe icon (Map)** on the main top toolbar to select the
full-size **Map** tab in the main workspace. The map is not a floating window
or a Terminal/decoder subtab. Selecting another tab preserves the map's pan
and zoom, and decoded spots continue to be collected while the map is hidden.
Its plate-carrée world map has independent **110m basemap**, **50m detail**, and **Maidenhead**
toggles (all three default on). You can install one, both, or neither data
package. Without data packages, the mathematical grid and decoded spots are
still displayed, with an in-tab diagnosis and **How to fix…** instructions
rather than a silent blank world map. **Map data…** in the map toolbar
downloads/repairs both scales with an explicit choice between a system-wide
installation (PolicyKit's `pkexec` authentication) and a personal install
without administrative privileges. If elevation fails or is declined, the
client offers the personal fallback. The download runs asynchronously and the
client rechecks the installed data when it finishes.

Personal map databases live under `$XDG_DATA_HOME/rustyrig/maps` (normally
`~/.local/share/rustyrig/maps`); the map, Maidenhead place lookup and
SDR-directory geography prefer shared `/usr/share/rustyrig/maps`
data, then fall back to the user's private map directory. An explicitly set
`RR_MAPDATA_DIR` override has highest priority. No radio client process
requires root or sudo privileges.

**Recheck map data** also reloads installed datasets without restarting
the client. It detects missing files, missing SpatiaLite modules and
incomplete land/country/place imports and logs the corresponding error.
Mouse wheel or touchpad scrolling zooms around the pointer, panning to keep
the same geographical point beneath the cursor. Left-drag pans. The map repeats horizontally across
the ±180° longitude seam, so panning east or west never reaches a blank edge.
Countries, grid lines, APRS spots and decoder markers repeat together;
right-clicking a wrapped spot still opens its details.
The map derives its background, land, coastline, grid, and marker contrast
from the GTK light/dark theme, and redraws when the theme changes. Dark GTK
themes use muted nighttime colors rather than a bright blue water background.
The **Config → Theme** tab also has **Map Colors — Light** and
**Map Colors — Dark** sections. The ocean, land, borders, place names,
grid lines, grid names, APRS and decoded station markers can each be set
to a custom `#RRGGBB` color, or returned to **Auto** for a GTK-derived
color. Changes preview immediately, and **Save Config** persists them;
named themes include map overrides when saved or selected.

The map's **Grid lookup…** button accepts a 4/6/8-character Maidenhead
locator and uses the shared offline datasets to report the **nearest mapped
populated place**, its approximate distance from the grid center, and the
**state/province and country** when the complete grid cell lies inside
those polygons. For example, the format is `Nearest mapped place (NN km),
State, Country`, not an exact address. The place can be some distance away;
no place is reported if none is within 200 km. Grid lookup works offline
with the installed map-data package; without it the result is unavailable.

Map labels scale with zoom and window size. At world scale (under 2×),
only major country names are shown. Between 2× and 4×, selected country names
and a few major cities appear; from 4× the labels focus on cities, with
progressively smaller places eligible at 8× and 12×. The label budget also
depends on viewport area, and collision checks suppress overlapping names.
Station callsign text starts at 4×; decoded station markers themselves are
always eligible to appear.


On first GTK startup, RustyRig asks for a **station callsign** (enter
`N0CALL` if none) and an optional **Maidenhead grid square**. Both persist
across restarts as `station.callsign` and `station.gridsquare` in
`client.db`. The first-run dialog does not repeat after the information is
saved; the map's **Station…** button can edit it later.

The map initially centers on the station grid's approximate center. Leaving
the grid empty enables mobile mode, which follows the selected active rig's
reported Maidenhead locator when available. Manual panning stops automatic
re-centering until the station settings are reapplied.

## Separate stores

The client does **not** add map tables to `client.db`.

- `$XDG_STATE_HOME/rustyrig/map.sqlite3` — application map catalog and
  future per-user map cache. It opportunistically loads the local SpatiaLite
  module (`libsqlite3-mod-spatialite`); map-data packages below are already
  SpatiaLite databases.
- Decoded station spots, recent observations, and optional raw decode logs
  use **session-only in-memory SQLite**. They are never saved to disk or
  restored after restarting the client. Existing legacy `spots.sqlite3`
  files are ignored (not automatically deleted).
- `/usr/share/rustyrig/maps/110m.sqlite3` — optional installed 1:110m
  Natural Earth SpatiaLite layers (read-only).
- `/usr/share/rustyrig/maps/50m.sqlite3` — optional installed 1:50m
  Natural Earth SpatiaLite layers (read-only).

When `XDG_STATE_HOME` is unset, GLib's normal user state directory is used.
For testing without installing a package, set `RR_MAPDATA_DIR` to the
directory containing `110m.sqlite3` and/or `50m.sqlite3`.

## Shared install-time map download

The `rustyrig-common` Debian installer offers a **multi-select** for the
shared Natural Earth datasets. **Both are preselected**, but the installer still
prompts on fresh installations, and unchecking them skips all network access.
Ordinary package upgrades never trigger an automatic download.

| Detail | Compressed download (approx.) | Allow for installed database |
| --- | ---: | ---: |
| 110m overview — world map and country outlines | 0.45 MB | 10 MB |
| 50m detail — finer coastlines, states and cities | 2.7 MB | 50 MB |
| Both | 3.1 MB | 60 MB |

Download estimates sum the four relevant ZIPs published by Natural Earth
(land, countries, admin-1 subdivisions and populated places). Populated
places are **included** with each selected scale: approximately **0.12 MB**
of the 110m download or **0.54 MB** of the 50m download; there is no
separate checkbox for place names. Actual download
sizes may change, and the disk figures are **planning allowances**, not
measured SpatiaLite outputs. Additional temporary space is required during
conversion. Selecting just one scale downloads **only that scale**.

The installer runs `/usr/lib/rustyrig/mapdata-fetch` with the selected scales,
downloads the ZIP archives over HTTPS, imports them as SpatiaLite and
atomically installs each database in `/usr/share/rustyrig/maps`. Both rrclient
and rrserver use this single machine-wide copy. Existing databases are not
overwritten during routine upgrades.

The optional fetch needs `curl`, `gdal-bin`, `python3` and
`libsqlite3-mod-spatialite`; a failed fetch does not block package
configuration. For a later download or retry run:

```sh
sudo dpkg-reconfigure rustyrig-common
# Or, without debconf:
sudo /usr/lib/rustyrig/mapdata-fetch 110      # overview only
sudo /usr/lib/rustyrig/mapdata-fetch 50       # detailed only
sudo /usr/lib/rustyrig/mapdata-fetch 110 50   # both
```

To intentionally replace existing map databases, pass `--force` to the
helper alongside the desired scales. An administrator can also install the independently built map-data
Debian packages below. Nothing fetches imagery or maps at application runtime.


## Build optional datasets

Natural Earth supplies public-domain geographic data at both scales:
https://www.naturalearthdata.com/downloads/

Install `gdal-bin` and `libsqlite3-mod-spatialite`, then obtain **land**,
**admin_0_countries**, **admin_1_states_provinces** and
**populated_places** Natural Earth shapefiles
or ZIPs for each desired scale. Import and build an optional independent Debian
package:

```sh
bash tools/mapdata-package.sh 110 dist \
  ne_110m_land.zip ne_110m_admin_0_countries.zip ne_110m_populated_places.zip \
  ne_110m_admin_1_states_provinces.zip
bash tools/mapdata-package.sh 50 dist \
  ne_50m_land.zip ne_50m_admin_0_countries.zip ne_50m_populated_places.zip \
  ne_50m_admin_1_states_provinces.zip
sudo dpkg -i dist/rustyrig-mapdata-{110m,50m}_1.1.0_all.deb
```

These files are **not bundled or downloaded at application runtime**.
Installing both provides the coarse global basemap and higher-detail geometry
simultaneously. The 110m and 50m layer switches are independent, and disabled
layers do not query their databases.

The optional **admin-1** polygons are imported as `ne50_admin1` and
`ne110_admin1` (state/province names, postal codes and parent country).
They are used for **Receiver Directory** subdivision grouping when a receiver
has a valid Maidenhead grid but no recognizable state/province in its
published location. A grid cell must be entirely contained within exactly
one matching subdivision polygon; otherwise no subdivision is inferred.
Existing published subdivision codes take precedence, and the original
catalog records are not rewritten. The more detailed 50m dataset is preferred;
110m is a fallback. At map zoom 2× and above, installed admin-1
polygons are also drawn as state/province borders. Map packages built without
the optional sixth argument remain supported but cannot provide admin-1
geographic classification or borders.


Note: these scripts are manual package builders; they are not yet wired into
`rrpk`'s automatic build/publish pipeline.

## Decoder spots and grid precision

The map listens to `RR_LOCAL_MODEM_DECODE`, including subscribed remote
decoders. It extracts the **decoded text** from FT8 worker JSON rather than
trying to parse the JSON envelope as a callsign exchange. Every successfully
decoded text line is retained in the compact **Recent decodes** feed next to the
map (● located, ○ unlocated), with age in minutes and measured SNR if present.
The feed defaults to **Hide unlocated** (checked), so only decodes with an
explicit map position appear in the sidebar. Uncheck it to see unlocated
messages without losing any decodes.
The feed is always active regardless of optional full raw logging;
its observations are kept in session memory (up to 24 hours / 5000 rows).
Both filters affect the presentation, not the decoder event stream.

A geographical marker is drawn **only when** the decoded text supplies a valid
Maidenhead locator beside a plausible callsign, or an APRS position report.
Without a locator the decode is shown only if **Hide unlocated** is
unchecked, never at a guessed coordinate. The marker uses the *center of the grid's bounding box*, not an
exact transmitter location. Callsign registration alone never supplies a
location. There is no external callsign lookup for map placement.

The 2-, 4-, 6- and 8-character Maidenhead conversion is standalone C and
does not need any GIS data. The visible coarse grid is 20° longitude × 10°
latitude; when zoomed in, the 4-character 2° × 1° grid is overlaid.

The **Log all decodes** checkbox is **off by default**. It enables a
more detailed, bounded raw-decode log **in memory for this session only**.
Located spots are collected independently of this setting.

The **CQ Only** checkbox above the recent-decodes feed filters both
geographically placed markers and the feed to messages containing a standalone
`CQ` token, including APRS observations. Unchecking it shows non-CQ
decodes too, subject to the separate **Hide unlocated** feed-only filter. It does not enable raw-decode logging. The session store includes indexed CQ metadata and nullable SNR values.

Spot and callsign marker sizes remain fixed. Older observations gradually
fade in opacity (12-hour exponential time constant, minimum 13% opacity);
fading refreshes each minute while the map is open. Stored spot timestamps
are never rewritten to implement fading.

### APRS packet fixes and decoder layers

The existing APRS/Dire Wolf modem decode events now feed this same offline
map. AX.25 lines containing supported APRS position reports are decoded into
**reported coordinates** (plain `DDMM.hhN/DDDMM.hhW` or compressed base-91)
and held in session memory with `mode=aprs` and an empty `grid`.
Non-position traffic and malformed/ambiguous coordinates are not plotted.
This is a coordinate transmitted by a station, not an independently verified
GPS location. The map never guesses a location from a callsign or network
address.

Map marker **color represents the RF band** (using the recorded dial
frequency), while **shape represents the decoder mode**: circles for FT8/FT4,
squares for PSK31/PSK, stars for APRS, triangles for Olivia, diamonds for
WEFAX/SSTV, and hexagons for other decoders. The **Legend…** button lists the
band colors and shapes. An unavailable or unrecognized RF frequency uses
the theme's default spot color rather than guessing a band. Age fading is
applied uniformly without changing either dimension. An
**APRS positions** checkbox independently shows/hides packets; **CQ only**
filters both APRS and grid spots, so non-CQ APRS markers disappear while
CQ filtering is enabled. Only the newest
visible position per APRS callsign is rendered, while the session retains
bounded location history. Right-click a marker to inspect its reported
location or grid precision, original message, mode, timestamp and frequency.
Small non-overlapping labels show callsign, age in minutes and decoder-measured
SNR (when available) from 2× zoom. The FT8 worker currently emits
`sync_score` rather than actual SNR; the UI does not mislabel that score
as dB or invent an SNR value.

### Map history retention

Both `spots` and opt-in `raw_decodes` are bounded by **age and row count**,
rather than running unbounded. Initial defaults are 90 days / 50,000 rows for
located spots, and 14 days / 25,000 rows for raw decodes. The map's
**History…** dialog can adjust these limits (1–3650 days, 100–500,000
rows). `Log all decodes` stays disabled until the operator opts in.

Maintenance runs on the GTK-owned in-memory store at startup and hourly,
and immediately after changing the retention limits. The limits themselves
are session-only and reset at restart. No map spots or decoder histories are
written to a persistent database. Existing legacy `spots.sqlite3` files are
left untouched and never loaded.

### Further integration TODO

- rrserver advertises datasets with a content hash, edition, scale, and
  available layers; authenticated clients download bounded pieces only when
  needed and cache them by hash. No arbitrary server-provided executable
  SQLite extensions or file paths.
- Internet fallback must be opt-in and use a provider that explicitly permits
  the intended caching/offline use. The existing view works entirely offline.
- Geo-index spot queries, viewport clipping/caching for large 50m layers,
  frequency/mode filters, hover details, exact-grid rectangles,
  and fully decoded APRS object/item and ambiguity reporting.
- Test the GTK map against both real packaged basemaps and run end-to-end
  live-radio decoder-to-map tests. The isolated SQLite/position parsing test
  and GTK syntax build now run in CI, but no display/server/hardware test is
  implied by these checks.

## Tests

```sh
bash rrclient/tests/test_map_store.sh
make test
```
