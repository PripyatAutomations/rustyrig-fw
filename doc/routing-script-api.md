# RustyRig patchbay scripting contract

The routing graph belongs to the client core. GTK, TUI, and RustyScript
must submit changes to the same core APIs; none may maintain independent
wiring or bypass permission checks.

## Utility blocks

`routing.utility.create(kind, slot, rate_hz)` creates a utility using a
stable 1..16 slot and returns `proc.utility.N`. Supported kinds:

- `gate`, `squelch`, `limiter`, `speech`, `noise`, `comfort`
- `switch` (A/B input), `split` (A/B output)
- `mono-mixer`, `stereo-mixer`, `resampler`

`rate_hz` is 16000, 44100, or 48000. For a resampler, 0 selects the
active HQ device clock; the low-rate bus must not be resampled back and
forth. Fixed slots make replays reproducible; creating an identical
existing block is tolerated.

`routing.utility.list()` lists active utility IDs.
`routing.utility.state(id)` returns the runtime state, including rate,
routing, muted state, control sources, COS, and threshold.
`routing.utility.ports(id)` returns **the shared core descriptors** with
stable names, signal type, in/out direction, allowed cable multiplicity,
units, range, valid/live value, and PCM clock. This is not a separate
script-side model.

`routing.utility.wire(id, pin, source, connected)` patches a named input.
Use `IN`, `IN_B`, `CONTROL`, or `THRESHOLD`, as published by the
descriptor. `connected=false` disconnects the specified source from
a mixer/resampler, or clears a single-source input. The core validates
supported utility pins and prevents cycles; PCM formats are validated as
sources begin feeding the utility. These RX utilities cannot key PTT. For stereo mixers, `IN`
and `IN_B` are independent L/R inputs.

`routing.utility.set(id, property, value)` accepts `route` and
`route_b` (L/R/S/M), `muted_pcm` (Boolean), and supported DSP properties
such as `threshold`, `level`, `ceiling`, `offset`, `mode`,
`adaptive`, `comfort`, and `select`.
`routing.utility.remove(id)` deletes a utility through the core.

**All mutations are queued** on the core event domain. A returned true
means submitted, not applied. Consecutive creation, property, and wiring
requests preserve event order, but a script must not read the immediately
following state as proof of completion.

## Export and replay

`routing.utility.export()` returns a RustyScript source string that
reconstructs the current utility blocks, rates, properties, PCM cables,
control input and output routes, including muted state. The generated
commands use stable utility slot IDs and are safe to run against a clean
initialized audio session. A script can save the returned string using
its normal file APIs.

Example:

```c
routing.utility.create("mono-mixer", 1, 16000);
routing.utility.create("resampler", 2, 0);
routing.utility.wire("proc.utility.1", "IN", "soundboard.1", true);
routing.utility.wire("proc.utility.2", "IN", "proc.utility.1", true);
routing.utility.set("proc.utility.2", "route", "S");
```

The exporter currently covers **utility blocks only**. It does not yet
capture SDR enrollment, modem instances, LV2 plugin state, virtual rigs,
logic graph layout, GPIO, serial ports, or server permissions. Full-session
replay needs stable identities and descriptors for those block families.

## Recording infrastructure

Successfully applied utility edits now emit the value-copied
`client.audio.utility.applied` event with a
`rr_audio_utility_request_t` payload. A future macro recorder should
subscribe to *applied core edits*, not GUI clicks, so GTK/TUI/scripts all
record the same operations and failed edits are excluded.

A full recorder still needs change events for all other block families,
ordered transaction/acknowledgment IDs, secret scrubbing, and permission
revalidation on playback. PTT state must **not** be implicitly keyed
by replaying a saved graph.
