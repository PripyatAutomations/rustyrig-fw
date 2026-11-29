# Audio processor groundwork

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


### New patchbay utility processors

The GTK-free `audio.processors` module now implements the first DSP
building blocks for a speech-likelihood detector, an RMS-triggered noise gate,
an externally controlled squelch sharing the same gain envelope, and a
hysteretic/crossfaded A/B audio switch. Its functions take native interleaved
float PCM and operate without GTK. The detector's four categories are heuristic
signal levels, **not** calibrated speech probabilities or a trained VAD.

`Misc → Note` is a new graph annotation built on persisted sign metadata,
with no input or output pins. Notes use the existing sign edit and positioning
machinery; their default appearance is a yellow annotation.

**Implementation status:** these processor algorithms have regression
assertions, but the live DSP routing graph still needs persistent processor
instances, typed pins, control wiring and block property dialogs before
Noise Gate, Squelch, Speech Gate or A/B Switch can be added as runnable
patchbay nodes. PulseAudio device blocks likewise still need their graph
instance and picker UI. Do not mistake this algorithm implementation for
live patchbay integration.

### Inline squelch with optional comfort noise

The DSP also exposes `rr_audio_inline_gate_t` for a single in-path
processor, sharing `rr_audio_gate_t` with the noise gate and externally
controlled squelch. It has one PCM input, one PCM output, an optional
normalized control input, and an opt-in shaped comfort-noise bed.

```text
Audio source ──> [ Squelch / Noise Gate + optional Comfort Noise ] ──> Mixer
                         ↑
                   VAD confidence
                    (optional)
```

The control is external when nonnegative; a negative value makes the block
detect level from its own PCM. Both modes use the **same** attack, release,
hysteresis, and hang-time envelope. The output crossfades between the input
stream and shaped noise at the individual PCM-frame level, including when
source PCM is silent. It does not require running a second audio mixer or
changing the upstream audio format. CNG is disabled by default and never
affects PTT. Sample formats and rates are handled by the surrounding
patchbay engine, not this DSP primitive.

```c
rr_audio_inline_gate_t processor;
rr_audio_inline_gate_init(&processor,16000,1,0x12345u);
rr_audio_squelch_set(&processor.gate,.65f,.45f);
processor.comfort_enabled=true;
rr_audio_inline_gate_process(&processor,input,output,frames,confidence);
```

The same function supports `input == output` and mono or stereo PCM.
Source/target buffers are normalized floating point, as in the other
processor helpers. Regression assertions cover the transition from
audio to CNG and back, comfort-noise disable, and in-place stereo.

**Integration still needed:** create/persist the actual in-path routing
block with typed audio/control pins and connect the DSP's input and output
to live graph edges. This C DSP API alone does not create a functioning
Add-menu item.

### Adaptive CNG and limiter/clipper DSP

An inline squelch/noise gate can optionally follow the recent level of the
audio it actually passed. With CNG enabled, its `rr_audio_inline_gate_t`
tracks open-gate PCM power using a 1.2-second smoothing time, holds the value
when closed, and targets **15 dB below recent input RMS** by default. The
offset is configurable from 3 to 36 dB. The generator compensates for its
own low-pass shaping and caps adaptive amplitude at -18 dBFS by default;
that safety ceiling is independently configurable and is *not* the usual
operating noise level. Before valid history exists, or if adaptation is
disabled, the static level defaults to -48 dBFS. CNG always remains opt-in.

A new `rr_audio_limiter_t` offers three modes: linked stereo instantaneous
sample-peak limiting with configurable release, hard clipping, and a smooth
soft clipper (`tanh`). Threshold is -40..0 dBFS, with a default -1 dBFS
limiter ceiling. These operate on mono or stereo normalized float PCM and
support in-place processing. The limiter has **no lookahead or oversampling**;
it is not a true-peak broadcast limiter and cannot prevent reconstructed
inter-sample overs.

Regression assertions cover quiet/loud adaptive CNG and holding the tracked
level through silence, stereo-linked limiting, release, and hard/soft clipping.

**Graph wiring remains outstanding:** an actual persistent Limiter/Clipper
node with PCM IN/OUT pins, its settings, and rate-adaptation edges still
needs adding to the patchbay; the DSP function alone is not such a node.

### Comfort noise and squelch

The GTK-independent `rrclient/audio.processors.c` now contains a reusable
comfort-noise generator (`rr_comfort_noise_*`) and an optional
`rr_audio_squelch_comfort()` blend. It produces gently shaped noise at
-48 dBFS by default, with a configurable bounded level (-100 to -18 dBFS)
and fade time (default 80 ms). The generator has a private PRNG per instance;
it neither asserts PTT nor uses receiver noise samples as a source.

Planned routing is `Comfort Noise MONO/STEREO OUT -> mixer`, with
`Squelch CLOSED -> Comfort Noise ENABLE` (boolean or numeric control).
The same squelch continues to feed its ordinary audio output. The optional
blend helper suppresses comfort noise while squelch is open, without
suddenly dropping the listening bus to digital silence. Leave comfort noise
unpatched to retain a fully silent squelch.

**Implementation status:** DSP primitive and C regression assertions are
present; a persistent comfort-noise graph source, typed ENABLE/audio pins,
properties UI, and the actual graph wire executor are **not yet wired**.
This is not yet an Add-menu-operable block.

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

With RustyScript enabled, **Add → Audio → Soundboard** and a double-click
on a soundboard block open the autoloaded script-owned pad panel, not a
slash command. The panel has a configurable grid (1–8 rows and columns;
4×4 default), file assignment and a searchable sounds directory.
Shift-click selects which pad to assign; choose an Ogg/WAV/MP3 file
and click Assign. The old native GTK panel remains available in builds
without scripting. The old panel has distinct deterministic pad colors,
while per-pad coloring of script-owned buttons is still outstanding.
Clicking a pad starts playback, replacing the previous file playing on
that board. Separate boards can play concurrently.

Pad paths, dimensions, output route and numeric/boolean bindings persist
in `client.db`. Up to eight soundboards are supported. Playback decodes
through a short-lived `gst-launch-1.0` subprocess, sends signed mono
PCM over a pipe and feeds it to the normal core mixer. There is no
`/dev/snd` direct access, shell expansion, or implicit PTT. The backend
uses the GStreamer decodebin plugins installed for WAV, Ogg/Vorbis and MP3.
Run `python3 rrclient/tests/soundboard_decode.py` to smoke-test
the exact WAV-to-mono PCM subprocess pipeline without starting a radio or
keying PTT. This tests GStreamer conversion, not live graph wiring. The
initial implementation has not yet undergone a full client build and
live patchbay playback test.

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


## Multiple client sound cards and persistent routing

Config → Audio Devices enumerates real PulseAudio/PipeWire-Pulse sources and sinks
using native libpulse names. Check one or more devices, then Apply selections,
Save Config and restart rrclient. A fresh installation (or an older
configuration with no explicit microphone selection) starts with **no microphone**
and the **PulseAudio default speaker**. The first explicitly selected microphone
and speaker retain the compatibility `src.client.dsp0` and `sink.client.dsp0`
endpoints and their default TX/RX paths. Choose **None** to open no device in
that direction;
the microphone list also offers **src.pink** and **src.tone** (600 Hz). No
physical microphone is opened for either synthetic source.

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
