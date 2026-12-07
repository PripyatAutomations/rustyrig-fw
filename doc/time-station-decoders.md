# Time-station decoder and digimode time offset

## WWV/WWVH receive-only worker

In **Routing → Add → Modem**, select **WWV / WWVH (Radio time)**.
The internal engine remains `time` (`rrmodem-time`, GPL-2.0-only).
It accepts raw mono S16LE PCM on FD4 at **16, 44.1 or 48 kHz**,
using the selected RX source's input rate. The worker is installed in the
normal `rustyrig-modems` package and can be routed to any eligible
audio RX source through the modem graph. Options:

- `WWV` (default): 1000 Hz second/minute pips;
- `WWVH`: 1200 Hz pips.

The worker is listed even before the modem package is installed; the
selector marks it **[not installed]** and disables Create until
`rrmodem-time` is available. You can check it directly with:

```sh
ls -l /usr/libexec/rustyrig/modems/rrmodem-time
make -C modems rrmodem-time
make -C modems test-time
```

For a command-line modem start, use `/modem start time STREAM WWV`
or `/modem start time STREAM WWVH`, substituting the PCM source ID
shown by `/modem list`. CHU is a separate format and is **not**
implemented by this worker.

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
correct century. The dedicated **Sync Digimode Time Offset (approx.)**
button is an **explicit operator action**, never an automatic clock
source. It is enabled after **two consecutive full UTC frames** agree
in both decoded UTC and PCM sample position. A new minute marker does
**not** clear that state.

When clicked, RustyRig extrapolates decoded UTC from the **latest audio
sample marker** to the current **monotonic clock**, then shows/applies
the resulting signed **client-local offset** if within ±30,000 ms. The
marker must be less than three seconds old, and no audio gap longer than
180 s can be tolerated. Capture latency, SDR internet buffering and
radio propagation are **uncalibrated**: the result is only an
approximate correction, potentially off by seconds, and should not
replace an independent NTP/chrony sync. A user with a clock error
larger than ±30 seconds receives an explanatory message, not a
silently clamped correction. The separate **Sync system time** button provides an opt-in privileged
one-shot OS clock step; a chrony reference-clock integration or calibrated
capture timestamps would still be required for accurate synchronization.
The GTK WWV/WWVH panel also has an explicit **Sync system time** action.
It opens a Polkit authentication prompt immediately when clicked, using
`pkexec /usr/libexec/rustyrig/rr-time-set-helper`. The privileged helper
waits up to four minutes for the next trustworthy, consistent two-frame
time observation with a recent PCM marker, then performs one OS clock step
and exits. A dedicated `org.rustyrig.set-system-time` Polkit action
authorizes only `/usr/libexec/rustyrig/rr-time-set-helper`, using
`auth_admin` rather than `auth_admin_keep` so the standard policy does not
cache authorization for later operations. The main client is never launched as root. The helper is briefly started
as root by `pkexec`, then immediately switches to fixed unprivileged
UID/GID 65534, removes supplementary groups, and retains only
`CAP_SYS_TIME`. It does not parse environment variables, look up
accounts, or read stdin until after shedding root. The `clock_settime()`
operation therefore runs as a non-root process. If dropping privileges
fails, the helper refuses to set the clock. No filesystem `setcap` is
installed, so users cannot bypass Polkit by running the helper directly.
The helper accepts only a single validated UTC timestamp.
The standalone, dependency-free source and security boundary are documented in
[`systime-helper/`](../systime-helper/README.md).
The user must authorize again for another step. No daemon or
unprompted system time adjustment is enabled.

**Warning:** A remote SDR can introduce approximately **100–5,000 ms
or more** of buffering/network delay; there is no reliable maximum.
WWV propagation, audio processing and software scheduling add further
uncalibrated error. The UI explicitly warns before privilege escalation.
This is approximate clock correction, **not an NTP/chrony replacement**.
Local RF/capture-time calibration would be needed for precision timing.
The **Relinquish privileges** button cancels an armed sync, stops the
privileged helper, and prevents it from performing any further clock
changes. Closing the decoder tab also cancels the helper. If the timestamp
was already sent, the OS clock may already have changed. This control
does not revoke unrelated applications' PolicyKit approvals or override
custom administrator policies that explicitly retain authorizations.
If `pkexec` or a graphical Polkit authentication agent is absent, the
request fails without altering system time.

Radio-time events alone never modify the OS clock; only this explicit
operator-authorized one-shot action can do so.

## Client-wide UTC correction and FT8 scheduling

The FT8 worker separately supports a **manual**, process-local UTC
slot offset with `RR_DIGIMODE_OFFSET_MS` or `OFFSET_MS +185` on the
worker's stdin control channel. Bounds are ±30,000 milliseconds.
The time decoder's **Sync Digimode Time Offset (approx.)** applies a session-only correction to the
GTK status clock (local and UTC, marked with `*` and the signed
offset when non-zero), local GTK/TUI decoder timestamps, script
watch/spot event `time_ms`, and local FT8 scheduling. The shared
correction is held in memory, resets to **0 ms** at startup, ignores
legacy saved offsets, and remains between -30,000 and +30,000 ms. Setting it changes the shared clock immediately: corrected
UTC = system UTC + operator offset. `time_offset_ms` is attached to
spot/watch event objects for provenance. FT8 already reports corrected
UTC slot labels, so the UI deliberately doesn't add the correction
a second time. The client supervisor sends the correction to running
and newly started local FT8 workers.

This does **not** change the OS clock, monotonic timers, PCM acquisition,
remote server timestamps, or historical decode rows already displayed.
It affects the **local client** only. Server-side shared correction, capture-time timestamping and calibrated
accurate WWV sync remain unimplemented. GTK provides a separately authorized,
approximate one-shot OS clock step described above. An incorrect offset will necessarily timestamp new
decodes incorrectly; calibrate it before relying on the displayed times.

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
a capture timestamp/latency-aware clock API, and verified
accurate sync. The optional **approximate** button deliberately lacks
system-clock permissions and cannot compensate unknown stream delay.
