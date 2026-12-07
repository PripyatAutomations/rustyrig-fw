# Virtual Rigs — CAT, GPS, and audio routing

![Virtual-rig CAT/GPS routing](images/virtual-rig-cat-routing.svg)

**Implementation:** The numbered CAT/GPS endpoints are local client PTYs. `ttyCAT0` does **not** tunnel raw serial bytes across the RustyRig mesh: it parses FT-891/FT-991A CAT commands locally and issues rig-control requests through the explicitly bound server connection. `ttyGPS0` publishes NMEA associated with its bound rig. The unnumbered `ttyCAT`, `ttyGPS`, and `ttyMODEM` remain floating aliases of the active radio.

## Numbered endpoint ownership

Creating a virtual-rig block immediately exports `~/dev/ttyCATN` and
`~/dev/ttyGPSN` PTYs, even if their CAT/GPS graph pins are not yet bound.
Unbound ports are deliberately isolated: they cannot follow the selected rig,
issue PTT, or output the selected rig's NMEA. Repatching CAT/GPS updates the
binding **without closing the PTY**, so an external application may keep the
same serial file descriptor open. Removing the virtual-rig block closes its
ports. Modem PTYs are still created only when serial modem wires exist.

Local `ttyCATN`, `ttyGPSN` and `ttyMODEMN` names are reserved for virtual rigs. Direct `[serial]` mappings and `/sercom attach` cannot create these names; disconnect through the routing graph. Custom non-reserved serial names remain available. Numbered modem exports are created by directed serial graph wires. The unnumbered active-rig aliases remain unchanged.

## Virtual rig blocks

Add or remove virtual rigs from the Routing graph. CAT and GPS bindings are independent and persistent.

## Routing

The Routing canvas shows virtual-rig CAT and GPS pins alongside the underlying rig targets. Black circles and **black dashed connections** represent *logical serial bindings*, distinct from PCM audio wires and green effect-control wires. Drag CAT to CAT or GPS to GPS to bind a virtual rig to a target. Moving the virtual-rig blocks saves their position without modifying a binding. Touch uses larger invisible hit regions; long-press opens context menus where supported.

CAT and GPS graph wires are independently bound and disconnected. Old paired settings are inherited until an individual port is explicitly changed. Separate audio RX/TX routes remain independent and should not be confused with CAT/PTT permission. A graph link does not confer transmit rights. The server still validates control privileges and PTT.

## Multi-server safety

A background CAT command is dispatched through the owning PTY's selected server connection and room, not through the foreground GUI's `ws_conn` pointer. A disconnected or unresolved CAT binding must fail closed; it must never fall back to another rig.

The runtime `ws_conn` variable has been removed. Core handlers read the current connection through `rrclient_connection_context()`; GUI handlers choose their foreground connection through `rrclient_active_connection()`. Long-lived video capture retains a profile name rather than a borrowed connection pointer. Legacy `ws_conn` symbols in isolated tests are test-only fixtures. Explicit connection arguments and queued core actions are still preferred over cross-thread pointer access.

## Future extensions

Independent CAT/VFO arbitration and further TX encoder/mixer integration remain follow-on work. Virtual rig blocks have numbered CAT/GPS serial endpoints and per-rig Pulse/PipeWire virtual audio exports.

For the shared Routing pin/wire legend (including yellow COS and red PTT), see
[Routing pin colors](routing-pin-colors.md).

## Modem serial wiring

Each virtual rig has independent serial TX (application to modem) and RX (modem to application) connections. The common core owns these wires, persists them and creates ttyMODEMN only while at least one exists. Modem inputs accept one producer; outputs may fan out. The current PSK adapter forwards decoded bytes and accepts input during an explicitly armed keyboard TX stream; serial wiring itself does not grant transmit permission or key the radio.

GTK and TUI expose Serial TX/RX on the virtual rig and on the same modem block as audio and PTT. TUI also permits keyboard patching and wire removal from Properties. Drag TX to RX; double-click the wire to remove it. The equivalent RustyScript calls are:

```
routing.connect("vrig0.serial_tx", "modem1.serial_rx");
routing.connect("modem1.serial_tx", "vrig0.serial_rx");
routing.disconnect("vrig0.serial_tx", "modem1.serial_rx");
```

The command-line equivalents are:

```
/sercom wire 0 tx 1
/sercom wire 0 rx 1
/sercom wire 0 tx 0
/sercom wire 0 rx 0
```

The first two commands connect both directions between vrig0 and modem1; the last two remove the individual wires. The transport is length-delimited and preserves NUL and high-bit bytes; individual modem protocols may impose additional restrictions.

RustyScript also provides `command.run("/sercom wire 0 tx 1")` through the normal client command parser. Prefer the typed routing API for scripts that need to manipulate graph connections directly.

## Virtual audio exports

Every new virtual rig block enables its own 48 kHz stereo Pulse/PipeWire virtual sound export automatically (unless explicitly disabled using **Export virtual sound device** in its context menu or `routing.vrig.audio(0, false)`). Existing saved opt-outs are respected. No default system input or output is changed.

The virtual sound device is part of the **same vrig block**, not a second sound-card block. Right-click the virtual rig and select **Virtual Audio Properties…** to change the exported audio between **Stereo (default)** and **Mono**, or turn export off. The selection persists per virtual rig and reconfigures only that slot's Pulse/PipeWire modules without resetting CAT/GPS or PCM patch cables. The public RX/TX device names do not change. Mono collapses the internal stereo playback bus to one channel; stereo external TX is downmixed to the 16 kHz mono radio TX mixer. This channel format option does not create separate per-channel graph routes.


For `vrig0`, external programs use:

- **Recording/input:** Pulse source `rrclient-vrig0-rx` (radio audio supplied by the virtual rig's RX patchbay mixer).
- **Playback/output:** Pulse sink `rrclient-vrig0-tx` (application audio fed to the virtual rig's TX mixer).
- **Internal playback sink:** `rrclient-vrig0-rx-internal`, with its monitor mapped to the public RX source.

Replace `0` with the virtual rig slot (0–7). Use `pactl list short sources` and `pactl list short sinks` to inspect the exported endpoints. TX remains gated by explicit patchbay wiring and server PTT authorization; creating a sound card never keys a transmitter.

**ALSA applications:** The `rustyrig-client` Debian package installs named ALSA PCM definitions `rrclient-vrig0` through `rrclient-vrig7` via `/etc/alsa/conf.d/95-rrclient-vrig.conf`. With `libasound2-plugins` (ALSA Pulse bridge) installed, select **`rrclient-vrig0`** as both input and output in an ALSA application. Verify with `aplay -L | grep rrclient-vrig` or `arecord -L | grep rrclient-vrig`. These are ALSA **PCM names**, not kernel hardware `hw:` card IDs; they require an accessible PulseAudio/PipeWire-Pulse service and an active exported virtual rig. For non-Debian installs, copy the shipped file to a directory loaded by your ALSA configuration.

### Per-virtual-rig TX mixers

Each slot has an independent 16 kHz stereo TX mixer with explicit named input registration, rate conversion and input gain. The virtual speaker monitor is captured through fwdsp into that slot's `external.tx` input. TX uses a separate named encoder for the explicitly wired destination. RX graph snapshots now retain actual stream identities rather than substituting `rig.src` based on focus.

The virtual RX microphone now has a dedicated 48 kHz playback mixer and a persisted, explicit PCM source. In GTK drag the virtual rig PCM RX IN pin to a radio or local microphone output. Scripts can use `routing.connect("<stable-source-id>", "vrig0.pcm_rx")` and the corresponding disconnect. The first implementation supports one RX source per virtual rig; it does not use UI focus. TX output requires a separate explicit wire.

RX PCM inputs now accept up to 32 explicit sources per virtual rig. Each source is persisted independently and mixed at the virtual microphone; GTK block context menu removes individual connections. TUI supports the PCM RX pin and connection drawing. Oscillator output is rendered whenever explicitly patched to a virtual RX input.

TX mixers now exist independently of sound export, with up to 32 persisted graph inputs. Use `routing.connect(source, "vrig0.pcm_tx")` or the PCM TX IN pin. Both GTK and TUI can remove individual inputs. The exported speaker is an additional internal input; The PCM TX OUT pin connects to a transmit-capable radio sink in GTK. The binding persists as server profile plus RX media UUID. TX requires a unique subscribed TX channel for the same VFO and a confirmed local-user PTT report on that channel. No route asserts PTT. If unavailable or ambiguous, samples are dropped rather than redirected. The legacy global mixer remains separate and cannot send to a channel owned by a virtual rig.

### Block lifecycle

Add a Virtual Rig from the routing Add menu (TUI: block kind `vrig`). The first free numbered slot is used; existing slots are never renumbered. Remove Virtual Rig closes its numbered serial endpoints, disables the exported sound device, and clears PCM and serial connections. Existing populated slots migrate automatically; unused placeholders no longer appear. CAT/GPS are wired from the graph rather than configured through the virtual rig context menu.
