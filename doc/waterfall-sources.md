# Spectrum and waterfall sources

A waterfall is a **view of a spectrum source**, not a KiwiSDR feature. Multiple
sources may be attached to the same room/VFO and rendered by the same dockable
or floating GTK panel (and ultimately the browser WebUI).

## FM-DX RF band-scan snapshots (December 2026)

FM-DX Webserver's optional [Spectrum Graph plugin](https://github.com/AmateurAudioDude/FM-DX-Webserver-Plugin-Spectrum-Graph)
does **not** expose a continuous SDR FFT. It uses the shared radio/tuner
to sweep the FM broadcast band and stores results from that scan.

The native `rrbridge-fmdx` driver now supports a **passive, read-only RF
spectrum snapshot** when the operator has installed and enabled this
plugin. With waterfall requested, it reads the plugin's documented
`GET /spectrum-graph-plugin` response (with
`X-Plugin-Name: SpectrumGraphPlugin`), never issues scan or tuning
commands, and only publishes newly completed scans at most 15 minutes old.
The `sd`/antenna-specific `sdN` CSV contains `frequency-kHz=signal`
pairs. The bounded converter in `rrbridge/fmdx.sweep.h` validates
monotonically increasing RF frequencies, interpolates at most 4096 scan
points into the generic 1024-bin `rr_bridge_spectrum_row`, and sends
that on FD 5. This is **relative signal level**, not calibrated dBm.

The GET runs through a nonblocking libcurl multi handle; the 20-second
normal polling cadence and 90-second error backoff are independent of
MP3 audio. Disabled waterfall does no HTTP work, an unavailable plugin
cannot stop audio, and a server 404 is logged once. The bridge never
automatically starts a hardware sweep or overrides another listener.

**Important UI semantics:** A completed scan is a *static historical
RF trace*, not a live scrolling waterfall. The existing RF viewer
receives an individual row only when a fresh scan appears; normal
spectrum staleness behavior still applies. A persistent scan-history
presentation with timestamp/age is a separate UI feature. The AF
waterfall from decoded FM-DX MP3 is a separate, continuously updated
*audio-frequency* source (0–8 kHz for the 16 kHz bridge PCM), not an
RF spectrum.

Other native bridge RF waterfalls already include KiwiSDR/compatible
Web-888, OpenWebRX(+), SpyServer FFT and UberSDR spectrum. For
`rtl_tcp`, a usable RF panorama must be derived from its CU8 IQ;
NovaSDR and other demodulated-audio-only bridges do not presently
advertise a native RF waterfall.

## Source model

Each source advertises `source.id` (stable per producing endpoint),
`owner.node`, `room`, `rig.uuid`, `vfo.uuid`, `kind`, `bins`, `units`,
`sample-rate` (where applicable), `frequency.low`, `frequency.high`,
`epoch`, and an optional `tuneable` flag.

- **AF-local:** client computes an FFT/STFT of *decoded RX PCM before the
  room's routing and speaker gain*, independently for each subscribed RX stream.
  No upstream waterfall subscription or server CPU is required. The axis is
  audio frequency (0..sample_rate/2 for mono PCM); *never* label it as an RF
  sweep. Use an absolute offset from the tuned carrier only when demodulation
  metadata explicitly defines the mapping. Default 16 kHz mono PCM spans 0–8 kHz.
- **AF-server:** server (or an external DSP source) publishes a demodulated
  audio spectrum for a receiver. Axis is audio frequency. Useful for thin
  clients and WebUI receivers that do not perform local PCM FFT.
- **RF-server:** an SDR driver, an external SDR node, or a physical transceiver
  publishes spectral rows from its RF receiver. Axis is absolute RF frequency;
  the data provider controls usable span, resolution, and zoom limits.
- **IQ-derived:** an SDR backend may eventually compute its own wideband
  spectrum from IQ data. Identical downstream shape to RF-server.

Do not invent separate Kiwi, RTL-SDR, SoapySDR, etc. rendering protocols.
Providers adapt their native FFT/waterfall formats to the generic spectrum row.

## Spectrum row contract

Use the existing media subsystem `RR_BINFRAME_SUBSYS_WATERFALL` (0x03) with
an explicit versioned format negotiated in the media catalog, for example
`sp08` (8-bit log-power levels) initially and `sp16` for higher dynamic
range. Do **not** treat waterfall rows as an ordinary video codec.

A row has a timestamp, source/stream identity, frequency minimum/maximum,
bin count, bin-center conventions, logarithmic power reference and quantization
scale, sequence number and data bytes. The owner/room/VFO relationships are
published once in the channel catalog. Metadata updates (retune, sample-rate,
FFT length/zoom, frontend selection) advance an epoch; clients discard stale
rows for previous epochs.

Producers must bounds-check bin counts, bandwidth, frame sizes and rate.
Consumers reject malformed/mismatched epochs. When the panel is hidden or
has no subscribers, producers should avoid FFT computation or upstream WF
connections. If several viewers share a stream, rrserver fans it out once.

## AF client pipeline

Decoded mono PCM -> bounded single-producer queue -> local spectrum worker ->
Hann-window STFT -> dBFS magnitude -> generic spectrum-row ring -> GTK or WebUI
renderer. Tap **before** mixing/volume adjustments so an AF panel targets one
room/stream even if the user has muted it or panned it to one ear.

Default FFT 1024 or 2048 at 16 kHz, 50–75% overlap and ~10–20 visual rows/s.
Provide configurable FFT size, averaging, floor/ceiling, color gradient and
history duration. Use a bounded queue and drop old spectrum input under load:
the RX audio worker must not block on drawing or FFT. A waterfall panel must
not affect the independently timed 20 ms PCM playback engine.

For mixed audio, optionally add an explicit `mixed audio` source; this is not
interchangeable with an individual receiver AF waterfall.

## UI lifecycle

The floating/dockable panel is keyed to a room/VFO plus *selected spectrum
source*. Offer an explicit selector, for example `Audio (local)` and
`Receiver RF (server)`, with both open simultaneously if desired. Preserve
source selection, dock state, zoom, gain and color settings across tab changes.
Closing the panel un-subscribes only its waterfall source; it must not stop
RX audio or destroy the receiver.

RF clicks may request tuning only if the selected source advertises tuning
capability and the operator has a resource grant; AF clicks display audio
frequency or configure a separately authorized audio filter. Never interpret
an AF bin as an absolute RF tune request.

In both implemented TUI waterfall views, Ctrl+Plus/Minus zooms the
waterfall (not the enclosing terminal or the chat text). The mouse wheel
zooms only when hovering over the waterfall, centered near the pointer.
Outside the Terminal decoder waterfall, the wheel continues scrolling the
text output. The local SDR waterfall uses single-click to tune and does
not assign zoom to double-click; the decoder AF waterfall does not tune
on click. The decoder viewport shows its low/high audio frequency bounds
and retains its zoom independently of the RF waterfall.
Tab remains available for ordinary widget navigation.

## Backend responsibilities

- `rrbridge-kiwi` may open a separate `W/F` connection when there is demand,
  normalize its spectral rows and publish through a generic host callback.
- Future WebSDR bridges do the same with their own native protocols.
- Hardware SDR/rig adapters may produce power bins from native waterfall APIs
  or local IQ. The renderer does not know or care which driver produced them.

## Implementation order

1. Add common spectrum source descriptor, row validation and test vectors to
   librrprotocol; preserve existing audio/video routing.
2. Add per-RX-stream local AF FFT tap on decoded PCM and bounded worker queue.
3. Implement reusable spectrum-row viewer with a GTK dock/float lifecycle.
4. Add server-side spectrum publication/subscriptions (demand-driven) and a
   first RF provider, Kiwi `W/F`.
5. Expose the identical catalog and row decoding in browser WebUI.

Acceptance tests: no audio underruns from FFT load, source switch while playing,
reconnect epochs, wide/narrow frequency spans, simultaneous AF/RF panes, mute
without stopping analysis, no server WF connection when no subscribers, and
safe teardown on deleted SDR rooms.

## Direct local Kiwi and per-VFO floating panels (October 2026)

The local client now has an independently floating local Kiwi tuning panel.
The legacy rig VFO widget remains a singleton driven by global room selection.
Do not clone `create_vfo_box()` as-is: its global frequency/PTT/mode
pointers and room-bound CAT senders would make windows control each other.
For arbitrary VFO windows, introduce a per-panel model:

- Identity: (provider instance ID, receiver or rig UUID, VFO ID), not a
  selected chat tab. Local instances must have independent stable IDs.
- Each panel owns its frequency/mode widgets, receive-only/TX capabilities,
  tuning completion state, subscription token, and spectrum source selection.
- Tuning dispatch goes through the bound provider adapter (local bridge IPC or
  remote server control); never through the global selected room.
- Destroying the panel removes only its UI subscriptions; it does not destroy
  a receiver shared with another panel. Closing the last local receiver
  consumer may separately trigger receiver teardown by explicit policy.

### Kiwi remote RF waterfall integration requirements

1. Open Kiwi's *separate* waterfall WebSocket (`W/F`) alongside the existing
   audio WebSocket (`SND`) in `rrbridge/module.kiwi.c`. Drive both sockets
   from the bridge's existing Mongoose manager; keep distinct connection
   pointers, handshake/configuration states, retry counters, and watchdogs.
   Audio must stay online if the waterfall connection fails.
2. Decode native waterfall binary rows into a common spectrum-row contract.
   Include receiver identity, center/span or min/max Hz, bin count, power
   quantization/reference, frame timestamp, and retune epoch. Validate row
   sizes before allocating. Native bins are RF—not audio FFT.
3. Add a bounded spectrum transport from bridge to its host, separate from the
   PCM socket and control IPC. Prefer a third `SOCK_SEQPACKET` FD with
   versioned spectrum headers; never block `SND` polling on spectrum frames.
   Extend `rrbridge` host callbacks/capabilities and increment their ABI
   versions together with the host.
4. For local clients, feed the normalized rows into the GTK spectrum ring.
   For remote clients, make the server publish the same rows through
   `RR_BINFRAME_SUBSYS_WATERFALL`, with explicit subscription interest,
   bounded rate and fanout (one upstream W/F stream per receiver, not per
   listener).
5. The floating VFO gets a compact RF spectrum strip at its top. It appears
   only after a source descriptor and a validated fresh row arrive; hide it
   when unsupported, unsubscribed, stale, or disconnected. A full waterfall
   window can share the same source/ring. The axis must show real RF Hz,
   including tuning changes and zoom/span updates.
6. Add tests for fragmented/invalid W/F frames, endianness, bin-count
   mismatch, epoch discontinuity, reconnect, retune, source switching,
   and multi-subscriber fanout. Constrain frame rates so heavy RF drawing
   cannot delay audio IPC or RTP polls.

**Important:** the new floating local Kiwi panel currently provides tuning,
not a spectrum. Its RF strip stays absent until the above data path exists.

## Local Kiwi RF spectrum prototype

The local `rrbridge-kiwi` now opens a separate W/F websocket when
`[bridge:instance] waterfall=true`. Local rrclient sets this on its
temporary Kiwi instance. Uncompressed 1040-byte W/F messages containing
1024 bins are copied into a bounded independent `SOCK_SEQPACKET` channel
(FD 5) using `rrbridge/spectrum.row.h`. A full socket drops spectrum
rows without holding up SND. The local VFO panel has a spectrum trace
and a shallow waterfall history; neither is displayed until an actual
validated spectrum row arrives. Disconnect and stale rows hide the strip.

This is deliberately only the **local, full-span prototype**. Kiwi
`SET zoom=0 cf=0` selects its full RF span; the viewer labels this
as RF MHz, not audio frequency. Follow-up work must decode the
server-advertised W/F center, span, start and zoom precisely, move the
RF frame schema into librrprotocol, implement zoom/frequency-follow,
and publish versioned network frames from rrserver with demand-based
fanout. Non-1040-byte/compressed W/F payloads are ignored.
The server bridge now forwards spectrum for capable receivers: its rrbridge
child owns a separate bounded FD 5, and the server publishes subscribed
10 Hz RF rows over a room-authorized WATERFALL media channel. The payload
uses versioned network-byte-order `rf01` framing; native bridge IPC structs
are never transmitted over WebSockets or mesh links. When a client joins
an eligible receiver room, it subscribes to its RF channel and lists it in
the shared RF Spectrum selector. Remote viewing reuses the local renderer;
remote zoom crops received bins without changing another user's SDR tuning.
The local VFO CAT tuning command is intentionally not used for remote rows.

Each RF channel has its own delivery queue limit, and only subscribers
receive data. The server opens the Kiwi W/F WebSocket only while its RF
channel has listeners, independently of SND audio. The full data path still
requires installed matching rrserver/rrclient/rrbridge binaries and
runtime testing with a real remote Kiwi, including multi-hop mesh relays.

## AF waterfall display and dBFS scaling
The AF visualizer provides independent Spectrum, Waterfall, Bars, combined
Spectrum + Waterfall, and Waterfall + Bars views. Its palette selector includes
basic perceptual/monochrome and SDR-inspired schemes. The SDR-named schemes are
local approximations, not claims of exact reproduction of another program's
proprietary palette tables.

AF row values are calculated as `20*log10(magnitude / (FFT length * 8192))`;
they are dBFS-like levels based on signed 16-bit PCM. The display therefore
uses a fixed nominal window from -90 dBFS to -30 dBFS (with the Gain control
shifting that window), rather than estimating and subtracting a new noise floor
every frame. Per-frame floor normalization can make stationary wideband noise
look bright and nearly full-scale, even with no strong carrier. A real AM
station is expected to show a persistent narrow carrier/sideband structure;
this local AF analyzer sees only demodulated PCM (0-4 kHz), not the RF tuning
spectrum. Validate against known silence, injected tones/noise, and independently
captured PCM before treating colors as calibrated power measurements.

## Client AF output and RF VFO selectors (November 2026)

The GTK AF waterfall is now an independent, resizable floating panel instead
of being embedded separately in each receiver chat tab. Its source selector
offers the final local RX mixer **Left**, **Right**, **Mixed**, and a combined
**Stereo L/R** view by default, plus individual received streams enumerated
from the Audio Graph snapshot. Selecting an individual stream intentionally
taps decoded audio *before* mixing, muting and routing; the output modes tap
the **post-routing, post-ear-gain, interleaved stereo PCM** in
`rx_sink_output()`, immediately before sending it to the fwdsp speaker
pipeline. Any additional effects or volume controls inside that downstream
pipeline, or external system mixer changes, are **not** measured by this tap.
For the stereo overlay, left energy is cyan and right energy amber, with
shared bins blending toward pale colors. These hues are independent of the
single-channel palette.

The tap is allocation-free in the 20 ms mixer callback and submits samples
through the existing nonblocking AF analyzer queue. FFT processing and drawing
remain on their own threads. Analyzer results and the graph stream inventory
are delivered to GTK as copied messages; closing or hiding the view disables
its listener.

The RF floating panel defaults to **Follow Active** VFO and offers explicit
VFO A–Z entries only for online local bridges advertising waterfall support.
Selecting a VFO does **not** change the active CAT/room focus or audio route.
Local RF events now carry their originating VFO identity, rather than silently
discarding rows from inactive VFOs. The panel filters rows for its selection,
and its zoom and tune requests target that same VFO. These capabilities work for local bridges; server-hosted remote
sources are discovered through their receiver-room WATERFALL media channels,
with their own subscription and network spectrum-row transport.

Acceptance: switch between two concurrent local RF-capable receivers, pin one
while changing the active VFO, verify active-follow recovers on selection,
and confirm left-only/right-only final output yields the appropriate cyan or
amber pattern in the combined AF waterfall.

## Wideband AF display

The AF analyzer publishes all 2049 bins from its 4096-point FFT at 16 kHz
PCM, covering 0–8 kHz (including the Nyquist bin) for wide AM reception.
The frequency bin resolution remains 3.90625 Hz. The 1× AF waterfall shows
the full bandwidth; 2×/4×/8× zoom spans are 4/2/1 kHz, initially centered
at 4 kHz, and horizontal dragging pans within 0–8 kHz. Scale labels,
RX/TX markers, click-tuning and spectrum/waterfall samples share the same
viewport. Audio sources remain at their existing PCM rate; a source with
a narrower receive filter simply shows less high-frequency content.

## AF modem offset controls (GTK)

When the selected rig reports a RustyRig logical modem/data mode
(`M-U`, `M-L`, `MFM`, `D-U`, `D-L` or `DFM`), the AF waterfall
shows distinct RX (cyan) and TX (amber) audio-frequency markers.

- Left-click the AF waterfall to set the **RX** audio offset.
- **Shift+left-click** to set the **TX** audio offset.
- Right-click still opens the existing palette/style/zoom menu.
- Inline **RX** and **TX** GtkSpinButton inputs provide numeric 0–8000 Hz offset tuning, with editable values and +/- arrows; no separate offset dialog. The **Modems…** button opens the shared Modem Manager (local decoder slots and server-side active modem selection).
- Zoomed waterfall click coordinates map to the visible frequency range,
  rather than the whole unzoomed 0–8000 Hz span.
- **Drag horizontally** across the zoomed AF spectrum/waterfall to pan the
  visible range, clamped to 0–8000 Hz. Panning shifts the waterfall, trace,
  frequency scale and RX/TX offset markers together. A short click still
  selects the RX offset (Shift+click: TX), rather than initiating a pan.
- Selecting another zoom factor recenters the AF viewport at 2 kHz.
  At 1× the full 0–8000 Hz range is already visible and cannot pan.

Offsets are currently stored in the client settings database as
`modem.af.rx-offset-hz` and `modem.af.tx-offset-hz`.
**These are local UI presets only**, not yet acknowledged server-modem
settings. They do not retune the radio or enable RF transmission.
When modem discovery/control is implemented, the active modem resource
must own authoritative RX/TX offsets and mode-dependent ranges, and
the GTK panel must reflect acknowledged values. No modem engine is
embedded in the GTK client.

## AF waterfall bandwidth and zoom

AF analysis stays on the 16 kHz PCM bus (0–8 kHz FFT bins), but the AF
waterfall viewport now uses the **selected source's native sample-rate
Nyquist**. Local SDR bridges publish the rate received in their PCM IPC;
server-hosted SDRs publish that upstream rate as `media.source-rate` on
the existing RX audio channel, so the client can distinguish resampled
16 kHz playback from a 12 kHz Kiwi source (roughly 0–6 kHz signal).
The `mu08` codec has a known 8 kHz source ceiling (0–4 kHz), when
there is no stronger upstream rate announcement.

The source picker changes the available limit. By default the AF waterfall
shows the lower half of that limit: approximately 0–3 kHz for a 12 kHz
Kiwi stream and 0–4 kHz for 16 kHz speaker audio. The right-click 1×
zoom restores the full native/available band; 4×/8× zoom and horizontal
pan allow closer inspection of either end. The right-click zoom menu
lists each level's actual visible span. The trace, waterfall bins,
frequency ticks, click-to-offset mapping and drag-pan bounds all use
the same source-relative viewport. **Mixed/left/right/stereo heard**
output uses the 16 kHz analyzer's full 0–8 kHz range, because it may
contain several sources. Older servers or unknown source formats without
rate metadata fall back to the analyzer's 0–8 kHz ceiling; this is a
fallback, not a claim that the source necessarily has that bandwidth.
Rate changes are picked up by periodic AF snapshots, without restarting
an audio stream or changing decoding or DSP.
