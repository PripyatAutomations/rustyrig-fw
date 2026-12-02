# Remote modem decoder event subscriptions

Server-owned external modem workers produce complete LF-terminated decode
records on their existing stdout channel (also available as serial bytes).
The decoder subscription protocol uses authenticated RustyRig WebSocket JSON
messages with `msg.type = "modem"`; it does **not** open a serial port,
attach a PTY, allow worker commands, or create TX/PTT permissions.

## Commands

A client sends `{"msg.type":"modem","modem.cmd":"list"}`.
The server responds with one `available` record per permitted modem
(`modem.port`, `modem.rig`, `modem.engine`) and a final `list-end`.
To receive a specific worker, send `modem.cmd=subscribe` and
`modem.port=ttyMODEM0`; successful subscription responds with
`modem.cmd=subscribed`. Unsubscribe uses `modem.cmd=unsubscribe` and
receives `unsubscribed`.

Permission checks reuse the server's `serial` or
`serial.<export-name>` privilege, including password-expiration checks.
Unauthorized workers are omitted from lists and denied subscriptions.
Subscription rights are rechecked on each emitted event; disconnect
releases all listener references. Each worker has up to 16 concurrent
subscribers. The serial tunnel retains its own exclusive owner independently.

## Event envelope

An event message includes:

- `modem.cmd = "event"`
- `modem.port`: worker export identity on this server
- `modem.rig`: associated rig alias
- `modem.engine`: `wefax`, `sstv`, `ft8`, `psk`, `olivia`, or `unknown`
- `modem.seq`: monotonic per-worker event sequence (uint32)
- `modem.line`: one complete worker output record, without CR/LF

The client keys each subscribed stream by its **connection and port**,
not merely by a potentially duplicated `ttyMODEM0` name. Remote UI
slots are separate from the eight local modem worker slots, with up to 32
simultaneous remote decoder slots in the native GTK client. On login, the
native client lists and automatically subscribes to its permitted workers;
a tab is created on first decode. Remote tabs are RX-only and show their
server/worker source. Disconnect removes their state and closes the tabs.

WEFAX records (`WEFAX_BEGIN`, `WEFAX_LINE`, `WEFAX_END`) are rendered
progressively through the same GTK image path as local WEFAX. A sequence
gap aborts the current chart; subsequent `WEFAX_LINE` fragments are
ignored until a new `WEFAX_BEGIN`. Other decoder text is retained across
gaps and the client logs the discontinuity. Source process restarts do
not implicitly authorize a transmission.

Worker output is assembled across separate worker IPC/serial reads before
network delivery. Bounded buffers drop malformed or overlong lines.
A congested subscriber is skipped when its outgoing queue exceeds 64 KiB,
so a slow client cannot stall the RF/worker loop. There is currently no
replay or backfill after a sequence gap.

## Limitations

This is a **generic decoded-record transport**, not yet a typed binary image
protocol. The worker's WEFAX pixels remain hex-encoded within their
bounded scanline records. `SSTV_IMAGE` contains a host-local filename and
is **not forwarded as a usable remote image**. SSTV should migrate to
chunked image/pixel records, and live SSTV decode remains unverified.
Remote FT8/Olivia/PSK text may use the same envelope, without granting a
local TX composer. No automatic media-route or rig-room access is created:
workers still require configured PCM inputs.

Test commands (after building the project):

```sh
bash rrserver/tests/test_serial_tunnel.sh
bash rrclient/tests/test_sercom.sh
make -C modems test-wefax
```

The server serial tunnel test includes synthetic split-line WEFAX events,
permission denial/revocation and re-subscription. The client serial test
covers remote decoder slot separation across simultaneous server
connections and decoder cleanup on disconnect. These tests are not a
substitute for a live receiver-to-GTK integration test.
