# Time-signal reception and digimode scheduling

The first receive-only worker is `rrmodem-time` (GPL-2.0-only).
It accepts FD4 little-endian signed mono 16-bit PCM at 16000, 44100,
or 48000 Hz and emits one JSON object per detected second-marker or minute-marker
candidate on FD1. Select WWV (1000 Hz) or WWVH (1200 Hz):

```sh
# With a valid FD4 PCM source:
rrmodem-time 16000 1000
rrmodem-time 48000 1200
```

The local modem inventory exposes the worker as engine `time`
with option `WWV` or `WWVH`, using the same audio source selector as
other decoders. It has no TX, PTT or clock-setting functionality.
The JSON event types are `time.marker` (nominal 5 ms second ticks) and
`time.minute_marker` (nominal 800 ms start-of-minute tones). They
include stream-relative sample positions (not wall-clock timestamps), measured width, adjacent-tick spacing
and a count of near-1-second consecutive markers. Script subscribers
can listen to either name. This first detector checks
audio tone bursts and consistency; **it does not yet decode
the station's full time code, identify UTC minutes, reject interfering
stations, estimate receive latency, or confirm absolute UTC**.
All events explicitly set `verified_utc=false` and
`clock_eligible=false`. No wall-clock timestamp is fabricated: capture timestamps and a calibrated
end-to-end latency are prerequisites for a trustworthy correction.

The independently packaged FT8 worker now supports a *process-local*
adjustable schedule offset, without changing host system time:

```sh
RR_DIGIMODE_OFFSET_MS=185 rrmodem-ft8
# or send on the worker control stdin:
printf 'OFFSET_MS 185\\n'
```

The offset is currently limited to ±30000 ms and applies to FT8
15-second scheduling buckets. The Decoder toolbar now offers a manual FT8 UTC-offset (ms) control
with Apply. The client persists this value in `client.db`, sends it to
running FT8 workers through the control socket, and reapplies it when
new workers start. It is not yet a shared client/server offset service.
An eventual `time.sync` event and Sync button should consume only
verified UTC/phase estimates and a measured capture-to-decoder latency.
Until then, no `time.marker` event is automatically accepted as a
clock correction.

Reference channel memories are in `config/radio.channels.json`,
group `TIME SIGNALS`: WWV/WWVH, CHU, RWM, WWVB, DCF77, MSF, JJY and
BPC. These presets are dial frequencies, not a claim that all station
formats are decoded. LF reception may need a suitable receiver or
converter; station transmission schedules and operation can change.

## Regression

```sh
make -C modems rrmodem-time
make -C modems test-time
```

The synthetic test covers 1000/1200-Hz short tones and rejects long
tone bursts. Real-world station captures and calibrated audio latency
tests are still required before permitting clock synchronization.
