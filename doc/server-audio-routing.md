# Server-owned audio routing

The **Srv Routing** tab is a remote editor. Neither GTK nor the client's
local Routing graph owns or executes these routes. The selected `rrserver`
stores and restores its independent graph in its SQLite master database.

## Phase 1: server-side receiver PCM distribution

The server's audio hub already receives radio RX PCM. The first executable
server patchbay exposes that existing source and two supported destinations:

- `rig.rx` -> `remote.rx`: encoded audio for subscribed remote listeners
- `rig.rx` -> `serial.rx`: local serial decoder/TNC PCM feed

The diagram in Srv Routing is a visualization of the server's persisted
versioned policy, not a local audio graph. Both edges default enabled.
The server applies edits atomically, reads the active policy on PCM arrival,
and restores the last saved snapshot before starting capture endpoints.

The on-wire snapshot uses a validated GLib keyfile:

```ini
[audio-routing]
version=1
rig_rx_remote_rx=true
rig_rx_serial_rx=true
```

Only these two keys are permitted in this phase. Invalid or unexpected
keys are rejected; no submitted graph can connect TX, PTT, COS, or hardware
outputs. This is intentionally limited, not equivalent yet to the full
local audio patchbay.

## Privilege and safety

- Authenticated admins can **read** the server graph.
- Only **owner** and **superadmin** can save it, enforced at the server
  after the request arrives. Client controls are not trusted authorization.
- The client must explicitly confirm a change, including its target and
  likely impact. The reusable frontend-independent consent policy lives in
  `librustyui/confirm.h`; the GTK modal is `gtk.confirm.c`.
- Confirmation is **not** escalation and never grants a privilege. Future
  sudo-like credential verification should issue a scoped, expiring
  server-side authorization token, not remember a local "elevated" flag.
- A revision-checked save rejects stale changes rather than overwriting
  another administrator's edits. Changes are auditable on the server.
- Scripts and future web/TUI editors must use the same authenticated
  server route API, not copy server graphs into the local client.

## Extension path

Expand the **server-owned** descriptors and executable graph to include
16 kHz and HQ PCM buses, native mixers, resamplers, LV2, radio audio
capture/sink devices, serial audio, and eventually supervised control/PTT
pins. Client-side Srv Routing should render the server's published
descriptors and send explicit graph edit requests; it should not simulate
the server's device inventory.

The server needs validated rate negotiation, a single SRC per path, an
atomic staging/commit protocol and enforced PTT arbitration before
unrestricted connections may be accepted. A future "record macro" feature
should record successful server core operations, never UI clicks.

## Shared implementation and global catalog

The PCM routing model and its descriptors now live in
`rrclient/audio.route.model.c` with the public
`inc/rrclient/audio.route.model.h` API, compiled into **both** rrserver and
rrclient. The server wrapper is deliberately thin: it holds the atomic live
snapshot and SQLite persistence, while the editor parses snapshots with the
same model functions as the server. This avoids a separate GUI interpretation
of version numbers, gain ranges or allowed graph edges.

Every authenticated user may inspect the **Server Audio Routing** and
**Server Pipelines** branches in the normal object inventory. The audio branch
includes graph blocks and typed pins; the pipeline branch includes running
fwdsp workers with counters. Neither allows mutations. Direct audio graph
reads and pipeline inventory reads are likewise allowed without an admin
role; writes remain owner/superadmin-only and server-enforced.
