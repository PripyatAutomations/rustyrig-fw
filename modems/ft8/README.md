# RustyRig FT8 and FT4 receive-only workers

An external executable using [kgoba/ft8_lib](https://github.com/kgoba/ft8_lib)
(MIT licensed). It is deliberately **not** linked into rrserver.

## Build (optional)

```sh
git submodule update --init ext/ft8_lib
make -C modems/ft8 FT8_LIB=../../ext/ft8_lib
```

The standard modem build includes FT8 together with PSK and Olivia.\nDebian build (with components.modems=true in the selected profile (or WITH_MODEMS=yes)):
`dpkg-buildpackage -b -us -uc`.
The `rustyrig-modems` package installs the worker to
`/usr/libexec/rustyrig/modems/rrmodem-ft8`. Upstream ft8_lib builds with
its normal Makefile, not CMake. It creates both `rrmodem-ft8` and `rrmodem-ft4` RX-only worker executables.\n The FT8/FT4
worker can be copied to a known absolute path or launched from your build
tree. Do not launch through an untrusted shell.

## Worker interface

- Child fd 0: line-oriented commands (`RAW\n`, `JSON\n`, `HELP\n`).
- Child fd 1: **one decoded message per line**, JSON by default.
- Child fd 2: diagnostics only.
- Child fd 4: mono signed 16-bit little-endian RX audio at **16 kHz**.
- Child fd 3/5: reserved; no rig control or TX support in this executable.

`RAW` switches output to plain decoded text, one decode per line. `JSON`
returns to the default JSON-lines mode. These commands are case-sensitive
and take effect immediately for subsequent decodes.

Example FT8 JSON record (illustrative); the FT4 process emits `ft4.decode` and includes `slot_ms` for precise 7.5-second boundaries:

```json
{"type":"ft8.decode","slot":1792245600,"audio_hz":1200.0,"dt":0.25,"sync_score":18,"text":"CQ K1ABC FN42"}
```

`slot` is the Unix time of the UTC 15-second slot, `audio_hz` is the
detected offset in the received audio passband, `dt` is timing offset in
seconds, and `sync_score` is ft8_lib's synchronization candidate score,
**not calibrated signal-to-noise ratio**. An RF frequency can be derived
later from the selected VFO/SDR slice's metadata; the worker currently
does not guess it. Output is binary-safe UTF-8 JSON escaping. Unknown
hashed callsigns may remain unresolved because a persistent callsign-hash
dictionary has not been implemented.

## Server config example (disabled by default)

```ini
[serial]
;ttyMODEM0=modem:/usr/libexec/rustyrig/modems/rrmodem-ft8

[serial:ttyMODEM0]
rig=rig0
;log=/var/log/rustyrig/ttyMODEM0.log
```

A configured persistent modem receives RX PCM even without a connected
terminal. The worker counts as receiver demand for rrbridge, so it can
activate a bridge-backed rig when no one is listening. The bridge still
starts only for requested receivers, not mere discovery.

**Limitations:** This is the first experimental RX decoder. Live wall-clock
slot timing assumes low-latency, continuous PCM; late bridge/resampler
audio can distort slot alignment. The initial 16-to-12 kHz linear
interpolation is intentionally simple and needs a band-limited resampler.
The current server RX fanout uses best-effort nonblocking writes without
framed discontinuity markers; overload may corrupt a 15-second slot.
No FT8 transmit capability exists. Test with known IQ/WAV fixtures and a
live bridge before expecting reliable over-the-air decodes.

## Offline FT4 RX check

```sh
make -C modems test-ft4
```

This generates a 7.5-second FT4 WAV with the pinned `ft8_lib` implementation,
then decodes it without an SDR or transmitter. It checks message recovery
rather than just process startup. This tests the upstream modem's waveform
and decoder; the RustyRig live-worker timestamp and PCM-resampler path still
require an additional end-to-end fixture and SDR recording validation.

**Both workers remain RX-only.** No FD5 transmit audio or PTT is enabled;
TX requires separate review and real attenuated RF testing later.
