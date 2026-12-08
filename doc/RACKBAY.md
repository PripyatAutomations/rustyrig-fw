> **Documentation status (2026-12-08):** Retained upstream working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

**New to scripting RackBay?** [RustyScript illustrated guide](RUSTYSCRIPT-START-HERE.md).

# Rackbay (experimental visual view)

Use the **Rackbay** toggle on the Routing toolbar to switch instantly
between **Patchbay** and a VCV Rack-inspired **Rackbay**. The same view
setting is also available under Routing → Settings. This choice persists.

This is an **alternate view of the same live graph**, not a copied
patch, a separate audio engine, or a separate connection store.
All audio, numeric, CAT, control, and PTT links remain intact when
switching views. Neither view confers new TX privileges.

**Layouts are separate:** Patchbay keeps its original stored
node coordinates; Rackbay gets its own `audio.rackbay.layout.*`
coordinates. On first use, PCM nodes are packed into four-column
equipment rows with 42-pixel horizontal and 62-pixel vertical aisles;
each view can be rearranged independently. The Rails extend dynamically to
cover the furthest module, including manually positioned modules, and reserve
**one completely empty rail row below** and **three empty module columns to the right**
of the occupied modules. The reserve grows automatically when modules move;
no user-managed row count is required. Moving a block toward the edge
grows the available Rackbay drag range without affecting the Patchbay.
RackBay deliberately shares the Patchbay's pan, zoom, multi-selection,
patch-cord wiring, auto-pan and mouse/keyboard interaction handlers; only
faceplates, rails and saved module positions are independent.
Existing saved Rackbay placements are preserved; use **Auto** to repack an
older cramped layout into the more spacious arrangement.
The Rackbay paint has horizontal equipment rails, metallic faceplates,
colored jack sockets with dark centers, and restrained screw details.
Ports keep their exact graph identities and hit targets. Existing
client logic/annotation objects still use their established placement,
pending full independent Rackbay layout support.

These shapes are original RustyRig rendering inspired by VCV Rack's
hardware-metaphor design and Carla's legible routing. They do not
use VCV Rack or Carla's art assets.

### Script modules

Rackbay scripts reside in `rackbay/*.rrs` below the configured client
script root (usually `~/.config/rustyrig/scripts/rackbay/`). The
client loads them at startup and exposes them in the Scripts Manager,
including normal user-copy editing and reload. Administrator and
packaged defaults are looked up beneath
`/etc/rustyrig/scripts/client/rackbay/` and
`/usr/share/rustyrig/scripts/client/rackbay/`. User definitions win.

Packaged defaults now live in separate `.rrs` files per built-in family,
including mixers, sources, sinks, effects, modems and utilities. The
`generic-2x2.rrs`, `generic-4x4.rrs`, and `generic-8x8.rrs` files
provide reusable face templates with 2, 4 or 8 controls. If a live
block has no more-specific script and exposes explicit typed ports, the
renderer selects the smallest generic face that accommodates its real input
and output counts (2x2, 4x4, or 8x8). These templates do **not** allocate
backend nodes or invent pins, and unbound generic controls stay inactive.
Existing live typed ports and their pin coordinates remain authoritative. `standard.rrs` is an introductory
stub rather than a competing definition.

A definition
uses RustyScript's ordinary `script.init` event:

```text
event script.init {
    rackbay.module("proc.utility.", "Signal Processor", "silver")
    rackbay.module("osc.", "Signal Generator", "copper")
}
```

`rackbay.module(selector, title, finish)` registers a view template
whose selector is an exact block ID or ID prefix. Longest matching
prefix wins. The built-in finishes are `slate`, `silver`,
`copper`, and `blue`. Templates change the **display subtitle and
faceplate finish**, not the stable ID, port definitions or backend.

`rackbay.control(selector, property, kind, label, min, max)` stores
declarative property metadata. Supported kinds are `knob`, `slider`,
`meter`, `switch`, `led`, and `text`. `rackbay.modules()` lists
selectors, and `rackbay.get(selector)` describes one.

The Rackbay renderer shows live values from known snapshot properties:
`input_gain_l`, `input_gain_r`, `port_gain_l`, `port_gain_r`, and
`signal_level`. Supported gain knobs/sliders drag vertically to call
the **same core audio gain requests** as Patchbay. Double-click resets
to 0 dB, clamped to the declared range. Other properties remain
unbound/visually inactive until a typed adapter exists. Declaring a
control never grants routing or TX permissions.

VCV-inspired sockets replace pin glyphs in Rackbay only, without
changing the pins' actual locations or graph connection model.

### Planned typed property model

A property descriptor should have a stable ID, type, range or enum,
unit, direction, mutability, authorization scope, update cadence,
source/version and live value. Scripts, GTK, TUI and exported Rackbay
modules must use the same descriptor and validation. The inspector
should generate its editors from these descriptors instead of
repeating ad hoc dialogs.

All appearances are presentation only. A Rackbay cable is never an
independent authorization to transmit or access remote hardware.

## Voltage and MIDI keyboard groundwork (RX-safe)

**Voltage values are typed data, not radio frequencies or PCM transport
samples.** The experimental core-free primitives live in
`inc/rrclient/rack.voltage.h`, tested by
`rrclient/tests/rack_voltage.c`. They model ±5 V peak Rack audio
(10 Vpp), 10 V gates, 1 V/oct with C4 (MIDI 60) at 0 V, 1 ms triggers,
0.1/1.0 V Schmitt hysteresis, and 16-voice polyphony. Numeric CAT
controls and existing audio routing are **not** silently reinterpreted as
voltages. CV and audio conversion is explicit: full-scale normalized PCM
±1 maps to ±5 V, while 0 dBFS is 10 V by Rack convention.

A first two-octave virtual piano now lives **entirely in RustyScript** at
`rrscripts/rack-keyboard.rrs`, installed as an autoload client
script. Open via `/piano`. Click its focusable input then use QWERTY
and ZXCVB rows. Mouse-held note buttons, octave ±, repeats, all-notes-off,
focus-loss and script-unload cleanup are script logic. The generic GTK
`ui.add(...,"key-input",...)` surface publishes script-owned `ui.key`
with `key` and `down` fields, plus `ui.blur`; all momentary buttons
publish `ui.press` / `ui.release` with their existing owner/id/kind.

`rackbay.midi.note(note, on, velocity, channel)` validates a MIDI note
and publishes `client.rackbay.midi` with status/note/velocity/channel.
This is presently a **virtual MIDI event**, not an ALSA device or a
connectable RackBay MIDI OUT port. The instrument generates no audio
and does not control PTT or a transmitter.

### Backend and wiring still required

A MIDI-to-CV RackBay module needs typed MIDI input and independent
1V/oct, GATE, TRIG, and velocity CV outputs; optional polyphonic
pitch/gate vectors are limited to 16 voices. Existing `RR_AG_NUMBER`
represents arbitrary numbers (e.g. CAT Hz, dB or waveform selection),
so it must not be interpreted as V/oct without a declared property and
unit conversion. Trigger inputs should use Schmitt hysteresis and
sequencer RESET should suppress CLOCK for 1 ms. Do not hard-clip
intermediate voltage streams to ±1 PCM: saturate only when appropriate
and convert at the final audio boundary. Nonfinite values become 0.

Patch cords must remain bound to stable **source/destination socket
IDs**, not whichever module happens to be nearest during a drag.
A VCV-like piggyback/mult-cable branch is optional fan-out from the same
source port: connect each sink explicitly, show branch handles when
requested, and remove only the selected edge on disconnect. No
uncontrolled pass-through or port reassignment.

## Label-maker tape and themed typography

RackBay module titles now render on a compact label-maker strip using
Pango (including Unicode/emoji fallback). Moveable text annotations
also render on a tape backing above the module/cable layer, wrap their
text, and accept individual Pango fonts plus underline. Double-click
an annotation in Select mode for the multi-line editor, font chooser
and width adjustment; Paste works for emoji and multi-line text.

An annotation whose top-left corner is placed **inside a module**
attaches to that module's stable routing node ID with a saved offset,
so the sticker follows the module when its layout moves. Drag the
sticker out into empty rail space to detach it. This affects **only
the annotation**, not any wire endpoints or graph permissions.
Annotations attached to filtered-out blocks hide until their owner
is visible again.

The Theme tab contains:
`theme.patchbay.label.font`, `theme.patchbay.label.tape`,
`theme.patchbay.label.ink`, and corresponding
`theme.rackbay.label.*` settings. Fonts have a dedicated
Font chooser; tape/ink accept #RRGGBB in the color chooser.
Script-created `labeler` widgets have an independent
`ui.font / ui.text_style / ui.wrap` styling interface.

A persistent **`meter.voltage.N` routing block** (16 slots) now exposes
one green numeric input in GTK and TUI PatchBay. Add it from
Controls → Voltmeter (0–10 V), then connect a live numeric VALUE output.
The block's connection survives script reloads and client restarts.
The face remains entirely script-defined: the autoloaded
`rrscripts/voltmeter.rrs` reads `routing.voltmeter.get(1)`
and updates a customizable `ui.add(...,"voltmeter",...)` display.
Disconnected/invalid data show `-- V`; readings outside 0–10 V show
LOW/HIGH rather than silently clipping. Other faces can format the same
readback differently.

This is **not** a calibrated hardware voltage measurement from every
arbitrary PCM/Boolean/number pin. A numeric producer is interpreted in
volts by an explicit contract; sources reporting frequency, decibels or
unitless fractions need a deliberate converter before binding.
0–10 V is a common unipolar CV display range, not a Eurorack maximum:
bipolar CV is often ±5 V, and supply rails are around ±12 V.

Freeform saved annotations have a separate script API at
`routing.annotation.list/get/create/update/move/remove`. The autoloaded
`annotation-editor.rrs` takes over label double-click with editable
Pango font, wrap, underline and position while retaining stable UUIDs,
persistence, and native undo history. Unloading it restores the
previous GTK editor.


## Larger Hybrid Patchbay blocks (GTK3/Cairo)

The normal Routing view uses larger **216×152** graph cells (previously
160×112). The enlarged geometry is shared by Cairo painting, canvas
placement, pointer hits, and wire endpoints. Ordinary stereo L/R
connections are at 80/116 canvas units down from the block top, and
mono sockets at 98. Explicit utility/control ports are spaced below
the header. The cable/socket join remains on the **outermost electrical
terminal coordinate**, while the visual three-chevron face is recessed
inside the colored port region. A wirehead meets that coordinate rather
than an offset cosmetic anchor.

Mixer and sink gains have their slider rails above the port captions
within the signal-colored I/O area; the active dB value is beneath
the rail. Double-click/reset and slider dragging use the same
coordinates as rendering. Rackbay is still a separate view with its
own hardware finish.

The finish may be configured in `[general]`:

```ini
ui.gtk.patchbay.block-style=hybrid
ui.gtk.patchbay.block-decoration=medium
```

Style is `hybrid` or `classic`; decoration is `none`, `subtle`,
`medium` or `high`. Both preferences are cosmetic: they never change
stored routing, block positions, pin types, permissions, or audio behavior.

The **Panning → Block obstacles** choice controls how a dragged block or
selected group interacts with other blocks:

- **Glide past (gravity)** (default): obstacles remain in place; motion takes
  short steps around their edges, maintaining the chosen detour side to avoid
  bouncing left and right. The drag is attracted back toward the pointer once
  the obstruction clears. No teleporting across block bodies.
- **Shove neighbors**: the dragged selection pushes overlapping blocks and,
  where necessary, their neighbors in a chain. The resulting positions are
  committed on release. A boundary or immovable cluster resists movement.

The choice is saved under `ui.patchbay.panning.obstacle-mode`. Neither mode
changes audio wires, ports, page assignments or routing permissions. Existing
edge auto-pan continues to follow the pointer at viewport edges. Shift
temporarily disables grid snapping during a drag.

## Port labels, cables and indicators

- Named pin labels reserve a broad lane on each block side. Shaped utility
  blocks allow a wider input label (for example **THRESHOLD**) without
  colliding with the opposite output, while rectangular DSP/LV2 blocks
  use similarly generous input/output lanes.
- A wire starts at the actual output socket and runs straight outward before
  curving; the last segment enters the receiving chevron horizontally. Only
  the **port** paints the chevrons—no detached extra arrowheads on cables.
  The same geometry drives wire hit-testing and applies to audio, serial,
  control and soundboard leads.
- Speech detector confidence is a clipped, compact footer inside the
  utility block. Its status and percentage occupy separate header/center
  rows; neither text nor the meter can paint outside the silhouette.
- **Indicators → ON AIR** uses a centered status display with a lower-left
  **PTT INPUT** chevron socket. **Indicators → Text Indicator…** creates a
  freely named indicator backed by the same Boolean listener semantics and
  editable ON/OFF colors and font. Sign width and height follow the
  actual Pango text measurement; larger fonts expand the block instead of
  painting over its footer. Text editing, selection, dragging and pin
  positioning use those same dimensions, keeping visuals and hits aligned.
- LV2 parameter captions use the free horizontal lane between control pins
  instead of truncating every name to nine vertical characters.

These are presentation/layout changes. They do not create implicit TX
connections, alter audio flow, or bypass routing privileges.
