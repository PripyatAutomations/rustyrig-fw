# Server-owned routing

**Srv Routing** uses one interactive, scrollable GTK patchbay canvas instead
of the old stacked diagrams, checkboxes and source-text editor. It uses the
same GTK graph renderer, typed socket geometry and hit-test toolkit as the
client Routing editor. Block positions, supported PCM connections, levels,
and device names are staged locally and committed to the selected rrserver
through the existing authenticated, revision-checked admin API.

The server—not the client—owns all DSP, PCM worker, routing and authorization
state. Saving a graph **does not** grant PTT, change CAT permissions or permit
an unauthorized talker to transmit.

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
encoder fan-out, decoded PCM and worker lifecycles. The two codec blocks
expose those **existing** runtime boundaries; they do not spawn new codec
managers. TX PCM is accepted only after the server's existing talker/PTT
arbitration. Connections never assert PTT on their own.

The server enumerates named `modem.<name>` PCM endpoints for each
configured worker; its existing `ttyMODEM` data/control connection remains
separate. The present version-4 server snapshot uses a per-rig
`aux_to_transport` connection for worker audio output. **It currently
aggregates all configured modem workers on that rig**, rather than
persisting a different live cable for each named worker. The individual
identities and typed pins are now available for moving this to true
per-instance graph wiring.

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

Rig blocks show CAT/VFO/mode/PTT/COS controls separately from audio. Physical
capture/playback, the 16 kHz and HQ mixers, gain stages, resamplers and
codec endpoints appear as separate movable blocks. Supported PCM cables can
be added by dragging an output to an input, removed by Ctrl-dragging the
same connection, or toggled with a block's right-click menu. Double-click a
gain block to edit its level. Moving blocks preserves their positions on
Save. Pin/connection validity is checked server-side independently of GTK.

## Physical cards and remote mode selection

The **Devices** button opens a server-side libpulse chooser in the same
routing tab, without a new toolbar row. The server reports physical Pulse
cards, discovered card profiles, sources, sinks, channel counts and current
channel maps. Inputs and outputs on the same card are grouped under one
checkbox and a profile dropdown. The selection does not create a PCM
subscription. An owner may save choices remotely through the audited
`audio-card-configure` command; the owning server persists them in the
`server_audio_cards` SQLite table. Profiles are applied on restart before
the sound-card fwdsp workers are opened. Changes are deferred until restart
to avoid disrupting active capture/playback unexpectedly.

Saved card selections are published as **read-only audio-card services** in
the normal signed node/cluster catalog. Any administrator can query *all*
currently discovered devices on the owning node through `audio-devices-list`
even if not yet selected. Catalog presence neither shares PCM nor bypasses
the normal authenticated room/subscription mechanisms.

**Current execution limit:** additional server cards are cataloged and
persisted, but not yet instantiated as independent graph-owned fwdsp
capture/playback workers. The server still runs the old per-rig primary
physical pair, and the shared live mixer and generated GStreamer playback
recipe remain stereo. Multichannel pin/channel mapping and arbitrary
cross-rig wiring will require the corresponding runtime change before a
5.1/7.1 card can carry multiple independently selected SDR programs.
Do not confuse the newly reported hardware channel map with an executable
graph cable.

## Pulse/PipeWire device selection

The client and server use the same dynamically allocated selection catalog:
semicolon-separated configured capture/playback device IDs are deduplicated,
preserve their order, and distinguish primary from secondary endpoints. There
is no fixed 16-sound-card catalog ceiling. A server routing snapshot now
reports selected devices individually as `selected-device` inventory rows,
including their direction and primary status, so more than two choices are
no longer silently omitted from inventory.

**Execution limitation:** rrserver currently still opens one primary capture
and one primary playback worker per rig. Reporting an extra selected device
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

## Versioned snapshot and compatibility

The server persists the live graph under the `audio` key in its SQLite
`server_routing_graphs` table. A revision conflict fails rather than
silently overwriting another administrator's work. Every successful change
is audited.

Example version-3 snapshot:

```ini
[audio-routing]
version=3
rig_rx_remote_rx=true
rig_rx_serial_rx=true
capture_to_rx=true
tx_playback=true
remote_gain_percent=100
serial_gain_percent=100

[rig.8debe6b4-1b35-4101-904d-2e4e853d760b]
rig_rx_remote_rx=true
rig_rx_serial_rx=false
capture_to_rx=true
tx_playback=false
remote_gain_percent=80
serial_gain_percent=100
capture_device=default
playback_device=default
x0=40
y0=220
```

The default group applies to rigs without an explicit override. Each
`[rig.<uuid>]` group overrides all four route switches, both gains and may
include a selected capture/playback name plus saved visual positions
(`x0/y0` through `x13/y13`). UUIDs and keys are validated; malformed or
unknown connections, invalid gains, and unsupported PTT/TX-control edges
are rejected. The old version-1/version-2 two-branch snapshots remain
readable and are upgraded to version 3 on the next save, retaining their
RX remote/serial choices and gain values.

The server loads its saved snapshot **before** starting fwdsp physical
workers. Without a saved snapshot, `audio.routing.auto=true` enables the
default RX/capture/talkback paths. An explicit saved graph always wins.
If graph recovery fails, the server logs the error without overwriting
the saved snapshot.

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

This is **not yet** the complete arbitrary PCM patchbay: separate graph-owned
sound-card blocks, unrestricted drag-wired source-to-physical-channel edges,
and routing arbitrary SDRs to those cards still need implementation.
The currently executable edges map the existing per-rig HQ playback mixer's
L/R outputs to distinct physical speaker pins. A single Pulse sink may be
shared by independent rigs using different pins. Selected card profiles
persist, but a profile alone does not create a new executable device node.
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
