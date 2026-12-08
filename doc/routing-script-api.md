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
Use `IN_L`, `IN_R`, `CONTROL`, `THRESHOLD`, or `REDUCTION_DB` as published by the descriptor. The last is Beep Buster’s numeric suppression input. `connected=false` disconnects the specified source from
a mixer/resampler, or clears a single-source input. The core validates
supported utility pins and prevents cycles; PCM formats are validated as
sources begin feeding the utility. These RX utilities cannot key PTT. For stereo mixers, `IN_L`
and `IN_R` are independent L/R inputs.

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
routing.utility.wire("proc.utility.1", "IN_L", "soundboard.1", true);
routing.utility.wire("proc.utility.2", "IN_L", "proc.utility.1", true);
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

## SrvRouting rig-group names

The green SrvRouting rig ownership frames have three client-local properties:
a **name** (normalized automatically to `[a-z_][a-z0-9_]*`), a
**display label**, and a free-form **description**. Open **Properties…**
from the green background's context menu or double-click its border or
title strip. The label and description appear together at the top of each
green frame. Long descriptions are visually abbreviated, but remain
complete in Properties and the scripting API.

A group name is unique within the selected server profile and is **not**
the physical rig's alias or UUID. Visual group metadata is stored locally,
keyed by server profile and stable rig UUID. It changes no server-owned
graph edges, CAT settings, or PTT privileges.

Read-only RustyScript lookups for groups configured in Properties:

```c
routing.server.rig_group.list("station_profile");
routing.server.rig_group.get("station_profile", "main_rx");
```

`list` returns an array of dictionaries and `get` returns a dictionary
(or `null` when absent). Each has `name`, `label`, `description`,
and the underlying `uuid`. Other applications can safely use the
normalized name without parsing the display text. These are **client-local**
visual names, not global server aliases.

## Remote server audio graph from client RustyScript

The client script API now supports:
- `routing.server.audio.refresh(profile)`: request the server's graph
  snapshot and port/rig catalog via the **same core admin command transport**
  used by `Srv Routing`
- `routing.server.audio.default()`: return the shared canonical RX graph
  bootstrap snapshot as a string, suitable for editing or saving as a macro
- `routing.server.audio.save(profile, expected_revision, snapshot)`:
  validate a snapshot locally and queue a revision-checked, authenticated
  server update. Only an owner or superadmin can apply it on rrserver.

These methods are asynchronous. `true` means the request was queued
locally; it is **not** a server acknowledgement or a successful save.
The caller must inspect subsequent admin results and refreshed revisions.
Do not assume an expected revision of zero on an existing server.

Neither client scripts nor the GTK editor can create remote TX/PTT
connections through this v2 RX graph. The new rig blocks are descriptive
until the underlying per-rig DSP graph and safety policy support them.
This interface is deliberately not a replacement for server authorization.

## Undo History and semantic action migration

Both Routing and SrvRouting provide a History toolbar button. The shared
librustyui browser displays retained graph snapshots and their capture
times, marks the current state and restores a selected revision. It
rejects a selection if the underlying history changed while the window
was open. Routing now captures a committed empty logic graph as a valid
initial state, even when no database record exists.

Local history presently covers logic graph snapshots, not the live PCM
graph or physical audio devices. Annotation history remains separate.
SrvRouting restores an editable staged graph; normal Apply, revision
checks and server authorization are still required. An in-flight Apply
or active drag prevents history restoration.

The companion librustyaxe semantic-actions branch introduces the
toolkit-independent action registry, RustyScript bindings, macro recording,
a generic numeric-socket patchbay adapter and remote-pin receiver.
See librustyui/SEMANTIC-ACTIONS.md in that branch for the library contract.
Those natives require an application-owned registry; their presence in
the library does not imply every existing RustyRig native is migrated.

Remaining integration work includes:
- Move all existing UI and native mutation paths onto shared model actions.
- Record successful asynchronous PCM/server acknowledgments, with exact
  inverses and transaction boundaries for multi-block operations.
- Expose a single chronological history and macro recorder to both editors
  and to headless/TUI hosts, including an inspector of live block objects.
- Register published endpoints and negotiate remote-pin payload types via
  rrprotocol; enforce subscriptions, leases, authorization and fail-safe
  invalidation. Never replay PTT authority.

## Semantic action recorder — client control-layout integration

The shared RustyUI registry is now bound into the client RustyScript host
(`action.list()`, `action.invoke(id, tuple)`, `action.history.*`, and
`action.macro.*`). The first registered production action is:

| Action ID | Typed GVariant arguments | Result |
| --- | --- | --- |
| `routing.logic.layout.set` | `(a(sdddd))` | Atomic batch of existing control-block IDs, x, y, width, height |

Coordinates use graph units. Width and height are zero for non-note blocks.
For notes the supported dimensions are 120–1200 by 90–900. A batch rejects
duplicate or missing IDs, invalid geometry and unfinished drag previews; a
failed database commit rolls back every changed member.

In GTK, open **Debug → Macro Recorder**. Start recording, move existing control
blocks (including a group), resize an existing note, and stop. Copy the
generated RustyScript or save it to the user script root (not autoload).
The recorded source defines `/recorded-macro`; rename that command before
loading multiple recordings at once. Replay requires the original stable
block IDs to exist. Saving a file does not execute it.

The same registry is accessible headlessly, for example:

```c
action.macro.start();
action.invoke("routing.logic.layout.set",
              "([('gate.1', 100.0, 200.0, 0.0, 0.0)],)");
string source = action.macro.stop();
```

Real GTK/TUI/control-model saves are compared to the preceding committed
state. Only geometry-only transactions are adopted by the registry; a drag
preview is not a recording event. No note text, timer parameters, secrets,
signal values or full graph snapshots are included. Unsupported control
topology or text edits invalidate unpaused recordings rather than silently
omitting them. Paused changes intentionally do not enter the macro.
Other application domains (PCM, server routing, configuration, pages,
physical devices and annotations outside the shared control model) are
not captured by this first recorder.

The semantic layout history is independent of the existing Routing snapshot
history while the latter is being migrated. Imports/restores invalidate
semantic history; never assume the two histories have matching cursors.
The experimental split GTK/core mode disables the action registry until
its legacy shared-model ownership is resolved.

The headless `rrclient/tests/logic_macro.c` regression exercises actual
model commits, grouped layout transactions, RustyScript replay, validation,
persistence rollback, privacy and incomplete recordings.
