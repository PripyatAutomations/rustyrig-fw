# Server-owned routing

## Editing a server across the mesh

The **SrvRouting server selector** lists authenticated direct connections and
reachable, signed mesh nodes. A direct connection displays the verified node
name when known, followed by `via <connection-profile>`. Remote entries
include the node alias, abbreviated owner UUID, and the connection profile
used as the next hop. A connection profile such as `localhost` is a local
transport label, **not** the station identity.

You can also right-click a server/site in **Resource Explorer** and choose:

- **Configure Server → Setup Wizard** — opens the script-driven wizard with
  the clicked node as its target.
- **Configure Server → Routing Editor** — opens SrvRouting and loads that
  node's revisioned, server-owned PCM graph.
- **Configure Server → Manage → Restart / Shutdown** — stops or restarts
  the **rrserver process**, not the host operating system, after a typed
  confirmation.

Remote operations are relayed to the immutable owner UUID; the destination
authorizes each operation and maintains its own graph revision. The connection
profile identifies only the transport. Local annotation and rig-group metadata
are scoped to that owner UUID to prevent cross-server mixups. Delayed replies
from another owner are ignored when switching targets. Pending graph edits
require confirmation before being discarded.

A remote administrator needs explicit destination-side `remote-admin` and
`owner` rights for editing. The owner can also require
`remote-admin.next-hop-only=true` (the default), which restricts remote
administration to direct mesh peers; multi-hop editing requires an explicit
policy change on the destination. The setup wizard's privileged remote account
administration remains disabled: user records and credentials are not exposed
across the mesh merely because another site grants remote-admin rights.

## Visual rig groups and Properties

SrvRouting's green ownership frames use the reusable RustyUI renderer and
are intentionally separate from the rig backend and signal wiring.
Right-click a green background to open **Properties…**, or double-click
the frame border/inset heading. The editor offers a normalized lowercase
`name` for RustyScript, a free-form displayed `label`, and a free-form
`description`, shown underneath the label. Nearby rig blocks share a
frame, while separate spatial islands still identify the same owner.

These visual annotations are stored **locally** for the selected mesh server UUID (or the direct
connection profile) and immutable rig UUID. Saving them does not require applying the
server routing graph and does not mutate rig identity, permissions, or
PCM/PTT routes. The name is unique within that server identity. See
[`routing.server.rig_group.list/get`](routing-script-api.md) for
read-only scripting access.

## Rig audio ownership and legacy migration

With persistent SQLite configuration (`core.dynamic-config=true`), a fresh
rrserver instance without a saved routing graph imports the configured rigs
once. Each rig receives its own SrvRouting page and default connected
RX/TX/control chain. Explicit `audio.source` and `audio.sink` values
become graph-owned endpoint references; named fwdsp generators such as
`src.pink` and sinks such as `sink.null` appear as blocks on that rig's
page without creating duplicate DSP processes. Generated physical-device
selections become independently routed sound-card blocks. Shared cards are
represented once, rather than opened once per rig.

The imported graph is validated, activated and persisted as revision 1 only
if no saved graph exists; existing saved graphs or explicit
`audio.routing.file` documents are never overwritten. The old configuration
file remains unchanged. On subsequent startups, imported audio endpoint
settings are ignored in favor of the graph, with a `LOG_WARN` message
naming the rig, legacy setting and authoritative graph endpoint. Rig backend,
CAT, and radio hardware configuration are **not** ignored.

If validation, graph activation or SQLite persistence fails, startup keeps
the previous runtime routing and the legacy configuration path. In
`core.dynamic-config=false` mode, the temporary in-memory database cannot
make an import persistent, so automatic import is skipped rather than
claiming that the conversion survived a restart.


## Host sound-card catalog and SrvRouting discovery

**Deployment modes:** In Desktop Mode rrclient and rrserver may share a
login account, host and audio session; they are still separate audio owners
with distinct device catalogs. In the usual split deployment, rrclient runs
anywhere and rrserver runs at the rig station, commonly opening a local ALSA
capture/playback interface. No SrvRouting operation may enumerate, infer,
open, or fall back to **the client machine's** audio devices when an endpoint
is missing on the server. A remote server can intentionally run with only
the RustyAxe ALSA provider (Pulse may be absent or configured `noload`).
Its full server-wide patchbay is editable through authenticated requests,
but device discovery always executes on rrserver.

rrserver starts an asynchronous RustyAxe ALSA/Pulse/PipeWire host
inventory scan at startup, on sound-device hotplug, and during periodic
reconciliation. The last *completed* inventory is published as
backend-qualified `audio-source`, `audio-sink`, `audio-card`,
`alsa-capture`, and `alsa-playback` services in the signed node catalog.
Each endpoint includes its owner, direction, state, and stable
`pulse://NAME` or `alsa://NAME` URI. Discovery is metadata only: it
never opens PCM, keys PTT, or grants remote-device access.

**SrvRouting → Add → Audio → Sound Device** queries the selected server's
authoritative cached inventory when the dialog opens. The popup can receive
updated rows asynchronously while it remains open. **Refresh Devices**
requests a new nonblocking server-side scan; old entries may be shown
during that scan, but must not be marked complete until the server signals
its newer inventory generation. After rescans and hotplug, rrserver marks the
global hardware catalog dirty; it sends SrvRouting-specific inventory
invalidations **only to subscribed clients with that tab open**. The active
server picker then reloads its choices. No graph or audio stats stream should
run simply because a remote client is connected. No
client-local sound-card list is used for server device selection. Manual
URIs remain available when a device is offline or a host backend is
unavailable. The server requires the corresponding RustyAxe ALSA/Pulse
runtime module for enumeration; the client having that module is not
sufficient.

**Live status when SrvRouting is open:** Opening this tab sends the existing
`audio-routing-subscribe` request with the chosen live-status update rate.
Leaving the tab, changing servers, or closing the session unsubscribes
(`audio-routing-unsubscribe`). The Settings slider persists a per-client
rate from **0.1 Hz (10 seconds) through 5 Hz (200 ms)**, default **1 Hz**.
Changing the rate renews the subscription after a short debounce. The
server checks live physical capture/playback worker readiness at the
selected frequency and **pushes only changes** to subscribed sessions:
`ready`, `opening`, `failed`, or `unwired`. Sound-card faceplates
receive a small status LED via the reusable RustyUI renderer. A discovered
card is not necessarily ready; uninstrumented blocks do not pretend to be
live. No SrvRouting telemetry is sent to clients without an open
subscription, and no client polls the entire graph for status. These
read-only observations neither dirty the staged graph nor change
revision, Undo/Redo, PCM wiring, or PTT.

**New installations:** select a server in rrclient's **SrvRouting**, open
**Add → Audio → Sound Device**, choose one or more ALSA/Pulse/PipeWire
capture/playback endpoints, wire the desired PCM pins, and **Apply Routing**.
The server persists the graph in SQLite. Rig backend configuration is for
CAT, VFOs, PTT authorization and hardware control, *not* for choosing a
physical microphone or speaker. An unconnected PCM pin is not a disabled
rig and does not grant or revoke TX permission.

`[rig:*] audio.source` and `audio.sink` are **legacy custom fwdsp
pipeline selectors** only. New configurations should not use them; old
`src.*`/`sink.*` definitions remain loadable for compatibility. When a
graph-owned physical sound device is selected for a rig, its presence
overrides an old `audio.source=none` or `audio.sink=none` for patchbay
RX/TX availability reporting. Neither discovery nor graph pin visibility
starts transmission or bypasses the usual server ACL/PTT interlocks.

At startup, the existing `migrate_physical_devices()` compatibility
routine can populate an empty graph from eligible generated legacy
device settings. It does **not** replace custom fwdsp pipelines or
rewrite the original INI file. The administrator must inspect and
**Apply Routing** to persist the migrated graph; do not delete old
configuration until capture, playback and transmit safety have been
verified in the live graph. A saved graph with existing physical
sound-card blocks is not silently re-imported from INI settings.

**Runtime migration (December 6):** when the live routing graph contains
physical sound-card blocks, a rig with no explicit graph connection no longer
opens an **implicit** `src.<alias>` or `sink.<alias>` fallback device.
Explicitly named legacy sources/sinks and rigs using
`audio.pipeline-mode=configured` are still honored for compatibility.
No graph-owned hardware is present on older installations, so their previous
implicit endpoint behavior is preserved. The server reports `graph-wired`
or `unwired` instead of mislabeling an empty rig route as an audio fault.

**Migration remaining:** finish verification of custom, mixed-mode and
previously saved graphs, add hardware integration coverage for RX/TX and
remove legacy defaults once the graph path has been exercised in production.
Neither the legacy execution path nor the original INI source is deleted by
these changes.

**Srv Routing** uses one interactive, scrollable GTK patchbay canvas instead
of the old stacked diagrams, checkboxes and source-text editor. It uses the
same GTK graph renderer, typed socket geometry and hit-test toolkit as the
client Routing editor. Block positions, supported PCM connections, levels,
and device names are staged locally and committed to the selected rrserver
through the existing authenticated, revision-checked admin API.

The server—not the client—owns all DSP, PCM worker, routing and authorization
state. Saving a graph **does not** grant PTT, change CAT permissions or permit
an unauthorized talker to transmit.

## Physical sound cards versus exported virtual sound devices

The two Audio blocks are **not interchangeable**:

- **Physical Sound Device** opens an *existing*, selected capture/playback
  endpoint from the rrserver host's ALSA or Pulse/PipeWire inventory.
  Its graph title is `Sound Card N`; its Pulse application stream label is
  `rrserver-cardN`. No new selectable card is created by this block.
- **Virtual Sound Device** creates a *server-owned* 48 kHz stereo Pulse
  sink/source pair and exposes it to other programs on **rrserver's** audio
  server. Stable slot `N` yields a playback sink `rrserver-dspN-tx`
  (other programs play audio into the patchbay's capture L/R pins)
  and a recording source `rrserver-dspN-rx` (the patchbay's playback
  FL/FR pins supply audio for applications to record).
  The private backing sink is `rrserver-dspN-rx-internal`.
  These are Pulse virtual endpoints, **not ALSA kernel hardware cards**.

Creating a virtual block only stages it locally. **Apply Routing** persists
the block, loads the Pulse virtual modules, and connects their PCM adapters
to the existing server graph; graph edges remain entirely user-controlled.
There is no automatic TX/PTT connection, no PTT assertion, and no fallback
to rrclient devices. Removing the block and applying unloads the modules
it owns. A Pulse-only virtual export may be unavailable on an ALSA-only rig
server; physical ALSA routing remains independently usable.

The exported sink and source can be verified **on the server machine**:

```sh
pactl list short sinks | grep rrserver-dsp
pactl list short sources | grep rrserver-dsp
```

pavucontrol displays these under **Output Devices** (playback sink) and
**Input Devices** (recording source); application streams appear separately
under Playback/Recording. For a split deployment, the devices appear on the
remote server's Pulse instance, not on the client workstation. The same
RustyUI physical/virtual distinction is reusable across editors; local
rrclient virtual *rig* exports presently use `rrclient-vrigN` names,
whereas `rrclient-dspN` has historically been a client *stream label*
rather than a general-purpose virtual sound-card export.

## Add menu parity

Srv Routing has the same two entry points as Client Routing: the toolbar
**Add** button and **right-click on empty canvas → Add**. Both construct
the same category menu through the shared GTK graph menu helpers. Under
**Devices** are **Rig…** and **Remote RTL-SDR…**. Under **Audio**,
**Physical Sound Device**, **Virtual Sound Device** and
**Manage Sound Devices…** use server-owned
configuration/discovery and never open a USB receiver locally. The old
row of separate `+ Rig`, `RTL-SDRs`, and `+ Sound Card` buttons
has been removed to leave more room for the graph.

**Shift+drag** from empty canvas selects fully enclosed blocks, while
**Ctrl+Shift+drag** adds to the existing selection. Rig, modem, RTL-SDR
and physical sound-card blocks can all move independently or together
as a group. Modem worker blocks are initially placed near their rig; once dragged,
they retain their server-owned positions. Independent SDR slices are
displayed in their own RX rows rather than near a physical rig; SDR internal
node positions are currently fixed until per-slice graph layout persistence
is implemented.

## Independent remote RTL-SDR slices

**Add → Devices → Remote RTL-SDR…** configures a server-attached USB
receiver. The dialog needs a hardware serial, logical slice name (for
example `sdr0` or `sdr0.slice1`), center/slice frequency, demodulation,
PPM correction and tuner gain. No PCM destination rig is selected.

One physical `rrsdr` process captures I/Q from the USB stick; each named
slice has its own Unix socket connection, 16 kHz mixer, fwdsp encoder
instance, media UUID and subscriber transport. The displayed chain is
`sdr0.slice0 → sdr0.slice0.rx.mix → sdr0.slice0.rx.codec →
sdr0.slice0.transport.rx`. There is no hidden edge to a rig's RX mixer,
transport, TX, or PTT. The client can independently subscribe to each
slice, or intentionally mix multiple subscribed streams locally.

These receiver-owned blocks can be moved separately or multi-selected for
group moves. Their positions and the three RX cable enablement states are
stored in the server's revisioned version-5 graph. Disconnecting/reconnecting
a cable changes the executable slice PCM path. The editor currently restricts
slice connections to the source→mixer→codec→transport chain; arbitrary
cross-slice mixer fan-in and other new PCM endpoints require further runtime
and model integration. Nothing connects to rig TX or PTT implicitly.

The same per-slice VFO controls are available from **right-click on a
slice block → Tune VFO…**. This opens the normal digit-stepping GTK VFO
frequency widget and a receiver-specific AM/NFM selector; tuning goes to
the selected server and slice, not the currently active physical rig.
A listener who joins that receiver's SDR room gets the normal floating VFO
panel as well. The saved audio graph still owns only the slice PCM cables;
changing frequency/mode does not create a TX path or mix another stream.

## Executable VFO control cables

The backend's typed control pins support **VFO_OUT → FREQ_IN** and
**MODE_OUT → MODE_IN** between two distinct rig backends, or from a
rig backend into an RTL-SDR slice's corresponding control inputs.
Connections persist with the revisioned server routing document and
are executed on the server. Backend-to-backend control is dispatched
through the existing asynchronous per-rig control worker; the output
is the observed VFO-A state, never a CAT write to the source rig.
Mode outputs are only forwarded when the target backend accepts them.

Feedback loops (including two-rig cycles) are rejected by both the
editor and the server's graph parser. These routes carry no PTT
authorization: the ordinary **AUTHORIZED → PTT** interlock remains
separate, and no control wire alone can key a transmitter.

The full boolean/logic patchbay is not yet executable on the server:
COS-to-logic, arbitrary gate outputs, and numeric control fan-in
remain separate integration work. Unsupported cables must fail
closed rather than appear connected without a working backend path.

## Canvas navigation

Srv Routing now uses the standard mouse gestures: left-drag empty canvas,
middle-drag or Alt+left-drag to pan; mouse wheel to scroll vertically;
Shift+wheel to scroll horizontally; Ctrl+wheel to zoom. Dragging a block
moves the block, and dragging an output pin toward a compatible input
stages a PCM cable. The right-click menus configure blocks, and
double-clicking an editable cable disconnects it. Panning and zooming
are local viewport state; only supported topology or position edits are
persisted when **Apply Routing** succeeds.

## What is live

There are currently **four editable edges per rig**:

| Graph connection | Server execution |
|---|---|
| Pulse/PipeWire capture → RX HQ mixer | Enables/disables the selected physical capture feeding the RX mixer |
| RX 16 kHz mixer → remote gain → `<rig-uuid>.tx.codec` | Enables/disables 16 kHz PCM to the existing subscribed fwdsp encoder fan-out |
| RX 16 kHz mixer → auxiliary gain → modem PCM IN | Branches PCM to a configured modem worker, exactly like any other audio consumer |
| `<rig-uuid>.rx.codec` → TX 16 kHz mixer → HQ playback | Enables/disables playback of **already-authorized** decoded talker audio |
| Modem PCM OUT → network transport mixer | Independently mixes permitted 16 kHz worker audio into the existing fwdsp encoder feed; does **not** key the rig |

The internal SRC/mixer links between these nodes are always present. The
16 kHz bus uses the shared headless `rrclient/audio.engine.c` mixer and
native 44.1/48 kHz capture/playback uses shared Pulse/PipeWire recipe blocks.
The graph avoids a 16→HQ→16 conversion loop. Independent remote and auxiliary PCM
RX gains remain 0–200%, updated coherently.

The fwdsp manager continues to own codec negotiation, per-subscriber
encoder fan-out, decoded PCM and worker lifecycles. The **server-only**
patchbay deliberately draws two independent endpoints instead of one
misleading duplex network block:

- `rig#.transport.rx` is an **input-only network RX sink** at the end of
  the server RX path: capture → HQ mixer → HQ-to-16k SRC → RX 16k mixer →
  network RX gain → fwdsp encoding and remote listeners
- `rig#.transport.tx` is an **output-only network TX source** starting
  the separate transmit path: authorized decoded talker PCM → TX 16k
  mixer → 16k-to-HQ SRC → TX HQ mixer → server playback hardware

These are distinct visual endpoint identities backed by the existing
duplex transport implementation, not a looped source/sink and not client
routing. The named `gain.modem` taps the server RX 16 kHz bus into modem
workers; optional modem PCM output may also be routed to the network mixer.
The TX HQ mixer remains independent of RX HQ. The TX-side SRC is needed
only when the remote talker arrived as 16 kHz audio and the device runs at
44.1/48 kHz. A future HQ codec branch can bypass the RX 16k downsampler
when the streaming/codec negotiation supports 44.1/48 kHz (for example FLAC);
the current 16k transport is not mislabeled as supporting that path.
TX PCM is accepted only after the server's existing talker/PTT arbitration.
Connections never assert PTT on their own.

The server enumerates named `modem.<name>` PCM endpoints for each
configured worker; its existing `ttyMODEM` data/control connection remains
separate. Version-5 server snapshots support per-worker network and playback
PCM overrides. A worker without explicit audio overrides inherits the rig's
`aux_to_transport` and `aux_to_playback` policy. Position-only entries
set `inherit_routing=true`, so rearranging an SDR or modem cannot silently
freeze or modify its executable PCM wiring.

A modem block uses the **same typed PCM_IN/PCM_OUT descriptors** as
any other audio processor. Multiple consumers may receive a source; neither
the graph model nor the mixer interprets its audio as bytes, packets or
commands. Modem text/packet data and PTT/control are separate port types and
remain independently authorized. The current rrserver virtual-modem adapter
consumes 16 kHz S16LE through worker fd 4; worker fd 5 is reserved for PCM
output; it can now feed the ordinary 16 kHz network transport mixer
when a server administrator connects the PCM cable. The same fwdsp
subscriber-aware codec fan-out processes that mixed stream. It is **not**
connected to rig TX or PTT: there is no implicit transmitter authorization,
and decoded-modem PCM is never replayed when first connected. A transport
output -> modem input -> modem output -> transport input feedback loop
is rejected unless a future explicit loop/delay mechanism is added.

The `rig0.backend` block now uses the shared typed rig control
descriptors for PTT (boolean input), COS (boolean output) and frequency/mode
(numeric inputs). These pins follow the same signal types and directions as
client Routing. RX and TX PCM pins remain on the separate
`rig0.device.rx.hq` / `rig0.device.tx.hq` blocks: a CAT backend is not a
second, fictitious PCM device. **The server control-graph executor is not yet wired to
these pins**: GTK explicitly refuses a backend pin drag instead of saving a
nonfunctional CAT/PTT link or bypassing TX authorization. They describe
capabilities, not an assertion that COS telemetry is available on every
backend. Backend-specific control wiring must be implemented and validated
in the server control plane before any pin can actuate hardware.

All per-rig nodes use the rig alias prefix, such as
`rig0.device.rx.hq`, `rig0.mix.rx.hq`, `rig0.mix.tx.hq`,
`rig0.device.tx.hq`, `rig0.transport.rx` and
`rig0.transport.tx`. The backend control node is
`rig0.backend`. Shared physical sound-card sink nodes stay
independent of individual rigs. In the server routing graph the
`mix.tx.hq → device.tx.hq` cable is a paired L/R HQ route. Connecting
either matching channel wires both; Ctrl-drag or double-click disconnects
the pair. The saved `playback_to_device` flag controls whether the server
sends HQ output to the per-rig fwdsp playback worker. A valid PCM cable
can be edited even with legacy `audio.sink=none`, but physical playback
still requires an available configured endpoint. Independent graph-owned
speaker-card lanes are routed separately.
Physical capture/playback, the 16 kHz and HQ mixers, gain stages, resamplers
and transport endpoints appear as separate movable blocks. Supported PCM cables can
be added by dragging an output to an input, removed by Ctrl-dragging the
same connection, or toggled with a block's right-click menu. Double-click a
gain block to edit its level. Moving blocks preserves their positions on
Save. Pin/connection validity is checked server-side independently of GTK.

## Rig backend ownership and file-only operation

Every rig's **control/backend** node is identified by its stable rig UUID
and shows the actual server backend type (e.g. `internal` or `hamlib`)
reported by the server, not guessed by the GTK client. Sound devices are
associated with that rig through the existing authoritative per-rig
`capture_device` and `playback_device` fields in the revisioned audio
graph. The rig's backend block displays its effective assignments, and its
right-click menu offers **Assign backend RX sound device** and
**Assign backend TX sound device**. The audio capture/playback nodes display
the owning rig alias. Those are ownership/association relationships, **not**
electrical, serial, PCM or PTT cables; they do not authorize transmission.
Independent graph-owned physical sinks may be shared by multiple rigs via
their explicit per-channel PCM cables.

Backend blocks now open a **Configure backend** dialog, and the toolbar's
**+ Rig** action stages a new backend. Owner/superadmin changes are validated
and committed transactionally to the server's SQLite configuration layer,
which overrides file defaults when `core.dynamic-config=true`.

**Existing rigs now reload in place**, including backend type and configured
VFO membership. rrserver halts only the selected rig, rejects key-down and
waits for the worker to release hardware before disposing its backend
instance. It refreshes that rig's configuration overlay, reconciles persistent
VFO children by their stable identities, and starts the new backend worker.
The rig UUID, room, media graph, other rigs and surviving VFO objects remain
untouched. If creation, validation or worker startup fails, that rig stays
halted rather than permitting an unsafe key-down; the editor shows the failure
and a retry can restore it without restarting rrserver.

**Add Rig now hot-provisions new rigs**: a committed SQLite backend definition
gets a stable UUID, its own VFOs/room and isolated backend worker immediately.
The server simultaneously commits a new default RX/TX/authorized-PTT chain
to the **single server-wide** routing graph with a new organizational page.
SrvRouting refetches the authoritative document and opens that page; the
operator can then move, reconnect or disable individual blocks. No physical
ALSA/Pulse sound card is automatically opened or connected, and no PTT is
asserted by graph provisioning. If graph provisioning or backend startup fails,
the reply includes a warning and a restart fallback; it must not claim the
rig was activated. Existing backend-type changes and VFO topology swaps use the same
PTT-gated in-place replacement path; no daemon restart is required for
successful reconfiguration.
The UI distinguishes live activation from configuration that was only saved.

Backend settings are deliberately **not PCM wires**. The rig's backend
control block represents PTT, COS, frequency and mode capabilities, while
sound devices and transport blocks own PCM wiring. Device assignment via the
graph remains live and revision-checked.

For operators who prefer file-based configuration, put
`core.dynamic-config=false` in `rrserver.cfg` or the site-local include.
Optionally set `audio.routing.file=/absolute/path/to/server-audio-routing-v6.ini`
to load an executable v6 graph directly from disk. The same strict parser
and revision-independent runtime graph are used, so no format conversion is
required. The sample in
[`config/examples/server-audio-routing-v6.ini`](../config/examples/server-audio-routing-v6.ini)
demonstrates the file layout. An unreadable or invalid graph file produces
an invalid routing-load result rather than silently using unrelated saved
SQLite state. When dynamic configuration remains enabled, the file is the
starting graph and any saved SQLite revision takes precedence.

**Configuration storage modes:**

- `core.dynamic-config=true` (default): file configuration supplies the
  baseline; the server's persistent SQLite configuration overrides are
  authoritative for audio routing, physical sound-card choices and
  client-provisioned rig backends
- `core.dynamic-config=false`: the same SQLite routing and physical-card
  tables live in a dedicated **`:memory:` configuration database**, initially
  populated from the effective file/default graph. Authorized client edits
  remain usable and revision-checked until the daemon exits, then vanish.
  Next startup reads the file again
- The **master database stays persistent** in either mode for accounts,
  authentication, permissions, audit records and stable rig identities.
  Disabling dynamic config neither deletes nor overwrites earlier persistent
  configuration rows; re-enabling it restores their precedence
- Backend-specific hardware parameters and rig inventory initially come
  from file configuration when dynamic config is disabled. Existing rig
  backends and VFOs can be reconfigured live using the temporary in-memory
  SQLite store; those edits vanish when the daemon restarts. Adding a new
  persistent rig still requires dynamic configuration, or editing the site
  file followed by server startup.

The config-database switch is deliberately scoped; it does not disable
unrelated persistence such as users, logs, identity or access controls.

## Physical cards and remote mode selection

**Add → Audio → Manage Sound Devices…** displays the server's cached
RustyAxe inventory (ALSA PCMs and Pulse/PipeWire cards, sources, sinks and
card profiles), without opening or enumerating local client hardware.
Inputs and outputs on the same Pulse card are grouped under one checkbox
and a profile dropdown. Channel count and map metadata are not currently
provided by the host-audio inventory ABI, so the chooser does not invent them. The selection does not create a PCM
subscription. An owner may save choices remotely through the audited
`audio-card-configure` command; the owning server writes them to the
`server_audio_cards` SQLite table in the selected configuration store
(persistent or in-memory). Profiles are applied on restart before
the sound-card fwdsp workers are opened. Changes are deferred until restart
to avoid disrupting active capture/playback unexpectedly.

Saved card selections are published as **read-only audio-card services** in
the normal signed node/cluster catalog. Any administrator can query *all*
currently discovered devices on the owning node through `audio-devices-list`
even if not yet selected. Catalog presence neither shares PCM nor bypasses
the normal authenticated room/subscription mechanisms.

**One physical sound card = one graph-owned block.** In **Srv Routing →
Add → Audio → Sound Device…**, independently select a microphone input
(1/2 channels), speaker output (2/4/6/8 channels), or both on the same
detected ALSA/PulseAudio/PipeWire card. The block displays only the chosen
ports: PCM speaker inputs on the left, microphone outputs on the right.
Physical inputs/outputs are never rig-owned. A saved card is independent of
how many rigs use it; opening either direction still requires PCM cables.
Saved ALSA device IDs retain the legacy `alsa:` prefix and saved
Pulse identifiers remain compatible. The Add/Edit picker now accepts
`alsa://hw:0,0`, `alsa://plughw:1,0`,
`alsa://hw:CARD=USB,DEV=0`, `alsa://sysdefault:CARD=USB`, and
`pulse://alsa_output.pci-...` or `pulse://alsa_input.pci-...`.
Use `pulse://default` or `alsa://default` for backend defaults.
ALSA `hw:0,0` uses numeric card/device indexes; `CARD=USB` uses an ALSA
card ID, usually more robust across hotplug. Pulse/PipeWire expects a
source/sink **name** (see `pactl list short sources` and
`pactl list short sinks`), not an unstable numeric Pulse index. These are
backend selectors, not network URLs. The `://` is parsed locally on the
server and never initiates an HTTP request. Graph loading automatically
fetches that server's RustyAxe inventory. Opening the Add/Edit dialog also
starts a nonblocking remote scan and provides **Refresh Devices**, so
newly installed backends or hotplugged devices populate the microphone and
speaker dropdowns without reopening the dialog. Previously selected device
IDs remain available if temporarily absent. The server distinguishes an
unfinished scan, zero devices and missing optional host-audio modules, and
the picker reports errors/timeouts rather than silently showing an empty list.
The wire operations are authenticated `audio-devices-list` and
`audio-devices-rescan`; a new inventory revision prompts a fresh client
list. Device enumeration itself never enables PCM capture or transmission.

PulseAudio/PipeWire's visible RustyRig PCM clients are named
`rrclient-dsp0`, `rrclient-dsp1`, … or `rrserver-dsp0`,
`rrserver-dsp1`, … based on the owning application's endpoint slot.
The optional Pulse host module no longer advertises generic
`RustyRig host PCM` streams. Virtual client rig sinks/sources use
`rrclient-dspN-rx`, `rrclient-dspN-tx`, and
`rrclient-dspN-rx-internal` so the slot can be identified in
`pactl` and in the graph. Existing saved backend addresses remain accepted;
previously created `rustyrig.vrigN.*` *virtual Pulse devices* are retired
on restart and their external routing references may need updating.
The server currently publishes graph-owned PCM streams rather than
creating its own Pulse null-sink/remap virtual cards; if that changes,
server-created virtual devices should use the matching `rrserver-dspN`
namespace.

Drag an HQ mixer L/R output to any speaker input pin to save a playback
cable. Drag a microphone MONO/L/R output to a rig HQ RX mixer's L/R input
to save a capture cable. A single physical microphone worker may feed
multiple rigs with distinct channels and gains. The source's actual
PCM rate (44.1 or 48 kHz) is registered with the rig mixer, whose existing
bounded input SRC converts when its clock differs. Unified card
metadata uses the existing optional `capture.N` records with a 1-based
`sink_ref` pointing to the underlying speaker endpoint. `capture-edge.N`
and `sink-edge.N` preserve their independent PCM cable identities.
Older version-5 documents are converted in memory without discarding
connections; existing speaker-only records become output-only card blocks.

**Only wired cards open.** Saving or checking a card in device setup does
not implicitly key PTT, play audio, or record audio. Native worker queues
are bounded, and detached/hot-unplugged devices retry while the saved graph
remains intact. Generated physical capture/playback has **no
rig-owned stream at all** (important for exclusive ALSA `hw:` devices).
On graphs with no existing sound-card blocks, enabled older rig-level
generated device settings are translated into card-owned blocks and PCM
cables at startup. This is a non-destructive in-memory migration: use
**Apply Routing** to persist the converted graph. Existing manually
defined cards are authoritative and never implicitly gain new cables.
Explicitly configured custom fwdsp pipelines remain available independently.

Graph-owned speaker cards mix multiple rigs at their physical output
channels. Native playback requires source and sink HQ clock equality
(currently 44.1 or 48 kHz). TX and remote-talker authorization are
unchanged; a capture cable does not grant or trigger transmission.
The legacy fwdsp recording/playback and custom pipeline capabilities
are untouched. Keep using fwdsp for effects, modem/DSP/codecs, and any
explicitly selected GStreamer custom pipeline.

## Hardware discovery through libudev

On Linux, rrserver uses libudev for a read-only startup inventory of USB
devices and sound nodes and monitors add/remove/change for both subsystems.
Events trigger a debounced refresh of the authoritative `rrsdr --list` USB
catalog and `libasound` PCM hints, respectively. A 30-second reconciliation
protects against events missed during boot or service restarts. The server does
not claim or open devices merely to enumerate them. Devuan works normally:
this needs `libudev`, not systemd as PID 1.

Bluetooth audio needs a distinction: libudev can find USB Bluetooth radio
adapters and Linux sound nodes, but Bluetooth A2DP/HFP *audio endpoints*
are dynamically exposed by BlueZ plus PipeWire/PulseAudio or a separate
Bluetooth-to-ALSA bridge such as BlueALSA. The existing Pulse/PipeWire
subscription tracks those endpoints when available; bare ALSA/udev on a
headless host does not automatically expose Bluetooth sound devices.

## Headless ALSA audio backend (initial support)

For servers without a user-session PulseAudio or PipeWire daemon, use the
GStreamer ALSA backend in the same fwdsp worker and 44.1/48 kHz server PCM
mixer. The configuration is:

```ini
[audio]
device-backend=alsa
pipeline-mode=generated
routing.use-engine=true

[rig.rig0]
audio.capture-device=default
audio.playback-device=default
```

The equivalent flat keys are `audio.device-backend=alsa` and
`audio.pipeline-mode=generated`. Per-rig `audio.device-backend` may
override the global backend. `pulse` is still the default.

ALSA device selectors are ALSA PCM names such as `default`, `plughw:1,0`
or a stable card-ID alias; they are **not** PulseAudio names such as
`alsa_input.usb-...`. The server's generated fwdsp recipe uses
`alsasrc`/`alsasink`, maintaining native HQ RX/TX sample boundaries and
the existing 16 kHz codec mix. Install `gstreamer1.0-alsa` (included as an
fwdsp Debian dependency). Check `gst-inspect-1.0 alsasrc alsasink` and
`sudo -u rustyrig aplay -l` when diagnosing access; the service account
also needs read/write access to the selected ALSA device, usually via
the `audio` group or a suitable udev rule.

ALSA uses exclusive hardware access for `hw:` devices. Prefer
`plughw:` or a configured ALSA `dmix`/`dsnoop` PCM for compatible
format/rate behavior and multiple consumers. The generated ALSA path
initially applies to *per-rig physical fwdsp capture/playback workers*.
The server now enumerates ALSA capture/playback PCM hints into the signed
hardware catalog and Srv Routing audio-device list, with live refresh on
kernel sound/USB hotplug. ALSA names are selectable in the per-rig device
picker, but Pulse card profiles and graph-owned multichannel speaker blocks
remain Pulse-oriented; the latter do not yet offer independent shared ALSA
card ownership. Select audio.device-backend=alsa before using ALSA PCM names. Remote
RTL-SDR PCM, which already enters the 16 kHz graph directly, does not need
an ALSA capture device at all.

## Pulse/PipeWire device selection

The client and server use the same dynamically allocated selection catalog:
semicolon-separated configured capture/playback device IDs are deduplicated,
preserve their order, and distinguish primary from secondary endpoints. There
is no fixed 16-sound-card catalog ceiling. A server routing snapshot now
reports selected devices individually as `selected-device` inventory rows,
including their direction and primary status, so more than two choices are
no longer silently omitted from inventory.

**Execution limitation:** rigs without graph-owned or shared physical endpoints
can still use their configured per-rig capture/playback workers. Reporting an extra selected device
does not claim the server has opened or connected it. A later executable graph
extension must register extra server device endpoints, persist independent
cables, and activate their fwdsp workers only when connected, as the client
already does. Server codec fan-out is separate: the existing subscriber-aware
PCM transport can feed multiple codec workers without being tied to the
number of physical sound cards.

Choose **Refresh Devices** to query the selected server's existing
PulseAudio/PipeWire-Pulse enumeration. Right-click a capture or playback
device block to choose a discovered name, the host default, or to inherit
the rig's configured setting. Selected names are persisted by rig UUID.
When a name changes, rrserver rebuilds the affected fwdsp physical worker
with the shared generated Pulse/PipeWire recipe, without replacing its
mixers or negotiated codec hub. The server refuses device changes during
an active transmission. Device reload failure is reported, and rrserver
logs the failure; restarting the server may be necessary to recover.

New installations default to `audio.pipeline-mode=generated`, so no
handwritten GStreamer strings should be necessary to connect default Pulse
devices. Existing installations that explicitly specify
`audio.pipeline-mode=configured` keep their custom fwdsp pipeline mode
unless an admin picks a physical device in the patchbay. Generated physical
audio requires `audio.routing.use-engine=true`.

Device selection names are not a general Pulse module manager: selecting
an endpoint does not export client-local sound devices or grant access to
another server's hardware.

## Saved PCM graph format (development-only v5)

The authoritative graph is stored under the `audio` key in the server's
SQLite `server_routing_graphs` table, with revision checking and audit
events. This development branch accepts **version 5 only**, with no
legacy snapshot conversion. Because everyone is currently on main/HEAD,
older test snapshots must be reset or replaced, not migrated.

```ini
[audio-routing]
version=6
rig_rx_remote_rx=true
rig_rx_serial_rx=true
capture_to_rx=true
tx_playback=true
talkback_to_codec=true
talkback_to_serial=false
capture_monitor=false
aux_to_transport=false
aux_to_playback=false
remote_gain_percent=100
serial_gain_percent=100

[sink.0]
name=alsa_output.example
rate=48000
channels=6
x=1280
y=380

[sink-edge.0]
rig_uuid=8debe6b4-1b35-4101-904d-2e4e853d760b
source_channel=0
sink_index=0
sink_channel=4
gain_percent=100
```

Each `sink.N` is a physical playback node and each `sink-edge.N`
is a real source-to-speaker cable; `source_channel=0/1` selects
an existing rig HQ mixer L/R lane. Multiple cables can feed one
physical speaker and one source can fan out across speakers and cards.
Unconnected speaker channels output silence. Cards with no cables
are not opened. Unknown rig UUIDs, source rate mismatches and
unsupported sink layouts are rejected when the runtime attempts
to provision the graph; validation rejects invalid topology/pins.

The default group applies to rigs without an explicit override.
Per-rig blocks can additionally select capture/playback endpoints and
speaker channels. Layout positions remain part of the saved graph.
The old codec transport and PTT authorization are unchanged.

## Ownership and limitations

Read-only server audio inventory is available to authenticated users. Only
**owner/superadmin** can write PCM routing changes (checked by rrserver).
GTK asks for explicit confirmation; the authoritative validation and
revision checks are in the headless shared model and server admin handler.
Scripts and future TUI/WebUI editors should use the same protocol.

This release is **not** a fully arbitrary DSP graph executor yet. The
physical-device/codec/RX/TX PCM paths listed above are executable, but
internal mixers and SRC blocks still use the server's established topology;
you cannot redirect an arbitrary output into an unrelated input, build
feedback loops, splice in LV2 processing, or link two rigs' devices together
through this snapshot. The editor rejects those connections instead of
displaying a misleading live cable.

The server's general **control graph** remains separately stored and
inert. Its older text editor is available in **Advanced…**, not as a
second pane in the live PCM patchbay. RustyScript timer APIs work in both
hosts, but server timer-to-GPIO/shack-light wiring and generic hardware
control sinks are not yet part of the executable graph. PTT stays protected.

## Native physical speaker channels (first executable slice)

The generated server playback pipeline now accepts discrete physical speaker
layouts of 2, 4, 6 or 8 channels at 44.1/48 kHz. The same headless channel
mapper is available to client and server audio code. Each native-clock
20 ms frame maps existing HQ mixer L/R to selected physical positions,
with silence in unconnected positions; no second resampling is introduced.

The **Srv Routing → Capture** device dialog now also offers **Inherit**,
**Left** and **Right** for stereo capture. A pair of mono rigs configured
against the same Pulse source/rate with opposite channels share one
external fwdsp capture worker and enter separate HQ/16k RX buses. The
`capture_channel=0|1` setting is persisted in each rig's v5 routing
snapshot; edits trigger device reprovisioning without modifying PTT.
The capture-card L/R selection is currently in the dialog rather than
drawn as independently draggable physical-source pins.

The **Srv Routing → Playback** device dialog now stages a device, physical
channel width and L/R channel pins in the same revision-checked SQLite graph.
Those saved choices override rig configuration, and a channel-layout edit
reprovisions the physical fwdsp worker after Apply Routing. For headless
configuration or initial defaults, the same settings can be supplied in
each rig's existing configuration:

```ini
[rig:rig0]
audio.pipeline-mode=generated
audio.playback-device=alsa_output.example
audio.playback-channels=6
audio.playback-left-channel=0
audio.playback-right-channel=1

[rig:rig1]
audio.pipeline-mode=generated
audio.playback-device=alsa_output.example
audio.playback-channels=6
audio.playback-left-channel=4
audio.playback-right-channel=5
```

The client primary playback worker accepts the analogous global settings
`audio.playback-channels`, `audio.playback-left-channel`, and
`audio.playback-right-channel` when `audio.pipeline-mode=generated`.
Both client and server pass native interleaved surround PCM to fwdsp,
preserving the explicit positions instead of forcing a stereo fallback.

Channel indexes are **zero-based** and follow canonical GStreamer positions:
stereo 0=FL, 1=FR; 4-channel 0=FL, 1=FR, 2=RL, 3=RR;
6-channel 0=FL, 1=FR, 2=FC, 3=LFE, 4=RL, 5=RR;
8-channel adds 6=SL and 7=SR. The same Pulse/PipeWire sink can receive
multiple independent rig playback streams with different channel placement,
subject to its advertised hardware profile and server-side device access.
The server rejects invalid channel assignments instead of misinterpreting
surround data as stereo. Changing these rig settings requires reprovisioning
the corresponding physical fwdsp endpoint (restart rrserver for now).

The patchbay now has independent playback-card blocks and executable
HQ L/R → physical channel cables. The remaining work is generalized
arbitrary audio-graph sources (including SDRs without per-rig HQ mixers),
mixed-rate source conversion, capture-side graph-owned devices and complete
retirement of the legacy per-rig playback path. Card profile selection still
does not by itself create a PCM cable.
Verify actual channel mapping with a physical surround-capable sink, since
the headless unit tests cannot validate Pulse/PipeWire hardware placement.

## Local verification

```sh
bash rrserver/tests/test_audio_routing.sh
bash rrserver/tests/test_audio_engine_host.sh
bash rrserver/tests/test_serial_tunnel.sh
bash rrclient/tests/test_gtk_server_routing.sh
make -j"$(nproc)"
```

These tests exercise the validated per-rig snapshot, gains, PCM engine and
single-canvas GTK state; final integration also requires running rrserver
with accessible Pulse/PipeWire devices and a permitted admin account.

## RTL-SDR hardware discovery

The **Add → Devices → RTL-SDR…** item in Server Routing asks the selected server to enumerate
its locally attached RTL2832-compatible USB receivers through `rrsdr --list`.
The worker prints a tab-separated device index, USB serial, manufacturer and
product name without opening the radio, starting IQ capture, or changing tune.
Results are returned via the dedicated authenticated
`sdr.devices-list` operation with `sdr.result` inventory replies (rather
than chat/admin messages). Configuration uses `sdr.config-list`,
`sdr.configure` and `sdr.remove`. The GTK dialog filters results to
the selected server (never to client-local USB devices). Discovery requires
server admin privilege. Configure `sdr.rrsdr.path` if `rrsdr` is not installed in
the server's executable search path.

Use **Add → Devices → RTL-SDR…** to discover attached devices and open the server-side
receiver configuration form. Choose the USB serial, receiver name, destination
rig (for a shared PCM graph), hardware center frequency in Hz, slice frequency
in Hz, demodulation (AM/NFM), PPM and tuner gain. Owner/superadmin may save.
The worker config lives in the persistent configuration SQLite store when
`core.dynamic-config=true`, and in the temporary RAM store when disabled.

The server spawns one independent `rrsdr` child for each provisioned USB
serial (currently one configured audio slice per device). Each worker owns
the SDR USB capture and a private Unix `SOCK_SEQPACKET` socket, starts the
requested slice, and produces 16 kHz mono signed PCM. If the child exits,
the server reaps it and retries after a bounded delay. Reconfiguring a
receiver stops and replaces only its child, not `rrserver` or Hamlib.

Refresh Server Routing to see the source as `rig0.sdr.NAME`. This is an
**RX-only source** with one `PCM_OUT` pin and no input, PTT or CAT
capabilities. Connect its output to the network RX mixer or HQ playback
using the usual patchbay cables, then **Apply Routing** to save those cables.
Cables may be staged while the USB source is offline; the receiver appears
as a stale RX block until its worker reconnects. The default new receiver
form is set to 146.520 MHz NFM only as a convenient example; choose the
actual frequency you intend to receive.
A configured worker does not automatically transmit or create implicit
audio connections. The existing 16k-to-HQ SRC runs once when required.

Use **SDR Status…** to inspect configured workers and their reception state
(`Receiving`, `Connecting`, `Offline`), or remove a receiver. Removal
stops its child and deletes its SQLite configuration; old graph cable
settings for its name may be cleared separately in the routing editor.

For source-tree testing on an RTL-SDR-equipped server:

```sh
make -j"$(nproc)"
bin/rrsdr --list
```

The default binary lookup uses `bin/rrsdr` if executable in the working
source tree, otherwise `rrsdr` from the server's PATH. Set
`sdr.rrsdr.path` to an absolute path on installed systems if necessary.
The RTL-SDR build requires the librtlsdr and liquid-dsp development
libraries; the server can run without SDR hardware. Current slicer modes
are AM and NFM, with slice tuning within 1 MHz of hardware center.
This milestone does not yet implement multiple simultaneous slices from a
single USB device or cluster-wide exposure of the device.

## Local SDR operation without rrserver

Client-local USB hardware is owned by `rrsdr`, **not** `rrbridge`. The
latter remains responsible for remote receiver protocols (KiwiSDR,
OpenWebRX, etc.). Client and server use the same `rrsdr` hardware owner,
complex I/Q acquisition format and independent DDC slicer implementation.

The GTK/TUI client's native `/sdr` commands operate without a connected
server. They start exactly **one** USB acquisition worker, then add up to
eight independent DDC consumers to that worker's private Unix
`SOCK_SEQPACKET` socket:

```text
/sdr start 77771111153705700 146500000
/sdr slice simplex 146520000 NFM
/sdr slice repeater 146580000 NFM
/sdr status
/sdr tune simplex 146550000 NFM
/sdr remove repeater
/sdr close
```

A single-command shortcut creates the worker and slice `0`:

```text
/sdr open 77771111153705700 146500000 146520000 NFM
```

Each slice registers its own named 16 kHz mono PCM source,
`local.sdr.simplex` etc., with the ordinary client audio graph.
Configure playback/mixer cables through Routing; the USB reader does not
autoconnect to a transmitter, media transport or physical PTT.
The hardware owner must run under a user with appropriate udev permissions.

The typed graph model now separates `IQ_U8` (2.4 MS/s complex I/Q),
`VFO_HZ` (frequency control), and `PCM_S16LE` (16 kHz audio).
The rig backend exposes `VFO_OUT` separately from its tunable `FREQ`
input, with per-slicer `VFO_IN` control modeled in the shared SDR
graph. Hardware center frequency is shared; each slicer DDC has an
independent frequency within the approximately +/-1 MHz passband.
**Live editor wiring from a rig/virtual-rig VFO_OUT into slicer VFO_IN
remains to be integrated with the control executor**; for now
`/sdr tune` drives the same per-slicer control endpoint directly.
Do not confuse the descriptive control pins with active frequency wiring.

Run `bash rrsdr/tests/test_graph.sh` to exercise independent IQ
fanout and PCM demodulation without physical RTL-SDR hardware.

## Graph layout persistence and portable snapshots

**Srv Routing** stores individual rig, named modem/RTL-SDR worker and physical
sink coordinates in the same versioned v6 PCM routing document as its cables
and gain/state. A worker's `[modem.N]` record can contain optional paired
`x`/`y` coordinates. The parser rejects missing partners, nonfinite values
or positions outside the 0–100000 canvas range. `inherit_routing=true`
denotes a layout-only record; explicit PCM overrides retain their own state. An authenticated owner/superadmin can drag blocks and select
**Apply Routing** to commit the new revision to server SQLite (when
`core.dynamic-config=true`). Another administrator opening the graph sees
those saved coordinates. The editor never writes graph coordinates into a
client-local UI database. When the server is file-managed, Apply is temporary;
use `audio.routing.file` for durable boot-time configuration.

The Srv Routing toolbar now has **Export…** and **Import…**. Export captures
the staged v6 PCM document, including positions, devices and links. Import
validates and stages the document locally; it does not execute arbitrary
scripts, connect cables or modify the server until the user explicitly chooses
**Apply Routing**, confirms the privileged operation and passes the revision
check. A mismatched or invalid snapshot leaves the current graph unchanged.

The portable `.rrs` file is a restricted, declarative RustyScript-style
`patchbay.snapshot("server-audio", "BASE64")` container. The encoded payload
is the existing validated v5 graph document. This is **not yet a callable
RustyScript runtime API**: importing strictly parses this one data statement
rather than executing a script. This first format preserves all current graph
properties without inventing an executable graph language.

**Client Routing** exposes **Export Layout…** and **Import Layout…** beside
the existing graph profile selector. It saves each displayed block's stable
ID and X/Y coordinate in `client-audio-layout` snapshots; importing matches
existing nodes by ID and persists their positions in client SQLite, without
rewiring the running audio pipeline. Unmatched devices are ignored. Local
control-graph snapshots have corresponding full Export/Import controls in
the Advanced editor, using the same safe file wrapper. A complete live client
audio topology importer (connections, modem/soundcard provisioning and
validation) is a separate outstanding step; layout-only imports are clearly
named to avoid implying otherwise.

Snapshot kinds are intentionally not interchangeable: a client audio layout
cannot replace the server's active PCM graph, and a server snapshot cannot
silently change local audio device selection.

### Annotation tools and locking

Client Routing and Srv Routing share the canvas annotation tools: select,
pencil, divider, rectangle, text note, section, eraser, stroke color and width.
Right-click either routing toolbar and use **Show Annotation Tools** to toggle
just the annotation controls. Hiding them locks annotation mouse/keyboard
editing while continuing to draw existing annotations. Normal block selection,
movement and cable editing remain active. Reopening the tools unlocks annotation
editing. Each toolbar's visibility preference is saved independently.

Srv Routing annotations are currently cached in the **client database**, keyed
by the selected server profile. This lets the annotation layer survive local
restarts and server switching without changing the live PCM graph, but it does
**not yet synchronize annotations between administrators or store them in
the rrserver database**. Server-owned layout coordinates and PCM wiring still
persist through Apply Routing as documented above.

### Workspace limits while dragging

Block drags in both Client Routing and Srv Routing automatically pan the
viewport near its edges (48-pixel activation zone, up to 18 pixels of
movement per pointer event). The drag boundary is frozen at pointer-down
from the occupied graph extents plus 220 logical units of working margin;
it is not repeatedly extended by moving the dragged block. A group moves
as a unit without individual blocks being compressed at the boundary.
Normal client background panning is bounded to the occupied graph plus
margin as well. Releasing the mouse restores the server canvas's normal
occupied-content size. This prevents accidental drags hundreds of screens
away while leaving room to arrange new blocks next to the graph.
