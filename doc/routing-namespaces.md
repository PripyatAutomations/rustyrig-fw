# Canonical routing namespaces — review draft

Status: **proposal, not yet implemented in all routing engines** (December 2026).
This is the target for a single **breaking** development graph revision;
do not add legacy graph-name aliases or compatibility translators.

**Follow-up:** [Naming and typed-port rework](NAMING-AND-PORT-REWORK.md) supersedes any suggestion that human-readable pin names participate in connection compatibility. Pin labels are descriptive only; stable opaque port IDs address sockets.

## Ownership and qualified names

Every canonical routable block has an ID of the form:

```text
<owner>.<resource-path>
```

- `local.*`: resources *owned by rrclient*, regardless of whether the client
  and server happen to run on the same machine (Desktop Mode).
- `<site>.*`: resources *owned by rrserver*, with the configured short site
  name (e.g. `rplywv00`, `bvlxwv01`), never its DNS domain.
- Remote server resources keep their actual owner's site prefix, even when
  shown in a client's Routing view. Do not re-parent them under `local`.
- The site short name is an identity, not a friendly caption. Changing it
  changes the qualified namespace and requires an explicit graph reset/rebind.

Use lowercase normalized identifiers with dot-separated components. Suggested
character set per component: `[a-z][a-z0-9_-]*`. No special characters,
whitespace, raw URLs, device labels, or UUIDs embedded in routable block names.
User-visible labels and descriptions may contain arbitrary text.

Allocate stable, non-recycled instance numbers per owner and family. IDs must
not change due to device reorder, runtime reconnection, backend reload, page
moves, or changes to labels. Persist a separate immutable UUID/object key where
necessary to resolve renames, but do not show UUID/hash gibberish as the name.

## Candidate block families

These are proposed names for review. We should settle them together before
performing bulk runtime renames.

| Ownership/type | Canonical node ID example |
| --- | --- |
| Client primary mixer (HQ) | `local.audio.mix.hq` |
| Client voice mixer (16 kHz) | `local.audio.mix.rx16` |
| Client logical device | `local.audio.dsp1` |
| Client DSP1 mixer | `local.audio.dsp1.mix` |
| Client oscillator | `local.audio.osc0` |
| Client gate | `local.audio.gate0` |
| Client LV2 plugin | `local.audio.lv2.0` |
| Client soundboard | `local.audio.soundboard0` |
| Client timer | `local.control.timer0` |
| Client voltmeter | `local.control.voltmeter0` |
| Client script block | `local.script.<name>` |
| Client trunk pair | `local.trunk0` |
| Server rig visual group | `rplywv00.rig0` |
| Server rig backend | `rplywv00.rig0.backend` |
| Server rig RX mixer | `rplywv00.rig0.audio.mix.rx16` |
| Server rig TX mixer | `rplywv00.rig0.audio.mix.tx16` |
| Server rig RX transport | `rplywv00.rig0.transport.rx` |
| Server rig TX transport | `rplywv00.rig0.transport.tx` |
| Server logical device | `rplywv00.audio.dsp0` |
| Server shared mixer | `rplywv00.audio.mix.monitor` |
| Server SDR slice | `rplywv00.sdr0.slice0` |
| Server SDR slice transport | `rplywv00.sdr0.slice0.transport.rx` |

### Sound devices and virtual sound cards

`audio.dspN` means a *logical, graph-owned device instance*, with independent
capture/playback typed pins where supported. Its Pulse/PipeWire or ALSA
selector is a property, not part of its graph name. A DSP1 mixer is its own
block only when the mixer is separately routable.

The host-exported virtual card names `rrclient-dspN` and `rrserver-dspN`
are **OS/audio-backend names**, not graph object IDs. They can coexist with
a canonical logical graph name without trying to put `rrserver` in a server
graph owner prefix.

### Rig, PTT, COS and control pins

An endpoint is a **block ID plus a separately identified typed pin**.
Do not invent standalone blocks for the backend's own controls:

```text
rplywv00.rig0.backend:ptt.request     # PTT request input
rplywv00.rig0.backend:ptt.active      # observed PTT status output, if confirmed
rplywv00.rig0.backend:vfo.frequency   # frequency input
rplywv00.rig0.backend:vfo.observed    # observed VFO output
rplywv00.rig0.backend:cos.active      # COS output only with real detection
```

The proposed `ptt.active` pin is not an assertion that the current backend
can report authoritative TX state; advertise it only when supported.
A PTT request is not proof of RF transmission. Server PTT arbitration,
authorization, TX timeouts, safety interlocks, and release-on-disconnect must
remain enforced independently of the visible graph.

The redundant `rigN.control.ptt` block has been removed from provisioning (routing snapshot v6): the backend already
has a typed `PTT` input. A **separate actual source** such as a manual client
PTT button, modem, timer, or script may remain a distinct graph block when it
owns independent behavior; there should be no ambiguous generic "PTT Output"
block for the rig itself.

No invented PTT or TX capabilities on RX-only radios or SDR receivers.

### Page IDs, names, and scripting

Page position and visual grouping must **not** be encoded in a block's
canonical name. Moving a block between pages does not change its identity;
same-page cable rules and trunk pairs remain the source of routing safety.
Trunk A/B is stored as two ends of one trunk object, not two unrelated
resources. Scripts address normalized canonical names or explicit graph
handles, with free-form labels only for display.

Shared RustyUI should implement canonical construction, validation,
normalization, and UI rendering. RustyRig supplies the owner token and
resource-specific taxonomy/pin descriptors. Avoid separate naming code in
Routing and SrvRouting.

## Existing naming inconsistencies found in source

These are **old/development IDs**, not accepted aliases after the break:

- `mix.sink.client.<hash>`, `sink.client.<hash>`, `src.client.dsp0`
- `hq.mix`, `rx.mix`, `rig.sink`
- `rig0.backend`, `rigN.control.ptt`
- `virtual:rrserver-dspN`, `osc.N`, `meter.voltage.N`, `trunk.N`
- `soundboard.N`, `proc.utility.N`, `control.*`

The same prefixes appear in graph implementations, GTK code, tests,
RustyScript dispatch, Rackbay faces, and SQLite keys.

## Breaking implementation sequence (after naming review)

1. Finalize canonical block families and pin names.
2. Implement one shared naming/typed-endpoint registry and allocate IDs from
   actual graph resources; stop branching on string prefixes in renderers.
3. Change client/server graph generation, execution, serial/CAT adapters,
   device selection, inventory wire messages, Routing/SrvRouting, TUI, scripts,
   Rackbay faces, and tests together.
4. Bump development routing schema and provide an **explicit reset** of only
   routing-owned state: graphs, pages, trunks, block positions and graph-bound
   presets. Do not silently reset rig hardware configs, users, accounts,
   receiver favorites, unrelated settings, or TLS trust.
5. Fail with an actionable "routing schema changed; reset required" error on
   old graph documents, rather than adding aliases, silently importing old
   IDs, or applying a partial graph. Never activate unverified PTT/TX paths.
6. Test both client and server routing, save/restart cycles, device rebinds,
   multiple-site views, block moves/trunks, script lookup, and PTT fail-low.

This document deliberately lists **proposals** rather than declaring the
entire rename already complete.
