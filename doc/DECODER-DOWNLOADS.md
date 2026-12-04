# Decoder image downloads and provenance

The GTK decoder viewer reconstructs raster images from validated, bounded
modem events. It writes completed images to:

`~/rrfiles/Downloads/<MODE>/YYYYMMDDTHHMMSSZ_<frequency>Hz_<submode>[_source-...][_grid-...][_site-...]_<unique-id>.png`

At present, WEFAX, SSTV and FeldHell use the shared
`rrclient/gtk/gtk.decoder-archive.inc` helper. Images are written with
exclusive creation and no-follow semantics, and receive a matching
`.txt` metadata sidecar.

The sidecar includes mode/submode, RF frequency when known, PCM source ID,
a bounded list of known upstream PCM nodes, direct and possible upstream
**Flow** membership, and known receiver grid / rrprotocol site ID.
**Unknown source metadata remains `unknown`**; never populate it using the
client's own location merely because the operator is listening remotely.
If mixing creates multiple possible upstream sources, topology alone is not
proof of where the audio originated.

Text decodes continue using `~/rrfiles/Decodes/<mode>/<YYYY-MM>/<day>.csv`,
separate from images intended for Downloads.

## Receive-completion requirements

- **SSTV:** valid VIS/framing, successful decode, and substantial image
  coverage before archiving. Partial/stalled frames remain visible but are
  not downloaded automatically.
- **WEFAX:** the worker streams progressive raster lines immediately, but
  a raster alone is not proof of a fax. A file is saved as an explicitly
  *candidate* only after at least 80 lines, 24 informative lines, and
  20 spatially coherent adjacent rows. Very short/noisy rasters remain
  unverified and do not leave worker-side PGM files. Full APT start/stop
  detection, phasing lock, auto IOC/LPM selection and on-air validation
  are still incomplete. Never label this heuristic as confirmed sync.
- **FeldHell:** captured raster archive is separate from text OCR; the
  receiver does not invent decoded text from image pixels.

An opt-in raw WEFAX worker PGM diagnostic (RR_WEFAX_ARCHIVE=1) remains
distinct from the GTK PNG Downloads. That worker never trusts remote paths.

## Scripting / routing future work

The current `routing.graph.*` and `routing.trace` RustyScript functions
are read-only and limited to currently known graphs. They provide useful
bounded upstream/downstream inspection, but do not prove RF ownership across
rrprotocol nodes, serial tunnels, mixed audio buses or unknown drivers.

The next provenance schema should record:
- source node and **output pin**, ordered upstream links and channel masks;
- unique or ambiguous origin states, including mixing/fanout;
- authoritative origin site ID, declared grid/coordinates and timestamp;
- any control/PTT permissions separately (tracing grants no TX authority).

Scripts and the GUI should consume the same typed graph/property metadata,
not parse block names or arbitrary display labels to guess provenance.
See `doc/RUSTYSCRIPT-API-REVIEW.md` for the pre-public compatibility gate.
