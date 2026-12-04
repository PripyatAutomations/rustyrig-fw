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
- `modem.engine`: `wefax`, `sstv`, `hell`, `ft8`, `psk`, `olivia`, `aprs`, `multimon`, `rtty`, `mfsk`, `navtex`, `amtor`, `contestia`, `domino`, or `unknown`
- `modem.seq`: monotonic per-worker event sequence (uint32)
- `modem.line`: one complete worker output record, without CR/LF

The client keys each subscribed stream by its **connection and port**,
not merely by a potentially duplicated `ttyMODEM0` name. Remote UI
slots are separate from the eight local modem worker slots, with up to 32
simultaneous remote decoder slots in the native GTK client. On login, the
native client lists and automatically subscribes to its permitted workers;
a tab is created on first decode. Remote tabs are RX-only and show their
server/worker source. Disconnect removes their state and closes the tabs.

WEFAX records (`WEFAX_BEGIN`, `WEFAX_LINE`, `WEFAX_END`) and SSTV RGB
records (`SSTV_BEGIN`, `SSTV_LINE`, `SSTV_END`) render through the shared
GTK image row/scrollback component. SSTV emits up to 32 RGB pixels in each
bounded packet (192 hex digits), with no need for a shared filesystem.
Both formats reset the current incomplete image on sequence gaps. A sequence
gap aborts the current chart; subsequent `WEFAX_LINE` fragments are
ignored until a new `WEFAX_BEGIN`. RTTY output uses bounded JSON records (`rtty.decode`) with ITA2 text,
`mode`, `baud`, `mark_hz`, `shift_hz`, and `reverse`; only RX audio is
accepted, and RTTY has no PTT or TX audio pins. The client publishes these
records through its normal `modem.decode` event and local/remote Terminal.

FeldHell emits `HELL_BEGIN id 700 14 center_hz`, then individual
`HELL_COLUMN id x 28-hex-digits` records containing grayscale top-to-bottom
pixels. `HELL_END id` closes the ticker page. The GTK decoder renders those
events in the same image scrollback used by SSTV/WEFAX; it does **not**
fabricate OCR text, callsigns, or `modem.decode` messages from raw pixels.
The event stream fits the server's bounded newline transport and works for
remote subscriptions without shared image files.

MFSK16 text events use bounded JSON records (`mfsk.decode`) with
`mode=MFSK16`, selected audio `center_hz`, `reverse`, and recovered
MFSK Varicode `text`. The worker also reports the actual tracking
state in `locked` (boolean), `afc_hz` (signed correction in Hz),
`tuned_center_hz`, and `timing_adjust_samples` (the previous
early/late symbol-boundary adjustment, in input-clock samples).
These keys are copied into local/remote `modem.decode` and watched
callsign events without altering worker JSON. GTK displays AFC and
timing correction alongside decoded text; the TUI shows decoded text
without dumping raw JSON. Neither output grants TX or PTT privileges.

The worker now acquires known MFSK16 preambles within ±60 Hz and
tracks modest clock and frequency drift; this is verified by synthetic
audio and burst reacquisition tests at 16/44.1/48 kHz. It is **not**
yet validated on live RF or on fldigi-captured external signals,
and cannot acquire arbitrary message text without a preamble.

MFSK32 and MFSK64 use the same `mfsk.decode` JSON field schema
as MFSK16, but report `mode=MFSK32` or `mode=MFSK64`.
These higher baud modes are validated on independently generated
audio; their dedicated live AFC/timing recovery remains unfinished.

DominoEX `domino.decode` records expose mode (`DOMINOEX5/11/16/22`),
`center_hz`, `reverse`, `locked`, `sync_quality` and real
decoded `text`. The native RX worker is GPL-3+-isolated due to
the fldigi nibble Varicode reference table; TX/PTT is unavailable.

AMTOR-B `amtor.decode` records contain real generic CCIR 476
FEC-decoded `text`, `mode=AMTOR-B`, and cumulative
`repaired` count. Unlike NAVTEX, this engine does not require
`ZCZC`/station or `NNNN` message markers. It uses the same
binary `rrmodem-navtex` but appears separately as `amtor`
in the server inventory and Router/Modem Manager; only RX is
supported. AMTOR-A ARQ is not yet implemented.

NAVTEX `navtex.decode` records contain `mode=SITOR-B`,
`station` (station ID), `subject` (message class), two-digit
`serial`, `complete` (end marker observed), `repaired` (count of
repeated-code FEC repairs), and recovered bulletin `text`. They are
sent to the Terminal and `modem.decode` scripts but never used to
fabricate amateur callsign/geographic spots. The initial worker's
phasing search requires ALPHA/REP preambles and aligned bit timing.

Contestia `contestia.decode` records include actual six-bit
Contestia-decoded `text`, selected `mode` (such as `8/250`),
`tones`, `bandwidth_hz`, `snr`, and `frequency_offset_hz`.
Both new engines are RX-only and have no FD5/PTT permission. Contestia
uses the isolated GPL-3+ Jalocha DSP module.

multimon-ng output uses bounded JSON records (`multimon.decode`) with a
`mode` field naming the demodulator and a sanitized `text` field. The
client's `modem.decode` event includes this mode without granting TX.
Other decoder text is retained across
gaps and the client logs the discontinuity. Source process restarts do
not implicitly authorize a transmission.

Worker output is assembled across separate worker IPC/serial reads before
network delivery. Bounded buffers drop malformed or overlong lines.
A congested subscriber is skipped when its outgoing queue exceeds 2 MiB,
so a slow client cannot stall the RF/worker loop. There is currently no
replay or backfill after a sequence gap.

## Limitations

This is a **generic decoded-record transport**, not yet a typed binary image
protocol. WEFAX grayscale and SSTV RGB pixels remain hex-encoded in bounded text
records rather than using a typed binary pixel payload. The former
`SSTV_IMAGE` local-file output has been replaced by transportable RGB
scanline records. A local PPM is optional (`RR_SSTV_ARCHIVE=1`). The current
SSTV DSP still decodes a full image before publishing rows; incremental
transport is implemented, but true scanline-live DSP and over-the-air
verification are outstanding.
Remote FT8/Olivia/PSK text may use the same envelope, without granting a
local TX composer. No automatic media-route or rig-room access is created:
workers still require configured PCM inputs.

Test commands (after building the project):

```sh
bash rrserver/tests/test_serial_tunnel.sh
bash rrclient/tests/test_sercom.sh
make -C modems test-wefax
make -C modems test-hell
make -C modems test-navtex
make -C modems test-contestia
make -C modems WITH_SSTV=yes test-sstv
```

The server serial tunnel test includes synthetic split-line WEFAX events,
permission denial/revocation and re-subscription. The client serial test
covers remote decoder slot separation across simultaneous server
connections, SSTV/WFAX event gaps, and decoder cleanup on disconnect.
The optional SSTV roundtrip test verifies reconstructed RGB pixels against
an optional PPM archive. These tests are not a
substitute for a live receiver-to-GTK integration test.
