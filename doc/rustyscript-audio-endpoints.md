# RustyScript-owned audio endpoints (client + server)

Status (December 2026): native RTTTL synthesis, host-neutral `audio.block`,
`audio.output`, `sound.play`, `sound.beep`, `audio.stop` and `audio.busy`
are implemented in both script hosts. Independent output PCM sources are
exposed to the client patchbay with saved RX/HQ/TX fanout and to the server
patchbay with explicit per-rig connections at 16/44.1/48 kHz. Playback has
operation IDs and completion events; the PLAYBACK sequencer node can start
and stop RTTTL sounds. The standalone C renderer is in
[librustyaxe](https://github.com/PripyatAutomations/librustyaxe).

**Outstanding:** `audio.input` is declared but PCM capture routing and
`audio.record` file writing are not implemented; global script control
pins and direct attachment to hardware requested-PTT are not yet available;
the global PCM graph's full page/trunk integration is separate work.
The current system does **not** provide an automatic courtesy TX hold or
PTT permission, and must not be described as a fully installed repeater.

The native shared audio runtime, not GTK, TUI or RustyScript, owns the PCM
sources and mixing.


## Identity and lifecycle

At `script.init`, scripts may register a named graph block:

```javascript
event script.init {
    audio.block("repeater")             // stable graph identity: rrs.repeater
    audio.output("main", 16000)          // mono PCM source
    audio.output("monitor", 48000)       // independent mono PCM source
    audio.input("record", 16000)         // mono PCM sink
}
```

The host qualifies the name with `rrs.` and the script's stable instance
identity. Duplicate block names are rejected rather than accidentally wiring
two instances together; display names may be shared. Host-side script
instance IDs and port names remain persistent across reloads. Registration is
idempotent for identical ports, but reports incompatible direction/rate/type.
Only scripts with declared ports create blocks. Removed ports are left as
unresolved saved cables until deliberately pruned, rather than rewired to a
different pin. The server and client use the same core descriptors and name
normalization.

Port declarations are immutable after initialization; dynamic add/remove
requires a future graph transaction API. Rate is 16, 44.1, or 48 kHz. Source
ports permit fan-out; input ports accept explicit graph wiring. The graph's
existing PCM clock conversion rules apply. No mixing or resampling occurs
inside the script VM.

## Playback, synthesis and capture

```javascript
sound.beep(880, 150, "monitor")
sound.play("alert:d=8,o=5,b=120:c,e,g", "main")
sound.play("alert:d=8,o=5,b=120:c,e,g", ["main", "monitor"])
audio.play("welcome.wav", "main")
id = audio.record("record", "capture.wav")
audio.stop(id)
audio.busy(id)
```

Each API validates that its requested port belongs to the calling script.
The standard RTTTL format is supported, not an expression evaluator. Sound
generation uses a native low-latency PCM synthesizer with a fixed-size voice
queue, basic sine/square/triangle/saw oscillators, fade-in/out to avoid clicks,
tempo/length/octave/dotted-note/rest parsing, hard duration/frequency limits
and no dependency on Pulse, PipeWire, ALSA or GStreamer. Optional decoded
file playback reuses the existing playback worker.

Multiple events targeting the same output are mixed with saturation,
not overwritten. A single playback can fan out to several outputs with
sample-accurate start synchronization; playback to separate rates uses one
source timeline and the normal resampler. Input recording must be bounded
and use asynchronous file writes; no file I/O or script callbacks on the
realtime PCM thread. Existing recording formats and file sandbox restrictions
apply. Operation IDs have a host-owned lifecycle, and completion/error events
include the original operation ID. Script unload cancels its operations and
drains queued PCM before releasing resources.

All graph port registrations and wiring changes execute on the core event
domain, preserving order. An API must not report a queued graph edit as
already applied. Scripts can start playback only after registration succeeds
(or on a deferred ready event). Audio output is silent if no graph consumer
is attached; playback never silently selects a system device.

## Safety and UX

A script can generate PCM for a TX mixer only when a user or authorized
administrator explicitly wires it. Neither sound synthesis nor loading a
saved graph automatically asserts PTT. The server enforces its regular TX,
PTT and routing authorizations. Script file permissions and safe paths apply
identically on the server.

Both GTK routing editors and the TUI derive script block ports from the
same core graph. Saved editor placement and cable connections survive a
script unload/reload. An optional destination picker simply writes the same
graph transaction; it is not a parallel routing database.

## Implementation checklist

- [x] Shared host-neutral offline PCM synthesizer, RTTTL parser and tests (build/runtime tests pending)
- [x] Native script-owned PCM output registry and descriptors (input sink forwarding outstanding)
- [x] Client RustyScript playback/output bindings
- [x] Server RustyScript playback/output bindings with matching semantics
- [ ] File playback and recording engine integration (RTTTL native playback implemented)
- [x] Script output block rendering in local and server graph editors
- [ ] Persisted positions/cables, reload reconciliation, no implicit PTT
- [ ] Tests: parser errors, queue bounds, fan-out, PCM mixing, rates,
      recordings, server headless, reload, TX authorization
