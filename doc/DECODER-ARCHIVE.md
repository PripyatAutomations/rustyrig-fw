# Decoded images and provenance

Image decoders save completed receiver-side rasters to
`~/rrfiles/Decodes/<mode>/`, not `~/rrfiles/Downloads/` (which is
reserved for downloaded files from shares).

Current raster families: WEFAX, SSTV and FeldHell. Each saved PNG has a
matching `.txt` with the same stem. The UTC timestamp, exact RF dial
frequency (when known), decoder submode, and PCM source ID are included in
the PNG filename; the sidecar repeats these and provides fields for
receiver gridsquare, rrprotocol site ID and named routing Flows.

Unknown information is explicitly `unknown` or `none-known`.
A direct Flow membership is recorded when the PCM source ID is an
explicit member of that Flow. A complete upstream Flow provenance chain
is not yet verified and is labelled accordingly. The receiver's grid is
**never** replaced by the client's grid merely because that's available.
RF frequency 0 means unavailable, not DC reception.

### Reception confidence

WEFAX's current FM discriminator scans continuously. It has not acquired
a validated APT/phasing lock, so it marks live rasters as **unverified**.
At the end of a chart a basic pixel-variation heuristic reports
`candidate` or `unverified` along with received/varied line counts;
the preview is not proof of a real received image. Only candidate
rasters with enough decoded lines are archived. False candidates remain
possible until APT/phasing detection, line synchronization and end-of-fax
recognition are implemented.

SSTV archiving requires a nonfailed VIS-synchronized frame with at least
90% completed scanlines. FeldHell saves a long enough completed ticker
rather than a stream of blank fragments. Receiver-side reconstruction
uses bounded worker raster events and does **not** trust worker-provided
filesystem paths.

### Future provenance

Expose a stable, typed C snapshot-traversal API shared between the
client, server and RustyScript. It must identify the exact source
endpoint, rrprotocol server/site and gridsquare when authenticated,
and all named Flow groups intersecting the path. Mixing and fan-in
require multiple possible origins, not a fabricated single attribution.
