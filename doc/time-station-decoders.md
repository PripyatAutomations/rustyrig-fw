# Time-station decoder and digimode time offset

## WWV/WWVH receive-only worker

The `time` engine (`rrmodem-time`, GPL-2.0-only) accepts raw mono
S16LE PCM on FD4 at **16, 44.1 or 48 kHz**. It is installed in the
normal `rustyrig-modems` package and can be routed to any eligible
audio RX source through the modem graph. Options:

- `WWV` (default): 1000 Hz second/minute pips;
- `WWVH`: 1200 Hz pips.

Choose **AM reception**, not USB, and ensure the audio path passes the
100 Hz subcarrier. An audio high-pass filter that removes 100 Hz will
prevent UTC decoding even when the 1000 Hz ticks are audible.

The worker extracts 5-ms second ticks, 800-ms minute reference tones,
and the full 60-symbol 100-Hz modified IRIG-H time code. Strict BCD
validation checks the time fields, required decade markers, reserved
zeros and possible day-of-year values. When a full frame passes, it
emits `time.decode` with the 2-digit year (assumed to mean 20xx), day
of year, hour and minute. It takes approximately **one received minute**
after acquiring the minute reference to decode a frame.

A **Time** decoder tab appears in the Terminal on the first event. It
shows the UTC calendar/time from the last decoded frame, the station,
progress through the next code frame, and reception status. It advances
the clock using new received PCM sample markers, **not wall-clock
guessing**. The displayed time is radio-derived, not host time.

The worker emits JSON records on FD1:

- `time.marker` — seconds pips, sample index, timing intervals
- `time.minute_marker` — minute reference pip
- `time.decode` — validated 100-Hz BCD calendar/time, sample-rate
  and frame start sample
- `time.frame_rejected` — untrusted / incomplete BCD frame

These events are published to scripts with the same names.
All current `time.decode` reports deliberately carry
`verified_utc=false`, `clock_eligible=false`, and
`century_assumed=true`. A structurally valid frame does **not**
establish propagation delay, PCM capture timestamp, relay jitter or
correct century. The dedicated **Sync Digimode Time Offset** control
therefore remains disabled until those prerequisites are implemented
and verified. No signal event modifies the OS clock.

## FT8 scheduling offset

The FT8 worker separately supports a **manual**, process-local UTC
slot offset with `RR_DIGIMODE_OFFSET_MS` or `OFFSET_MS +185` on the
worker's stdin control channel. Bounds are ±30,000 milliseconds.
The client Decoder toolbar provides the same correction and persists
it under `digimode.time-offset-ms` in `client.db`. The client
supervisor sends corrections to running and newly started local FT8
workers; server-side shared offset and automatic radio sync remain
unimplemented. It never changes `CLOCK_REALTIME`.

## Channel presets and tests

`config/radio.channels.json` includes a `TIME SIGNALS` group with
WWV/WWVH, CHU, RWM, WWVB, DCF77, MSF, JJY and BPC. **Only
WWV/WWVH** currently have this BCD time worker; these stations do not
all use the same format. LF reception may require suitable equipment.

```sh
make -C modems rrmodem-time
make -C modems test-time
make -C modems test-ft8-clock
```

The tests generate synthetic WWV and WWVH PCM, covering the minute
frame, date/time decoding, malformed position markers, marker timing,
and all three sample rates. Further work: captures from real receivers,
SNR/fading tests, independent-frame consistency, UTC century handling,
a capture timestamp/latency-aware clock API, and legitimate sync
button enabling. We must not silently transfer a broadcast's measured
stream phase into a system-clock correction without those checks.
