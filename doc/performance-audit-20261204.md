# CPU/GPU regression audit — 2026-12-04

This pass follows reports of increased client CPU/GPU use after recent
routing/decoder changes. These are **code-path findings**, not measured user
machine performance numbers; the latter still require a before/after
profile on the affected hardware.

## Changes implemented on main

| Subsystem | Before | After |
| --- | --- | --- |
| Script audio | Persistent 20 ms timer after last melody | Self-removes the timer once all voices finish |
| Script sequencing | Every graph woke at 50 Hz after the first node | Input/event driven while idle; 20 ms timer only for active temporal operators, pending edge/debounce, or playback |
| Script diagnostics | No wakeup counter | `routing.sequence.stats()`: nodes, links, timer_active, evaluations |
| Client listener mixer | Autoloaded listener could start a 50 Hz mixer with no PCM | Lazy start on selected PCM; stop after 2 s without input |
| Listener Auto | Repeated receiver scans despite no input cables | Skip scans without connected sources and throttle Auto to 5 Hz |
| Local SDR | 100 Hz health, profile, and failed Unix socket reconnect checks | 250 ms idle health; retry failures at most twice per second; 10 ms retained for live PCM/waterfall |
| Mesh TLS/WSS | 50 Hz maintenance even with no peers | 4 Hz with zero peers, immediate 50 Hz on first connection |
| AF/RF waterfall | Fullscreen AF redraw every 250 ms and queued RF redraws for hidden widgets | Redraw on new bins only; fullscreen gets explicit fresh-data redraw; no hidden RF retry/redraw work |
| Map decodes | Every decode refreshed SQLite-backed text feed and Cairo world map, even hidden | Each decode still stored immediately; UI refresh coalesced to <=8 Hz and deferred while map tab hidden |

Performance tradeoffs: SDR idle owner detection can be delayed up to ~250 ms;
native mesh idle maintenance up to 250 ms (active connections retain 20 ms);
map visual refresh up to ~125 ms. These changes deliberately do **not**
alter live PCM sample rates, per-device mixer ordering, or transmit/PTT.

## Repeatable measurements

Use identical connected receivers, window placement, waterfalls, zoom,
decoder modes, and source clock settings on two builds. Check four states:

1. No active receivers, Routing/Map/AF/RF pages hidden
2. One receiving rig, AF/RF waterfalls visible
3. Multiple RX streams with listener Auto or selected manual checks
4. Fast FT8/APRS decoding while Map tab hidden, then foregrounded

On Linux, for the running client:

```sh
pid=$(pgrep -n rrclient)
pidstat -t -p "$pid" 1 15
perf stat -p "$pid" -e task-clock,cycles,context-switches -- sleep 15
```

For a CPU flamegraph-capable profile use `perf record -g -p "$pid" -- sleep 15`
followed by `perf report --stdio`. Symbols/debug packages improve usefulness.

To separate a high-volume RF/AF event storm from slow Cairo rendering,
launch the **GTK client** with `RR_GTK_SPECTRUM_PROFILE=1` in the
environment. RustyRig then logs one `spectrum profile RF/AF /10s`
summary per active drawable: incoming FFT/waterfall update count,
actual Cairo paint count, mean duration and worst draw duration.
With that variable unset, this instrumentation does not log or
accumulate draw statistics. Collect both foreground and background
samples from the affected host.

The local bridge now drains at most four pending RF IPC rows per 10 ms
tick and forwards **at most 20 RF UI updates/second per VFO** to the
GTK event domain. PCM/audio and modem decoders are unaffected; the
existing `local.bridge.rf` 10-second log compares rows consumed vs
rows actually published. A large gap is expected under high RF rates.
This does not yet throttle remote rrprotocol waterfall network traffic.

When GTK still updates its clock but ignores interaction, compare the
CPU usage of `rrclient`, each `rrbridge` worker and the compositor,
including whether switching window focus changes CPU or paint rates.
A low draw count with high CPU suggests an event/input/composition
problem rather than expensive Cairo spectrum painting.
Use `intel_gpu_top`, `radeontop`, or `nvidia-smi` according to the actual
GPU. GTK/Cairo/software rasterization often appears as CPU time, not GPU
utilization.

For RustyScript control tests, `routing.sequence.stats().evaluations`
should stop increasing when a graph has only idle inputs/latches and no
queued events. With an armed ONESHOT/WATCHDOG it increases until expiration,
then becomes stationary. `tests/test_script_pcm.c` checks this behavior.

## Further investigations

- Measure Cairo map/spectrum draw and GTK composition separately before
  reducing live waterfall frame rates. Aggressive throttling can make
  normal tuning feel laggy.
- Convert local SDR `recv(MSG_DONTWAIT)` polling to a core-attached socket
  `GSource` if profiling finds active I/O polling costly. Preserve bounded
  burst handling and per-slice 16 kHz audio isolation.
- Profile hot server mesh connections (TLS pending record drain) separately
  from the new idle backoff; do not raise active handshake/audio latency
  without data.
- Include source-count, displayed pixel sizes, number of active modems and
  exact backend (Pulse/ALSA/virtual rigs) in field CPU/GPU reports.
