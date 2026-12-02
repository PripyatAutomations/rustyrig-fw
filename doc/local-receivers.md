# Direct local KiwiSDR in rrclient (initial implementation)

The GTK Receiver Directory now offers **Connect locally** alongside the existing server-backed Connect button. This launches the installed `rrbridge` host with the same `rrbridge-kiwi.so` driver used by rrserver. No RustyRig server, account, room, WebSocket relay, or RTP negotiation is required.

Local PCM travels over a UNIX `SOCK_SEQPACKET` socket, is resampled through fwdsp to the client's 16 kHz RX clock, and enters the existing audio mixer under `local.kiwi.rx`. The stream is visible in RX Routing with L/R/S/M output controls. Successful device availability updates the Receiver Directory's persistent last-connected history.

**GTK controls:** Connect locally / Disconnect local; Tune local (frequency in Hz, USB/LSB/AM/CW); normal RX Routing for audio placement. HTTP and HTTPS directory URLs select the Kiwi bridge's WS or WSS connection respectively. An omitted URL port uses 80 (HTTP) or 443 (HTTPS), not the direct Kiwi receiver default 8073.

**Initial Kiwi frequency:** Newly connected local KiwiSDR VFOs reuse the most
recent frequency successfully tuned through the Kiwi plugin, regardless of
which Kiwi receiver was used. This single plugin preference is persisted in
`client.db` as `sdr.plugin.kiwi.last_frequency_hz`. No per-receiver tuning
history is written to disk. Reconnecting a receiver *during the same client
session* restores that receiver's last observed frequency and mode and any Kiwi
control adjustments sent by the client (AGC, gain, squelch, noise blanker,
etc.). This reconnection state is ephemeral: it is not a receiver-by-receiver
configuration database. An rrbridge network retry preserves the child driver's
current settings independently. A genuinely new receiver uses the shared
plugin-wide last-tuned frequency. Until a successful tune is recorded, the initial
frequency is 7.100 MHz instead of the former 14.074 MHz default. A rejected
tune does not overwrite the preference. This affects client-hosted Kiwi
bridges, not hardware rig VFOs.

**Install:** rrclient needs `rrbridge` on PATH (or `./bin/rrbridge` from a source checkout) and the driver module in `/usr/lib/rustyrig/modules/rrbridge`. The local process uses an ephemeral configuration file; it does not edit the rrserver configuration.

**Current limitations:** The first implementation hosts one local SDR at a time, and does not yet register a full local VFO/resource in Explorer or expose a standalone TUI command. A child process supplies PCM while the GTK event loop polls its bounded IPC sockets; further work should move the PCM drain off the GUI thread. It does not implicitly publish the local receiver into the mesh. The existing server-backed SDR path is unchanged.

**Validation needed:** Full client build; Kiwi direct and proxy endpoint tests; TLS/proxy handshake, switch/local disconnect/restart, RX routing changes, clean process reaping, audio starvation under catalog/UI load.

## Transient Kiwi disconnections

The Kiwi SND WebSocket retries until the user explicitly disconnects. Backoff
starts at one second and doubles up to 64 seconds, resetting after a successful
online recovery. W/F spectrum has its own retry policy and cannot stop audio.
While the worker is connecting or retrying, the receiver remains in the
**Connected SDRs** directory group with a yellow background and
**Pending connection…** or **Pending reconnect…** state. Cancelling/disconnecting
the receiver stops its helper and its retries.

## GTK digit VFO editing

Holding a frequency digit for at least 650 ms, double-clicking it, pressing
Delete, or typing zero clears that digit **and all less significant digits**
in a single change. Example: clearing the 100 kHz position in
`14.072.860` yields `14.000.000`. Ordinary +/- buttons, wheel stepping and
nonzero digit entry are unchanged.

## Standalone receiver directory and server forwarding policy

The directory can open without any rrserver connection. It immediately displays
the last persisted SQLite catalog and, after the one-hour freshness interval,
refreshes from the configured `receiver-directory.url` HTTPS mirror. If the
mirror fails, the existing cache remains visible. A newly imported server
snapshot also replaces the active catalog and is saved for later offline use.

The **Favorites only** filter defaults off. Favorites and marks are stored by
canonical receiver URL in persistent client.db, independently of provider catalog
refreshes and cache deletion. The right-click **Mark** menu sets Unreachable, Restricted, Good,
or Clear Mark; Clear Mark deletes the local override.

**Connect** defaults to a local `rrbridge`. The **Proxy rrbridge?** checkbox
defaults off; selecting it uses the rrserver-backed room flow, which can share
one upstream receiver among multiple clients. The server setting
`bridge.proxy-enabled=true` (default) allows this; setting it to `false`
refuses new server-side SDR bridge requests. Local direct connections are
unaffected.

## Client-owned multi-receiver room: &local-sdr

The local bridge RX stream is now identified by room `&local-sdr`
in the audio routing model. This is a client-owned logical room, NOT an
rrserver channel/JOIN, and it must not be stored in the per-server
`rrclient_rooms_context` (the latter swaps on connection selection).

Next integration steps:

- Introduce a persistent client-local room/resource registry with stable
  receiver IDs and independent bindings for VFO A, B, C... Each bridge
  instance owns one RX-only VFO with its own audio stream and optional
  spectrum source. A multi-receiver room is a group, not a shared-LO rig.
- Replace the current singleton global `create_vfo_box()` state with
  per-instance bindings (room ID + VFO ID + adapter). Share the existing
  GTK layout and controls; tuning dispatch must use the binding, not
  `ws_conn` or the selected chat tab.
- Make `&local-sdr` available in client room navigation and Explorer
  independent of any rrserver session. Its VFO windows may coexist with
  remote-rig windows and each may retain its own selection.
- Route each SDR's PCM stream separately into the RX mixer, exposing
  `S/L/R/M` routing per receiver. Do not mix sources upstream or create
  a fake shared CAT rig.
- Move the optional RF strip/waterfall to the reusable VFO panel body
  once the shared widget is instance-safe. Remove the temporary local
  frequency/mode/Tune widgets afterward.

**Status:** The audio room label is migrated. The rest is architecture
work, not yet implemented: local Kiwi still has one bridge instance and
the temporary dedicated local tuning panel.
