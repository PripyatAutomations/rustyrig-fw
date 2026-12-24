# Audio processor groundwork

## Audio health and virtualized scheduling

Client audio diagnostics collect ten-second windows, publish a concise INFO
summary every five minutes, and keep the per-minute breakdown at DEBUG.
The summary includes RX/HQ worker timing, mixer and playback counters,
secondary speaker readiness, plus Linux CPU-steal time when the guest kernel
exposes it in `/proc/stat`.

CPU steal is the time the hypervisor did not schedule the guest's vCPUs.
A sustained nonzero value, especially alongside late audio blocks or
underruns, points toward host contention or VM scheduling rather than
necessarily a slow RustyRig DSP path. It is a correlation signal, not a
standalone fault threshold. A reported zero means the guest kernel recorded
no steal, not proof that every form of host contention is absent. On systems
without the Linux metric, the report shows `n/a` rather than treating
missing telemetry as zero.

## Auto-notch / CW Filter (client Routing)

The **Logic / Inverter (NOT)** block has one Boolean input and output.
A valid HIGH (10 V) becomes LOW (0 V), and a valid LOW (0 V) becomes HIGH
(10 V). Missing or stale input remains invalid and fails closed to 0 V; the
inverter does not grant PTT authorization or bypass transmitter interlocks.

The native mono **Auto-notch / CW Filter** is available from **Routing →
Add → Audio → Processors** (or via the TUI routing editor). It consumes
16 kHz mono PCM and exposes an audio **IN**, audio **OUT**, and numeric
**REDUCTION_DB** input (0–60 dB) and boolean **NOTCH ACTIVE** output.
The stored **Tone suppression** property defaults to 30 dB and is used
until a numeric control source is connected. The NOTCH ACTIVE output is
1 only while the DSP is actively suppressing a tracked carrier; it returns
to 0 when filtering disengages or the input stream stops. The faceplate
shows a red LED when active plus the detected center frequency and nominal
-3 dB notch width (approximately center/Q with Q=45).
Set 0 dB for exact bypass. Output starts unwired/muted like other utility
processors: connect both audio pins and route its output explicitly.

The filter analyzes 20 ms PCM windows across approximately 350–1700 Hz.
A four-slot IIR bank suppresses **up to four simultaneous narrowband tones**,
while preserving the rest of the SSB audio. Its **Properties…** inspector
contains independent settings for keyed CW and continuous nuisance carriers:

| Setting | Default | Range |
| --- | ---: | ---: |
| Suppress CW | Enabled | On/off |
| Suppress steady carriers | Enabled | On/off |
| CW detection window | 60 ms | 40–2000 ms |
| Carrier detection window | 400 ms | 100–10000 ms |
| CW decay / hold | 8000 ms | 100–30000 ms |
| Carrier decay / hold | 45000 ms | 1000–120000 ms |
| Maximum CW notches | 2 | 0–4 |
| Maximum carrier notches | 2 | 0–4 |
| Tone suppression | 30 dB | 0–60 dB |

**CW** requires repeated same-frequency keyed bursts separated by an off
interval; its detection window is the minimum duration of the confirming
burst. **Steady carrier** detection requires uninterrupted same-frequency
spectral evidence for its own detection window. Decay/hold is the time a
recognized notch remains active following the last qualifying signal;
fresh evidence resets its timer. Multiple notches share the overall
four-filter ceiling; category-specific maxima are additional caps, not
allocations of guaranteed physical slots.

Tracks preserve candidate frequencies in memory for up to 120 seconds.
A returning recognized tone can reacquire after just two matching 20 ms
windows rather than completing its original detection period. History
is runtime-only; control settings persist in `client.db`. With a full
bank, an active notch is not evicted to learn an unrelated tone.
The red LED and `NOTCH ACTIVE` pin indicate when any notch is engaged.
The displayed center is the strongest active notch; `notch_count`
reports how many filters are currently engaged. The notch width is
approximately center/Q, Q=45.

Scripts can create a block with
`routing.utility.create("autonotch", 1, 16000)`, then manipulate its
properties through the same validated core controls (no GTK-specific code):

```javascript
routing.utility.set("proc.utility.1", "notch_max_cw", 2);
routing.utility.set("proc.utility.1", "notch_max_carriers", 2);
routing.utility.set("proc.utility.1", "notch_cw_detect_ms", 60);
routing.utility.set("proc.utility.1", "notch_carrier_detect_ms", 400);
routing.utility.set("proc.utility.1", "notch_cw_tail_ms", 8000);
routing.utility.set("proc.utility.1", "notch_carrier_tail_ms", 45000);
routing.utility.set("proc.utility.1", "notch_cw_enabled", true);
routing.utility.set("proc.utility.1", "notch_carrier_enabled", true);
```

Read these fields, `notch_count`, and legacy `notch_hz` using
`routing.utility.state("proc.utility.1")`. The `routing.utility.export()`
snapshot includes the control settings. The original `notch_hold_ms`
setter remains an alias for the CW decay setting. Set 0 dB to bypass.

The DSP tests are in `rrclient/tests/test_audio_processors.sh` and
cover center-bin tones, off-bin tones, 0 dB bypass, and mixed audio.
The **Highlight selected wires** preference defaults to enabled on first
use in both Routing and SrvRouting. A saved explicit disable is respected.

This processor is currently hosted by **rrclient Routing**, not by
the server-side SrvRouting worker graph. Server-side DSP parity requires
a separate executor integration, not merely displaying another block.

## Legacy fwdsp pipelines

`fwdsp -T` selects a generic framed PCM pipeline, separate from codec encoder
and decoder modes. `-P <name>` selects the configured pipeline
(`pipeline:proc.<name>`); with an inline `-p` pipeline, `-P` is optional. Named
source, sink, and recoder pipelines use `pipeline:src.<name>`,
`pipeline:sink.<name>`, and `pipeline:recode.<name>`, respectively.
The pipeline may be bidirectional for effects, source-only to capture host audio,
or sink-only to play framed PCM to a host audio device. The optional `-M`
argument lets the manager require the matching endpoint shape and fail quickly
if a configured pipeline does not provide it.

The manager exposes `fwdsp_processor_start()` for bidirectional `proc.*` effects,
`fwdsp_audio_capture_start()` for a `src.*` endpoint, and
`fwdsp_audio_playback_start()` for a `sink.*` endpoint. Output is delivered through a
callback on the manager/event-loop thread, so callbacks must return promptly.
The server's `src.rig0` and `sink.rig0` pipelines use PulseAudio (including
PipeWire's PulseAudio compatibility layer) by default and can be overridden in
the normal `[pipelines]` config section. Set `device=` in the pipelines when
the rig audio interface is not the host default. Each `[rig:<alias>]` section
can select separate `audio.source=src.<name>` and `audio.sink=sink.<name>`
endpoints. Set either to `none` to disable that direction completely, even
when a built-in default pipeline exists. No fwdsp subprocess starts for
a disabled endpoint; the other direction remains independently available.

For a host with PipeWire's PulseAudio compatibility layer or PulseAudio,
run `sh tools/ensure-dummy-audio.sh` as the audio session user to create a
`rustyrig_test` null sink and `rustyrig_test.monitor` recording source
if absent. This is idempotent for a running PulseAudio-compatible service;
the device may need recreation when that service restarts. Example capture:
`pulsesrc device=rustyrig_test.monitor`; example playback:
`pulsesink device=rustyrig_test`. A null monitor emits silence until
something plays into the sink. The server needs access to the same
PulseAudio-compatible session as the script; system services do not
automatically see a desktop user's audio server. Normal codec IDs always use
the `src.rig0` host/radio input. With `audio.test-mode=true`, the server also
advertises RX-only tone (`*T`) and pink-noise (`*P`) codec variants, whose
fwdsp pipelines generate their own source. Set it to `false` to hide those
test variants. A radio TX channel always uses a negotiated network codec, but its PCM
comes from the client's independent `tx.mix` bus. The microphone and
local modem TX outputs are independently patchable sources; no source
writes directly to a network encoder. The permanent
`tx.mix → tx.transport` graph link mixes 16 kHz PCM, hands 20 ms mono
blocks across a bounded queue to the core-context fwdsp encoder, and
sends its encoded frames using the selected radio TX media channel.
PTT is an independent red control route to the radio; audio arriving
at the mixer does not automatically key the transmitter. New client
sources can use `audio_tx_source_register/route/push` to join that bus,
using the engine's registered sample-format conversion. The `src.pink` and `src.tone660` endpoints remain available for
explicit processor tests.
The selected rig RX source is framed into each active VFO RX encoder. Incoming
talker packets are sent to other subscribers on that VFO, excluding the origin,
decoded to canonical PCM, and written to `sink.rig0`. The decoder's optional
`hub-sink` branch is enabled for server codec processes by `[fwdsp] pcm-hub=true`;
it emits a distinct framed PCM tap to the manager. `proc.*` remains reserved
for effects/transforms, while `recode.*` is reserved for codec recoders.

Every IPC side carries mono S16LE PCM at 16 kHz in the existing `fwdsp` frame
format: a four-byte big-endian byte count, followed by sample bytes. Input and
output GStreamer endpoints use `appsrc name=processor-src` and
`appsink name=processor-sink`, respectively. The fwdsp child validates the
caps and rejects non-PCM output.

This is the first server-side PCM hub path. The audio endpoints can now connect
the host sound interface to the hub; selectable test sources remain available.
Per-rig/per-VFO effect chains and hardware backend integration remain follow-up
work. The shared media channel codec negotiation remains in force, so each VFO
currently has one active encoder format for its listeners.

## Consolidated client LV2 chains (experimental)

In the GTK Routing canvas, connect a decoded 16 kHz source to an LV2
effect input, connect its corresponding outputs to the next compatible effect,
and route the last
output to the RX mixer. The upstream effects must have their independent mixer
outputs disconnected (mute route `M`). A linear, unbranched series of two or
more mono or stereo effects with matching channel layouts is compiled into
**one** fwdsp process:

```text
appsrc (16 kHz, mono or stereo) -> queue -> audioconvert -> audioresample
  -> LV2 effect_1 -> audioconvert -> audioresample
  -> LV2 effect_2 -> audioconvert -> audioresample -> appsink
```

The chain's root retains its original worker name (`proc.lv2.N`). Each LV2
instance uses a stable slot-qualified element name, `effect_N`, but the
settings database and UI continue to use the original per-slot control address
(`proc.lv2.N`, element `effect`). Client core remaps parameter writes and
restores stored values on chain rebuild. Audio enters once and is delivered
once, at the final effect's output; intermediate stages no longer round-trip
through client IPC. Rewiring/splitting a chain rebuilds the affected routing
topology and can cause a brief audio interruption.

Mixed mono/stereo topologies, reversed stereo channel mappings, branching
output paths, independently audible intermediate outputs, and unsupported
formats continue using independent workers. A failed consolidated-worker launch falls back to those workers rather
than eliminating the signal path. No change is made to RF, PTT or TX routing.

**Verification before general release:** test two- and three-effect mono and stereo chains,
adjust both effects' live and saved controls, detach/reconnect a stage, restart
rrclient, deliberately fail a plugin, and verify that the process count equals
the number of active chains plus independent effects. Also verify that mixed-format
and split-output graphs stay on the independent-worker path.

## Audio Routing graph and per-pin gains

Audio Routing now opens as a **full-size main-content tool page**, rather
than a floating window. The top toolbar's Audio Routing button toggles
that page and returns specifically to the Status tab. Its page is hidden
from the main tab strip, as with the Admin and Config tools. The internal
**Routing** and **Pipelines** tabs remain available. The floating title
bar, close/minimize/resize buttons, and floating-panel zoom controls are
not used here; use the existing mouse wheel, touchpad or keyboard zoom
commands and canvas panning instead.


Source output sockets are filled circles; input sockets are hollow,
heavy outlined rings. Connections terminate in arrows pointing into
their receiving sockets. A dragged connection follows the pointer until
near a compatible input, where the preview snaps to its center. Dropping
there connects it. Right/left ear gains are independent of source PCM
channel count: a 16 kHz mono rig can send the same signal to either or
both speaker ears, and therefore has two labeled **mixer-destination**
ports and trims even though it has only one underlying source channel.

For canvas navigation, **mouse wheel zooms under the pointer**, smooth
touchpad scrolls pan, **Shift+wheel** pans horizontally, and
**middle-button drag** or **Alt+left drag** pans freely. These operations
affect only the view and never modify live audio routing.

To share one stereo hardware sound card between two rigs with separate
left/right physical inputs and outputs, see
[two rigs on one stereo audio interface](audio-stereo-rig-channels.md)
and the [reference pipeline config](../config/examples/stereo-two-rigs.cfg).


Routing blocks can be dragged by their body or title without touching their
audio connections. Positions are stored in the rrclient settings database,
keyed by a SHA-256 of each stable audio node ID; restarting the client or
disconnecting a receiver does not lose manually placed coordinates.
Port dragging and L/R trim sliders retain their own gestures. **Auto Layout**
clears manually saved positions and arranges sources, the 16 kHz radio bus,
the resampling bridge, HQ bus and sink in centered left-to-right columns.
Isolated microphone capture occupies a separate lane. Audio route presets
remain independent of the visual layout.


The GTK **Audio Routing** panel uses a distinct network/graph toolbar icon,
leaving the speaker/volume icon to the Volume widget. Its L/R trims live
inside each block next to the corresponding audio port, not on the wires.
The source output trim uses the existing per-source input gain at the PCM
mixer. The mixer's L/R output trims and the playback sink's L/R input trims
have separate gain stages in the client PCM engine (all -60 to +12 dB,
0 dB unity). Each stage persists its values in the client database and
updates through the existing GTK-to-core audio-control event path. Recording
and analysis taps remain before listening trims. The sink block is presented
as a GStreamer pipeline container; clicking it opens the existing isolated
pipeline inspector.

The embedded pipeline editor uses the shared graph renderer and the
GTK pipeline model. Its GStreamer plugin registry runs in rrclient's GTK
process for editing only; fwdsp remains the pipeline execution boundary.
Live runtime topology inspection and safe hot-editing require a versioned
fwdsp snapshot and validated worker control transactions. Never confuse
configured launch strings with the currently executing DSP pipeline.

## Opt-in generated client sound-device pipelines

Existing `pipeline:src.client.dsp0` and `pipeline:sink.client.mix` configuration
values remain the **default** and continue to be supported. To test the
shared recipe compiler instead, set `audio.pipeline-mode=generated` in
rrclient's configuration. Set `audio.capture-device` and
`audio.playback-device` to PipeWire-Pulse/PulseAudio device names, or leave
both as `default`. The existing `audio.capture-rate` and
`audio.playback-rate` settings still control the requested hardware rates.

The recipe compiler produces the same canonical fwdsp capture/playback
endpoints and runs through the existing subprocess manager; the client
never loads or processes GStreamer audio directly. Invalid recipes fall back
to the configured launch string. This is an initial, opt-in endpoint generator,
**not** a distributed graph compiler or live LV2 effect host yet. The
configured pipeline path remains an indefinitely supported advanced option.

## Server PulseAudio / PipeWire device discovery

Authenticated server admins and owners can request the server machine's
capture and playback device inventory over RRProtocol:

```text
/admin audio-devices
```

The same list appears in GTK **Admin → Audio Devices** for the selected
server, with a Refresh action and a selectable stable Pulse device ID.
**Copy selected device ID** copies the device name for a configured rig
capture/source or playback/sink pipeline. Rows contain direction,
stable name, description, and current device state. The result is sent as
structured `talk.cmd=admin`, `talk.target=audio-devices`, with
`begin`, `row`, and `end` actions; non-admin users are rejected using
the same local/remote privilege rules as other administration requests.
Remote forwarding still requires the site's `remote-admin` grant.

The server queries the Pulse compatibility socket using `libpulse`;
PipeWire-Pulse is supported. It does not spawn a sound server.
If rrserver runs under a separate system account without a reachable
Pulse socket, the response explicitly reports that device discovery is
unavailable. The operation is **read-only**; merely choosing/copying a
device does not rewrite live rig source/sink pipelines, restart fwdsp,
or authorize PTT. Live server-side device assignment needs a separate
verified pipeline-apply operation.

## Guided client devices and compact controls

Config → **Audio Devices** lets you select multiple stable PulseAudio/PipeWire
capture and playback endpoints and their hardware rates. **Apply selections**
now sends a core-domain request that stops/restarts local fwdsp device workers,
re-registers secondary capture/speaker blocks and saved mixer routes, and
publishes a fresh Routing graph **without restarting rrclient**. Extra
speakers open on demand when a mixer is connected. Local RX/remote media
codecs are left running; Apply never keys the transmitter or grants TX.
While PTT or modem TX is active, Apply refuses to replace any devices.

**Apply selections automatically saves to client.db** after the core
confirms reconfiguration. Save Config is still available for other settings
and as a retry if persistence fails. The HQ mixer's internal PCM clock stays
at 48 kHz, while generated fwdsp sink recipes resample to the requested
44.1/48 kHz **hardware** rate. Consequently changing the playback sample
rate also takes effect on Apply without restarting or rebuilding the
radio/SDR/effect mix graph. The default
**Configured pipelines** mode continues using the existing
`pipeline:src.client.dsp0` and `pipeline:sink.client.mix` launch strings
unless the Audio Devices editor explicitly chooses Generated mode.


### Resizable paper notes

**Routing → Add → Misc → Note** creates a pinless annotation, independently
sized and positioned. GTK draws a warm paper face with a tiny folded corner,
soft shadow and bottom-right resize grip; double-click opens a multiline
note editor with paper color and numerical width/height. Ctrl-dragging the
corner snaps dimensions to 20px increments. The annotation is original
Cairo/Pango vector artwork, not a reproduction of a branded note design.

Notes persist in the control graph's existing `audio.graph.control.v2`
record and move/export with the patchbay. Default size is 220×160px;
permitted range is 120–1200px wide and 90–900px tall. Multiline text
is validated UTF-8 (up to 1023 bytes), and older notes without dimensions
recover the default size. The TUI editor accepts `kind=note`,
`name` for text, `level` for width, `wave` for height. Notes have
no signal pins and never participate in control wiring.

### Utility blocks in Routing (client GTK and TUI)

The patchbay now has a core-owned utility processor host in
`rrclient/audio.blocks.c` (maximum 16 persistent instances). Both GTK and TUI
submit value-copy `RR_AUDIO_UTILITY_EVENT` requests to the core; neither UI
owns DSP buffers. Blocks use stable `proc.utility.N` IDs, stored input A/B,
numeric-control bindings, mute/routing, and properties in `client.db`.
Their outputs are independent **16 kHz mono** RX PCM sources and are created
**muted**. Connections can chain utility blocks; graph edges are validated
against cycles, and the host bounds recursive PCM dispatch.

In GTK, use **Routing → Add → Audio** for:

- **Noise Gate**: audio IN, optional normalized CTRL, audio OUT; fixed RMS
  threshold, hang, shared gain envelope; optional comfort noise
- **Squelch / Comfort Noise**: audio IN, CTRL (e.g. speech confidence),
  audio OUT; confidence threshold/hysteresis, optional CNG with adaptive
  level tracking
- **Comfort Noise**: inline mono audio IN/OUT. Input-level detection passes
  active audio and fades in shaped noise during silence. The numeric CTRL
  pin sets the noise level using a normalized 0..1 mapping (-100 to -18 dBFS);
  without CTRL the saved `level` property defaults to -48 dBFS. This is
  distinct from the standalone CNG source. The DSP primitive already uses
  a single noise sample per stereo frame, but the utility transport remains
  16 kHz mono until the stereo routing path is implemented.
- **Speech Detector**: audio IN/OUT (dry monitor), a numeric threshold
  input pin and a thresholded speech-detected output on the same block.
  Threshold defaults to **Probably Speech** (0.50 of the detector's
  uncalibrated heuristic scale) and can be driven by another numeric control
  or changed in the editor. The block displays one of five states:
  Not Speech, Maybe Speech, Probably Speech, Speech, Definitely Speech.
  The routed speech output is 0/1 (below/at-or-above threshold).
  The **COS** pin is a separate boolean output backed by the shared
  logic graph. It can feed AND/OR/etc. independently of the dry audio
  path and is forced low on detector removal, shutdown or stale PCM.
  Both GTK and TUI provide five named threshold selections. GTK's
  patchable **Speech threshold dropdown** is a reusable numeric
  control; TUI's `speech-select` block creates a `control.NAME`
  numeric source with the same five selections. Connect either
  numeric source to the Speech Detector THRESHOLD pin; no autoload
  RustyScript is required.
  Legacy `control.speech.N` bindings retain the raw 0..1 heuristic score
  for compatibility but do not create standalone graph nodes.
  The detector is **not** a calibrated probability estimator or neural VAD. It defaults to a muted audio output, so tapping
  an SDR does not create a second listening path; patch its OUT explicitly
  only when audio pass-through is wanted. Its status is polled more frequently
  while the routing page is visible
- **Limiter / Clipper**: audio IN/OUT; peak ceiling and limiter/hard/soft
  clipper selection. No lookahead, intersample true-peak or oversampling
- **Comfort Noise**: independent noise source with optional numeric ENABLE
  and audio OUT
- **Switch, A/B, Audio**: audio A/B, numeric SELECT, audio OUT; 0.4/0.6 hysteresis,
  short fade. The secondary side is a bounded latest-frame cache, not
  sample-synchronized mixing; stale B PCM expires after 120ms
- **PulseAudio / PipeWire Device**: opens the existing native PulseAudio
  selection panel; applying adds sources/sinks via the established
  GStreamer/fwdsp device path, with stable IDs and no implicit microphone
  or TX grant
- **Soundboard**, already available separately

Double-click a utility block to configure it; right-click for Configure
or Remove. In the TUI Routing editor, Add a block with `kind` equal to
`noise`, `squelch`, `speech`, `limiter`, `comfort`, or `switch`.
`source` is input A, `name` is input B for `switch`,
`option` is a `control.*` numeric source, `value` is threshold/level,
and `wave=1` enables comfort noise on the gate. The routing TUI has
matching audio/control pin semantics and supports connection removal.

**Important operating constraints:** processor inputs currently accept
**16 kHz mono S16LE** only; 44.1/48 kHz and stereo DSP input conversion is
not yet part of this host. The generated output can be resampled further
by an independently clocked speaker mixer. The original, unprocessed
source does **not** get disconnected automatically: to hear only processed
audio, route/mute the dry input accordingly and route `proc.utility.N`
to `rx.mix`. No utility can implicitly transmit or key PTT.

```text
[decoded receiver] --AUDIO--> [Speech Gate] --score control.speech.N---+
      |                                                              |
      +----AUDIO----> [Squelch + optional adaptive CNG] <----CTRL-----+
                             |
                        processed PCM
                             |
                           rx.mix
```

Squelch and noise gate share the **same** gain envelope, 10ms detector
smoothing, attack/release, hysteresis, and hang-time implementation.
When inline CNG is enabled, the signal and shaped noise crossfade
per PCM frame. CNG tracks open-gate PCM RMS over approximately 1.2s
and targets **15dB below previous audio**, adjustable from 3 to 36dB.
The tracked level freezes during silence; the static starting level is
-48dBFS. Its adaptive ceiling is independently capped at -18dBFS by
default. Neither CNG nor any of the other utility blocks asserts PTT.

Run the independent DSP and graph tests after rebuilding:

```sh
sh rrclient/tests/test_audio_processors.sh
sh rrclient/tests/test_audio_graph.sh
```

**Validation status:** utility-host/GTK/TUI integration has been committed
but not compiled or exercised with a live receiver in the development
environment. In particular the A/B secondary source cache is not
phase/time-aligned; that is an explicit limitation, not a transparent
multichannel routing engine.

### Soundboard blocks in Routing

Choose **Routing → Add → Audio → Soundboard…** to create a persistent
`soundboard.N` source. Each board is a **16 kHz, mono S16LE audio source**,
initially unconnected, with three distinct typed pins:

- **MONO OUT** (cyan): drag to `rx.mix` for the local speakers,
  `tx.mix` for an explicitly authorized TX path, a compatible LV2
  processor, or a secondary speaker mixer. Dragging to the HQ listening
  bus uses the existing 16 kHz-to-HQ resampling bridge. Playing a pad
  never keys PTT; the TX path still enforces its usual key-down interlocks.
- **SELECT** (green number): drag from a `control.*` numeric source to
  choose a 1-based pad index; values outside the board's current
  dimensions are ignored. Double-click the connection to unbind it.
- **TRIGGER** (red boolean): drag from the board's trigger socket to
  a logic gate's output. The pad plays **once on the rising edge**.
  Double-click the trigger input to disconnect. This logic binding
  currently executes from the GTK routing view; a headless TUI
  trigger executor is not yet provided.

**Add → Audio → Sources → Soundboard** and double-clicking a
soundboard block now open the native, compact GTK pad panel regardless of
whether RustyScript is enabled. The bundled RustyScript soundboard remains
an optional example and no longer auto-creates a second panel. Newly opened
boards begin with a 4×4 grid of small numeric-only pads, with no library
table in the main view; the pad grid expands to occupy the available window
area, while the floating-panel zoom and saved manual resize remain intact.
The Settings gear contains grid dimensions, output route, and a
**Simultaneous voices** control (default 16, range 1–32). Right-click
a pad for the cached, searchable audio library and to import multiple
files with GTK's system chooser. Each pad stores one assigned file.
**Each click adds an independent voice**, so different pads can overlap,
a music bed can continue under sound effects, and clicking the same pad
again layers another copy without interrupting the first. Every board
sums its active voices into its existing L/R PCM outputs, with bounded
soft limiting to avoid signed-16-bit wrap. Once the limit is reached,
triggering a new sound gently replaces the oldest active voice. Up to
eight soundboards remain independently playable. **Stop** in the pad
panel always stops every active clip on every soundboard; releasing a
held pad only releases that pad's voices.

Pad paths, dimensions, output route and numeric/boolean bindings persist
in `client.db`. Up to eight soundboards are supported. Assigned clips
are **predecoded asynchronously** (at most two concurrent GStreamer
decode workers), both when files are assigned and when boards are restored
on restart. Each pad retains an immutable, file-backed mapped 16 kHz S16LE
mono/stereo PCM clip. Normal pad playback uses the already-running
soundboard mixer sources and a lightweight 20 ms core clock: **it does
not launch a new decoder per click**. A ten-millisecond attack/release
fade reduces start/stop discontinuities. Stopping a pad leaves its
prepared clip ready for another press; replacing/clearing a file or deleting
a board releases the previous cache. Pads outside the currently visible
grid are prepared too.

If playback is requested before background preparation completes, the
previous streaming decoder remains a compatibility fallback. Prepared
voices keep playing when an uncached fallback starts; the fallback is
mixed into the same output and clock, but only **one uncached streaming
fallback per board** is supported at a time. Cache storage
is bounded to 256 MiB per file and 512 MiB total; excessive/undecodable
clips continue using the fallback and emit a `soundboard` log warning.
The compatibility reader uses bounded backpressure rather than dropping
PCM chunks when the core is momentarily busy, retaining the final fade.
Preparation creates an unlinked temporary PCM mapping, not a permanent
copy of the user's audio in `client.db`. There is no `/dev/snd` direct
access, shell expansion, or implicit PTT. GStreamer decodebin plugins
provide WAV, Ogg/Vorbis and MP3 support.

Run `bash rrclient/tests/test_soundboard_mix.sh` for GTK-free tests of
simultaneous voices, retriggering, pad-local stop, oldest-voice replacement,
stereo, and soft limiting. Run `python3 rrclient/tests/soundboard_decode.py`
to smoke-test the GStreamer decode path without starting a radio or keying PTT.
A full GTK/client build and a live soundboard listening test are still
needed to verify startup and end-of-file latency on target hardware.

### Standalone LV2 blocks in Routing

Routing → **Add Effect…** enumerates installed GStreamer LV2 factories and
creates a **real PCM processor block** (up to eight local instances). Leave
the source **Unconnected**, then drag a decoded 16 kHz mono RX source's PCM
output socket to the new effect's **left audio input**, or select the source
during creation. The effect's **right audio output** returns its processed
PCM to the existing RX mixer, following the source's L/R/mute setting.
The dry signal is replaced when the effect is accepting PCM, not mixed with
the processed signal. An overloaded or failed effect bypasses to dry audio,
rather than stalling playback.

Each standalone block is its own `proc.lv2.N` **fwdsp subprocess**, with
one bounded PCM input queue and a dedicated background writer; neither GTK
nor the audio callback runs plugin DSP. The pipeline between its fixed S16LE
16 kHz mono appsrc/appsink endpoints is assembled programmatically; no
existing `pipeline:...` config entry is changed. The blue parameter
sockets at the top/bottom of the **same Routing block** bind normal
compact controls using the existing asynchronous effect-property command.
Drag another compatible RX source to rebind the input without restarting
the worker or losing its parameter settings. Right-click the effect block
and choose **Remove LV2 Effect…** to stop its subprocess and clear the saved
definition.

Effect factory, source, stable worker slot and parameters are stored in
`client.db`; source identities are reconciled by server/resource UUID
across reconnects. The current insert-point contract is **16 kHz mono RX
only**, with one effect per input stream, and output into the RX mixer.
Arbitrary chains, high-rate/stereo blocks, server/mesh execution, general
output rewiring and graph-wide placement are future work. Existing
**configured** GStreamer pipelines remain fully supported and unchanged.

Routing → **Add Control…** creates a compact dockable panel that may
start unbound. It can be wired by dragging its blue socket onto an existing
gain pin. The **Add Effect…** chooser lists GStreamer-discovered LV2 plugins;
selecting an LV2 block in the Pipelines editor and clicking
**LV2 Controls…** lists its plugin-owned numeric, boolean and enum control
properties with names, types and ranges. When such an effect is part of
a **configured local client capture or playback pipeline**, Routing additionally
shows a small LV2 parameter block. Each writable numeric/boolean port has a
**blue circle** that accepts a blue control wire. The control widget can also
select a parameter directly in **Add Control…**.

The floating controls can be bound to an existing input/output gain pin or
to a named local LV2 effect parameter. Choose a short label and horizontal
slider, vertical slider or rotary knob. The blue connection is **control data**,
not audio or a PCM pad. UI changes are routed asynchronously through rrclient's
core to its isolated `fwdsp` worker, where GObject type/range checks protect
the effect. Double-click resets gains to 0 dB and LV2 controls to their
configured defaults. **Show Controls?** hides the entire control overlay
without modifying connections or floating panels. Blue LV2 parameter sockets
are placed along the **bottom** of each effect block first, then along its
**top** when more ports are present; short labels sit adjacent to each socket
and the audio-pad sides stay clear.

Floating control widgets use a minimal, headerless panel sized to their label
and slider/knob. Drag the label to move one, or right-click the label, slider
or knob to access **Move**, **Hide**, and **Delete**. Hiding preserves the
binding, position and graph control; the Routing toolbar's
**Hidden Controls…** menu restores individually hidden widgets. Deleting
removes the control from the saved UUID index and the graph, without changing
the audio pipeline or the target parameter.

The control's UUID, effect element/property binding, explicit min/max/step/unit
overrides, last value and Routing position persist in `client.db`; normal
floating-panel geometry, docking, roll-up and minimization remain managed by
the existing panel manager. On capture/playback endpoint restart the client
replays saved values to the new worker.

**Selector controls:** Add Control offers two distinct dropdowns. **Numeric
dropdown** emits the numeric index required by SWITCH and integer parameters;
optional comma-separated names are presentation labels only. **Enum string
dropdown** emits the selected literal string and persists it separately as
`selected-string`, with options entered in Properties (e.g.
`USB, LSB, AM, FM`). A string-bound local effect uses a separate typed
`fwdsp` control operation and only writable GObject string properties are
accepted. These controls retain stable UUIDs for future scripting. The
audio SWITCH processor and its control pin remain separate work.

**Limitations:** LV2 support now includes standalone Routing blocks as well
as effects embedded in existing local capture/playback pipelines. Installed
GStreamer LV2 bundles must be available to the client for metadata discovery
and to `fwdsp` for execution. Effect elements keep stable `name=` identities,
including `effect` within standalone subprocesses. Changes to old static
pipeline definitions still require saving and restarting their worker/client.
Server/mesh DSP targets, live LV2 readback, arbitrary
effect chaining and higher-rate standalone effects require later work.

Rebuild **both** `fwdsp` and `libfwdspmgr` so each understands the new
parameter command. The original fixed-size control packet remains ABI
compatible with existing volume/recording commands. Run
`bash fwdsp/tests/test_effect_control.sh` to verify that a named parameter
changes processed PCM in a live worker; verify an installed LV2 effect
separately in Routing.

## Client sound-device rate selection

The stock rrclient microphone and stereo playback GStreamer pipelines request
48 kHz in `auto` mode, or the separately configured 44.1/48 kHz device rate.
This rate is at the physical PulseAudio/PipeWire boundary; the current framed
PCM hub stays at 16 kHz S16LE. The Audio Routing window shows the requested
rate and the separate TX microphone endpoint, without suggesting the capture
endpoint is an RX mixer input. Custom pipelines remain manually configurable.

See [audio sample-rate domains](audio-rate-domains.md) and the
[editable diagram](audio-rate-domains.svg) for implemented signal paths and
the future per-rate bus / automatic GStreamer pipeline design.

## Embedded Audio Routing / Pipelines workspace

The GTK Audio Routing floating workspace contains **Routing** and
**Pipelines** tabs. Routing provides the per-ear graph, gain controls and
presets; Pipelines embeds the existing GStreamer graph editor directly into
rrclient's GTK module (rather than launching another GUI process). The
editor's GStreamer element model, property controls, serialized pipeline
validation, and application through the Config layer are preserved.

Double-click a pipeline-backed Routing block to focus its configured
GStreamer definition. Double-click a GStreamer element in a mapped pipeline
to return to its owning Routing block. Unmapped elements do not create
fictitious audio routes.

The in-client editor is separate from the external **fwdsp worker process**
which still executes audio pipelines. Config changes do not silently hot
replace a live pipeline. Later work will add a versioned worker topology
snapshot and transactional live-edit control protocol. The eventual
automatic AF pipeline builder must follow the same separation of concerns.

The Routing view now exposes lock-protected source PCM metadata from the
**actual** running client mixer: source rate, S16LE/F32LE, mono/stereo,
whether the producer-side FIR is resampling into the mix clock, and
per-source buffered milliseconds (`Q`), overflow-dropped frames (`D`),
and starvation/rebuffer events (`U`). Hover a node for these details.
Device capture/playback rates are configuration *requests*, not actual
negotiated hardware caps; they are labeled as such. The live Routing graph
now includes the 16 kHz `rx.mix` bus, its real producer-side
`rx16.resample` converter, and the independent 44.1/48 kHz `hq.mix`
output bus. HQ-local sources enter `hq.mix` directly. Both mixer workers
report independent scheduling and buffering diagnostics. Legacy recording
and AF analysis remain tapped from the 16 kHz bus; full-HQ recording is a
separate follow-up.


## Native I/Q oscillator

Routing → Add → **Oscillator (I/Q)…** creates and edits eight persistent
local oscillator slots (`osc.1`…`osc.8`). Right-click any oscillator block
to configure/remove it. Each has an **I** output (sine phase) and a **Q**
output (cosine phase), driven by one continuous phase accumulator. Other
waveform shapes include square, triangle and sawtooth; these are currently
not band-limited, so sine is preferred for clean tones and FSK.

New oscillators start at 1200 Hz, -18 dBFS, **disconnected**. They never
connect to a speaker, sound card, rig, or PTT by default. In Routing, drag
I or Q output pins to a compatible input; the same links can be created
from RustyScript:

```c
routing.block.create("oscillator", 1, 136.5, -18, "sine")
routing.connect("osc.1.I", "tx.mix")           // CTCSS-style TX injection, never keys PTT
routing.connect("osc.1.Q", "proc.lv2.1.in.L")  // Feed an existing LV2 effect
routing.connect("osc.1.I", "modem1.rx")        // Feed an existing decoder
routing.block.set("osc.1", "frequency", 123.0)
routing.disconnect("osc.1.I", "tx.mix")
routing.block.remove("osc.1")
```

**Destination types:** `rx.mix` (16 kHz playback), `tx.mix` (16 kHz
TX bus, still subject to TX interlocks/PTT), `hq.mix` (configured 44.1 or
48 kHz playback), `proc.lv2.N.in.L`/`.R` (16 kHz DSP processor), and
`modemN.rx` (16 kHz local modem RX). A single pin can attach to **one
mixer bus at a time**, plus any explicitly configured LV2/modem inputs.
`routing.disconnect("osc.1.I","all")` removes every consumer of one pin.
Only existing and available processors/decoders accept connections.

### Numeric override inputs

Every oscillator exposes **three green number inputs** alongside its I/Q
PCM output pins: `FREQ` (Hz), `LEVEL` (dBFS), and `WAVE` (0 sine,
1 square, 2 triangle, 3 saw). These are control signals, **not audio**
or PTT/Boolean wires. Properties opens the same editable settings used
during creation, plus a source binding for each green input. The saved
frequency/level/waveform are *fallbacks*: a connected source with a valid
value overrides the associated property; disconnecting the wire immediately
restores the fallback without resetting oscillator phase.

Create a reusable persistent numeric source with **Routing → Add →
Numeric Control…** and drag its green VALUE pin to an oscillator input.
The core also supports transient script-controlled numeric sources:

```c
routing.block.create("oscillator", 1, 136.5, -18, "sine")
routing.control.set("control.ctcss", 123.0)
routing.connect("control.ctcss", "osc.1.frequency")
routing.control.set("control.ctcss", 136.5)
routing.disconnect("control.ctcss", "osc.1.frequency")
```

`routing.control.set` is intentionally transient (safe for modulation);
creating or changing a Numeric Control in the GUI persists its value
across restarts. An unbound numeric signal does not change an oscillator.
Out-of-range numeric input values are ignored in favor of the corresponding
saved default, and active 16 kHz consumers limit frequency to below 7200 Hz.
A control can fan out to several oscillator input pins; an input has only
one upstream source. Changes are currently applied at core control-event /
20 ms audio-block boundaries, **not sample-timed 4FSK symbols**.

The oscillator runs in a separate, non-running source bank independent of
the sound card, with native on-demand interleaved I/Q S16 output. The
producer dispatches 20 ms blocks **only when a destination is attached**.
It can generate 16 kHz and 44.1/48 kHz views of the same interval with one
phase advancement using
`rr_audio_engine_osc_render_dual(engine, slot, low, high, hq_rate)`;
the core feeds bounded TX/RX/HQ PCM queues, LV2 workers, and decoder input
without automatically transmitting. A high-frequency tone invalid at 16 kHz
(≥7200 Hz) cannot be connected to a 16 kHz sink. Source changes preserve
phase, and disconnection leaves the generator silent.

The current producer uses the **core's 20 ms scheduling timer**. The PCM
waveform itself has sample-accurate phase, but script-driven frequency
changes are not yet timestamped to a *sample offset* inside that block;
a high-speed 4FSK symbol encoder will need sample-timestamped control
events. Likewise, LV2 input is currently 16 kHz regardless of whether
the native oscillator could render 44.1/48 kHz. The future server-side
RF/DDS backend must use explicit hardware output types, authorization and
TX interlocks rather than pretending RF hardware is a client audio bus.


## Pulse card profiles and channel layouts

Config → Audio Devices now groups the selected physical Pulse/PipeWire
capture/playback endpoints with an adjacent card-profile dropdown, enabled
only when that endpoint is checked. The choices come from libpulse card
profiles, not a static list of stereo/5.1 layouts. Capture and playback
entries belonging to the same card keep their choice synchronized. The
profile key uses a hash of the stable Pulse card name rather than its
ephemeral index, and is saved with the client settings. On restart and
Apply selections, the core restores saved profiles before opening fwdsp
hardware workers; failed changes are logged and reported rather than
inventing a successful speaker layout.

**Current execution limit:** the existing PCM mixer and GStreamer playback
recipe still carry stereo S16LE. Selecting a 5.1 or 7.1 hardware profile
does not yet create independent, routable surround speaker pins. A
multichannel mixer, channel-map-aware pipelines and explicit pin-to-channel
cables are still required to route separate SDRs to FL/FR/RL/RR.

## Multiple client sound cards and persistent routing

Config → Audio Devices enumerates real PulseAudio/PipeWire-Pulse sources and sinks
using native libpulse names. Check one or more devices, then **Apply selections**.
The client updates fwdsp and the routing graph immediately and saves to
client.db; a restart is not needed for the device list. The shared client/server
device catalog has no fixed device-count limit; actual processes are started
only when their routes need PCM. A fresh installation (or an older
configuration with no explicit microphone selection) starts with **no microphone**
and the **PulseAudio default speaker**. The first explicitly selected microphone
and speaker retain the compatibility `src.client.dsp0` and `sink.client.dsp0`
endpoints and their default TX/RX paths. Choose **None** to open no device in
that direction;
the microphone list also offers **src.pink** and **src.tone** (600 Hz). No
physical microphone is opened for either synthetic source.

The first selected device in each direction is displayed as the primary
`src.client.dsp0` or `sink.client.dsp0` block **with its selected device
name**. These are two of the checked devices, not additional hidden devices.
Each *additional* selected device receives an independent fwdsp endpoint
with a stable `src.client.<hash>` or `sink.client.<hash>` routing ID, derived
from its device name rather than its position in a checklist. Additional
microphones are initially disconnected from TX; an explicitly patched TX
connection still obeys PTT and codec interlocks.

Selected extra device blocks appear in Routing even when inactive; selecting
a checkbox alone does **not** spawn fwdsp. Each secondary microphone's fwdsp
capture starts only when its TX patch is connected and stops when disconnected.
Each secondary speaker's fwdsp playback starts only when its user-created
mixer has at least one connected source, and stops after the last wire is
removed. Saved connections are restored across restarts, and temporarily
unplugged devices retain their identities and wiring.

Additional speakers start **unconnected**. In GTK Routing use **Add →
Mixer…** to open a compact output-rate chooser (16, 44.1, or 48 kHz).
The only eligible secondary speaker is selected automatically; if several
are available, choose one in the same dialog. The chosen rate persists
per speaker in client.db and clocks both the independent mixer and its
dedicated fwdsp playback worker. Each input is registered with its native PCM rate, channel count and sample
format where available. The mixer uses the existing producer-side bandlimited
FIR to convert each stream independently to its selected output clock, without
forcing HQ audio through the 16 kHz RX bus first. Mono is duplicated to L/R;
stereo preserves its separate channels. Legacy decoded rig streams remain
16 kHz mono. In the TUI Routing editor, add
a block of kind `mixer` with `sink.client.<hash>` in its Name field;
that legacy path uses the saved or default output clock. Connect source L/R pins to the mixer input
pins; disconnect wires or remove the mixer using its context menu or TUI
editor. Connections and mixer existence are persisted in `client.db` by
source and sound-card identity, so device order changes do not redirect
audio. A missing or unplugged card does not implicitly erase its saved
patches; explicit mixer removal does.

Config → **Compact DB** supports safe VACUUM without deleting records,
or opt-in expiration grouped under UI State, Audio and SDR. The **+ All**
and **− All** controls operate on every category; nothing is selected by
default. The Audio cleanup category can intentionally discard all saved
secondary-device mixer and route settings. Window positions are separately
auto-expired after five unused client sessions; unplugged device connections
are never considered stale solely because the card is absent.

### Routing Add menu and block removal

The GTK patchbay Add menu uses the same categories from the toolbar and
canvas context menu:

- **Audio → Sources**: PulseAudio/PipeWire, I/Q oscillator, comfort noise,
  soundboard; an **Existing Soundboards** submenu appears only when needed
- **Audio → Processors**: noise gate, squelch/CNG, speech detector,
  limiter/clipper
- **Audio**: LV2 effect
- **Audio → Routing**: A/B switch, mixer and virtual rig
- **Add (top level)**: modem
- **Controls**: configurable graph controls and numeric value
- **Logic → Gates / Constants** (including the dedicated **Inverter (NOT)**), **Indicators**, and **Misc → Note**

The common block menu ends with **Remove** for user-created oscillators,
soundboards, utility DSP blocks, numeric control sources, and independent
speaker mixers. LV2, modem, virtual rig, logic gates, notes, compact controls,
and graphical ON AIR/PTT indicators keep their dedicated Remove actions.
Physical devices, receiver streams, server-owned resources, and VAD-derived
`control.speech.N` outputs cannot be removed independently through the
generic block menu. Removing a block requests deletion through its existing
core owner rather than merely hiding the graphic.

### Embeddable soundboard controls and socket geometry

Soundboard controls now expose `gtk_soundboard_widget_new(slot)`, an ordinary
GTK widget that can be placed in any in-client panel or container. Routing's
**Open Soundboard** and **Add → Audio → Sources → Soundboard** launch the
native reusable control in a RustyRig floating/dockable panel rather than a
separate desktop window or the optional RustyScript example. Each board has a
user-chosen 1–8-column by 1–8-row layout (up to 64 pads); golden-angle color
progression gives different pad colors without external assets. Sizes and
sample paths persist per board; Shift-click selects Ogg/WAV/MP3 files and
clicking a pad updates the numeric **SELECT** and sends an independent
one-shot play request equivalent to **TRIGGER**. The one-shot does not
interfere with the state of a separately wired trigger gate. Audio decoding and PCM routing remain
core-owned and cannot bypass TX/PTT authorization.

Graph drawing, numeric-wire endpoints, and mouse hit testing use the same
`rr_gtk_graph_soundboard_ports()` geometry: two inbound sockets inset at
(10,75) and (10,96), with the mono audio output at (150,75) inside the
160×112 block. In particular, the displayed SELECT socket is no longer
positioned separately from its numeric connection endpoint.

The pad widget is a control surface, not a new DSP graph node: multiple GTK
surfaces can address the same core soundboard slot independently. Other UI
containers can reuse the exported GTK constructor without duplicating
playback or file-decoding logic.

The grid stretches uniformly with the panel. Each pad starts with a
deterministic distinct hue. The native panel shows only the pad grid and
a compact **Trigger / Stop / Selected / Settings (gear)** row. Clicking a pad
selects it and plays its assigned file. Trigger plays the selected pad;
Stop terminates audio from all soundboards. Holding a pad for at least 1.3
seconds starts its sound and releasing stops that board's playback.

**Right-click** a pad to open its searchable file library and assign one
Ogg/WAV/MP3 file. **Add files from computer…** opens the system GTK file
chooser with multi-selection; imported filenames remain in that board's
library for future assignment. **Shift-right-click** sets an individual
pad color, persisted as `audio.soundboard.N.pad.P.color`. The Settings
gear contains grid rows/columns, output routing, and board removal.
The selector remains responsive after a 3×3, 4×4 or other supported
dimension change.
