> **HISTORICAL / DO NOT PUBLISH AS CURRENT.** December 4 pre-public scripting gap audit; not a current API reference. Archived December 8, 2026. Original at [source revision](https://github.com/PripyatAutomations/rustyrig-fw/blob/e951c7bc91324640ae162812262fcfe08efd9ebc/doc/RUSTYSCRIPT-API-REVIEW.md). Current documentation: [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/reference/scripting/ui.md). Original relative links have been adjusted for this directory; old claims and examples are intentionally retained.

# RustyScript client API audit — historical pre-public review

> **Historical audit; not the current API reference.** The original
> baseline below was collected on December 4, 2026. Subsequent
> December 8 changes introduced first-class `widget` values, typed
> factories, packing, and shared RustyUI layout-VM factories.
> For current implementation and argument signatures, use the
> [canonical RustyScript UI API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md)
> and [RustyRig UI host API](../RUSTYSCRIPT-UI.md). Other audit
> findings below are **not automatically resolved** by those additions.
> See [documentation audit](../DOCUMENTATION-AUDIT-2026-12-08.md).

**Status of original audit:** experimental (2026-12-04). This is a source-based audit,
not a promise of stable compatibility. Client bindings live in
`rrclient/script.c`; shared registration in `rrscript/host.c` and
server bindings must be reviewed separately. Existing packaged scripts
continue using established names until a coordinated migration.

## Pre-public stability gate (do not advertise as stable yet)

RustyScript can already inspect the core PCM graph using
`routing.graph.nodes/links/upstream/downstream` and bounded
`routing.trace(from,to)`, but **graph visibility is not yet full provenance**.
The graph currently lacks an authoritative per-pin ownership path from a
decoded stream through arbitrary mixers/remote rrprotocol nodes back to an
RF receiver and its declared station/grid.

| Priority | Required contract | Current state |
| --- | --- | --- |
| P0 | Single typed property schema for GUI, scripts and TUI (type, unit, bounds, enum, permissions, revision) | Not implemented globally; several private block-specific APIs |
| P0 | Read-only graph inventory and bounded traversal with explicit unknown/ambiguous origins | Local PCM origin candidates and local Boolean graph exist; verified remote provenance incomplete |
| P0 | Explicit API version, feature/capability discovery, and stable error semantics | Experimental client version and callable API discovery added; uniform errors and server capabilities remain incomplete |
| P0 | Permission separation for graph inspection vs changing TX/PTT/remote state | Preserve existing server authorization; never infer permission from an edge |
| P0 | Conformance tests for GTK/TUI, local/server, missing optional modules, rehash | Incomplete; should be a release gate |
| P1 | Consistent method verbs and object identity across UI, window/panel, routing and rackbay | Existing overlaps enumerated below; avoid breaking packaged autoload scripts until migration plan |

**Suggested property address:** `routing.block.<opaque-id>.property.<name>`,
with normalized lowercase machine names such as `frequency_hz`,
`gain_percent`, `enabled`, `mode`, and `squelch_db`.
A display label (or Flow name) is not an identifier.
Metadata should distinguish `known`, `unknown`, and
`ambiguous_multiple_sources`; never silently substitute the client's grid
for a remote SDR's location.

The first supported script-facing property API should be **read-only
discovery**. Mutations should follow only after cross-thread dispatch,
validation, revision/ownership checking, and authorization are reviewed.

## Current overlap and inconsistencies

| Scope | Existing names | Finding / preferred direction |
| --- | --- | --- |
| UI | `ui.*`, `gui.*` | `ui.*` canonical, `gui.*` old alias. Document ownership and lifetime of controls. |
| Windows | `window.*`, `panel.*`, `ui.panel` | Distinguish window-manager operations from declarative script panel creation. |
| Control | `control.set/val`, `routing.control.set` | Unify typed Boolean/numeric control IDs, values and permissions. |
| Notes | `note.*`, `routing.logic.note*` | One shared persistent annotation model; avoid two competing naming schemes. |
| Routing | `routing.block.*` (limited oscillator), `routing.utility.*`, `routing.logic.*` | Specify one typed block/port/property discovery model; keep existing helpers as convenience wrappers. |
| Graph traversal | `routing.graph.*`, `routing.trace` | Current read-only snapshot inspection, fully bounded; separate PCM and Boolean domains. |
| Rackbay | `rackbay.module/control/modules/get` | Presentation templates only until actual property-binding adapter exists. |
| Receiver | `sdr.*`, `channel.*` | Clarify frequency units (Hz), asynchronous actions and status events. |
| Persistence | `setting.*`, script-local `env.data_dir` | Prefer script-scoped storage for user scripts, explicit global writes when permitted. |

## New read-only graph APIs

- `api.version()` returns `"0.1-experimental"` (pre-public; this
  is not a compatibility promise). `api.capabilities()` returns supported
  **client API entry points**, and `api.supports(name)` tests one name.
  They report whether a function is registered, not whether any particular
  server, decoder or hardware backend is currently available. A script can
  check `api.supports("routing.graph.origins")` before using it.
- `routing.graph.ready()` returns a Boolean after the core's PCM
  snapshot is received.
- `routing.graph.nodes()` returns dictionaries containing stable ID,
  node kind, health, display identity, PCM rate and optional depth.
- `routing.graph.links()` returns directed edges with signal type,
  source/destination channel masks and control pin.
- `routing.graph.upstream(id[,max_depth])` and
  `routing.graph.downstream(id[,max_depth])` traverse **PCM only**;
  results include the requested node at depth 0. The depth limit is
  1–32 (default full bounded snapshot).
- `routing.graph.incoming(id[,channel_mask])` and
  `routing.graph.outgoing(id[,channel_mask])` return immediate incoming or
  outgoing PCM links for a known block, preserving source and destination
  channel masks and control-pin metadata in the link descriptors.
  The optional mask is 1 (left), 2 (right), or 3 (both, default).
  Scripts can walk from a sink's known input pins backwards a hop at a time.
  Results are topology snapshots, not proof of physical RF origin. Remote
  links missing from the snapshot are not fabricated.
- `routing.graph.origins(id[,channel_mask])` returns a read-only
  dictionary of **candidate terminal producers** for a block, following
  only PCM/bypass edges backwards. It reports `single_candidate`,
  `ambiguous_multiple_sources` or `unknown`, together with `sources`,
  `candidate_count`, `visited_nodes`, `truncated`, `channel_mask`,
  `domain=local-pcm-snapshot`, `site_verified=false`,
  `complete=false`, `unresolved_boundary` and `ptt_authorized=false`.
  Candidate node dictionaries can additionally expose `server_profile`
  and `room` from the exact subscribed PCM stream. Only after a server
  accepted an SDR attachment **and** its room JOIN completed do they
  expose `receiver_room_confirmed=true`, `receiver_url` and any
  `declared_grid` found for that URL in the local directory.
  This confirms the client-to-receiver association, **not** the
  physical location or the server's site identity.
  The mask 1/2/3 applies to the destination's immediate input
  channels; upstream channel processing is conservatively included.
  Unknown block IDs return `null`; an unavailable graph raises with a
  recommendation to check `routing.graph.ready()`. A terminal producer
  is a graph boundary, **not** verified RF provenance or proof that a
  remote node contributed samples.
- Link dictionaries in both `routing.graph.links()` and
  `routing.trace()` include normalized `signal_family` and `link_role`
  alongside their legacy `type` or `signal` values.
- `routing.trace(from,to)` returns zero or more complete directed paths.
  Each path includes `domain` (`pcm-graph` or `control-graph`),
  `from`, `to`, `nodes`, `edges`, `hops`,
  `verified`, and `ptt_authorized=false`.
  Edge signals distinguish `pcm`, `pcm-bypass`, `control`,
  `number`, and `boolean`. This enumerates at most 16 simple
  routes of up to 32 hops per domain. An empty array means **no path
  in the available snapshots**, not proof that no remote path exists.

The APIs do not infer rrprotocol site identities or gridsquares from
visual node labels. Server-side and serial/remote routing inventories
are not yet aggregated into the client trace. The API also does not
calculate propagation, mix weights or physical transmitter authority.

## API contract to establish before external adoption

1. Use consistent lowercase dot-separated names; opaque IDs remain
   separate from presentation labels and optional paths. Prefer
   `list/get/create/update/remove` when the same object model supports
   those verbs; reserve `set` for a validated property write.
2. Return read-only value copies (no GTK pointers or borrowed mutable
   worker buffers). Bound graph traversal by finite hop and route limits.
3. Add typed property descriptors: `id, type, unit, range, enum,
   read_only, permissions, value, revision, owner`. A script editor,
   TUI property inspector and Rackbay module should consume the same
   descriptors.
4. Separate *topology inspection* from *authorization*. A PTT graph
   edge never grants TX; power, CAT and remote rig changes must retain
   normal server/room privilege checks.
5. Document async actions as requests plus completion/error events.
   A truthy queue result must not imply the physical action completed.
6. Define errors uniformly: validation failures should raise with a
   signature; unknown read-only IDs should return `null` or an empty
   collection consistently; source unavailable must not silently become
   a fabricated default.
7. Experimental client `api.version()`, `api.capabilities()`, and
   `api.supports(name)` are now available. The server counterpart,
   capability negotiation, and stable API version must be established
   **before** public compatibility is promised.
8. Test scripts in both GTK and TUI, local and rrprotocol-connected
   operation, with rehash/reload, module package upgrades and absent
   optional dependencies.

### Immediate gaps

- Extend typed snapshots to cover the **entire audio, control, PTT,
  serial and rrserver graph** rather than only the core PCM and local
  Boolean graph.
- Implement first-class server/site provenance and graph Flow traversal
  for decoded images, including ambiguous multi-source mixes.
- Finish C-level WEFAX APT/phasing recognition and full image quality
  scoring.
- Connect Rackbay control descriptors to one validated property
  registry with real state, actions, and permissions. Do not publicly
  promise generic script-controlled knobs until those bindings work.

## API consistency worklog (2026-12-04)

- Added `routing.graph.origins` without renaming any established API.
  It uses the same guarded, value-copy PCM snapshot as `routing.graph.*`,
  excludes numeric/control edges, and reports ambiguous source mixes rather
  than selecting an arbitrary SDR.
- The existing `routing.trace` returns paths across local PCM and Boolean
  graphs; it does not mean that a remote site or a PTT privilege was proven.
- Graph source candidates are now computed by one pure bounded
  `rr_audio_graph_snapshot_origins()` helper shared by RustyScript and
  the GTK WEFAX/SSTV/FeldHell image archive. The shared helper excludes
  control/numeric arcs, reports per-channel ambiguity, and rejects
  disconnected processors and numeric-only control sources as audio origins.
  Source snapshots only carry explicitly matched SDR attachments.
- **Compatibility:** `routing.graph.links()` uses `type=bypass`
  while `routing.trace` uses `signal=pcm-bypass`. Both now also expose
  consistent `signal_family` (`pcm`, `control`, `number`, or `boolean`)
  and `link_role` (`normal` or `bypass`). Existing fields stay
  unchanged until a coordinated public API version migration.
- **Open issue:** `routing.graph.incoming/outgoing` are named as if they
  inspect all typed pins but currently describe only edges in the local
  audio-graph snapshot. Remote rrprotocol, CAT, serial, and standalone
  Boolean graph wiring require dedicated inventories or aggregation.
- **Open issue:** graph node `identity` is display metadata, not a verified
  site ID. Establish endpoint ownership, sample lineage, frequency and grid
  metadata as explicit, separately validated graph properties.

### Provenance trust model

| Claim | Evidence | Status |
| --- | --- | --- |
| PCM node / typed channel connection | Client core graph snapshot | Known for the local snapshot |
| Stream server profile and room | Exact native RX stream inventory | Known subscription identity |
| SDR receiver URL | Accepted bridge request + joined room, same authenticated profile | Confirmed association, if exposed |
| Receiver gridsquare | Cached directory record for confirmed URL | **Declared, unverified location** |
| RF frequency | Decoder event's reported frequency | Decoder metadata, not a hardware attestation |
| Physical rrprotocol site ID | No authenticated hardware-to-PCM lineage yet | **Unknown** |
| Remote server-side wiring | Not part of the local graph snapshot | **Unknown** |
| TX/PTT authority | Separate privilege checks, never a graph edge | Not granted by inspection |

Decoded image sidecars now include the confirmed receiver URL (when
uniquely attributable), directory grid source, and PCM origin ambiguity
status. Mixed streams, missing graph nodes, and unconfirmed joins never
gain an inferred grid or site ID. This is a partial but useful foundation
for future authenticated server resource provenance.

### Script-side feature probing

```text
// Avoid relying on optional graph APIs being installed on older clients.
if (api.supports("routing.graph.origins") && routing.graph.ready()) {
    origins = routing.graph.origins("rx.mix")
    // origins.status: single_candidate, ambiguous_multiple_sources or unknown
}
```

The experimental feature list enumerates registered read-only routing
and Rackbay API entries; it deliberately does not imply permission to
connect, transmit, write a rig property or invoke a missing DSP module.

## Server-side routing graph (read-only)

Server-loaded RustyScript now supports a distinct, explicit namespace:

```text
routing.server.graph.nodes(rig_uuid)
routing.server.graph.links(rig_uuid)
routing.server.graph.upstream(rig_uuid, endpoint[, max_depth])
routing.server.graph.downstream(rig_uuid, endpoint[, max_depth])
routing.server.graph.origins(rig_uuid, endpoint[, channel_mask])
```

These functions are **server-host bindings**, not client-side remote RPCs.
They require an exact registered rig UUID and copy the authoritative
per-rig routing policy under the server's routing mutex, then construct
a headless immutable PCM snapshot. The script sees the executable
16-kHz/HQ capture, mixer, converter, transport and auxiliary PCM fabric,
not a speculative visual graph. Other server routes, including SDR
slices, multi-rig control edges, explicit physical sink channels, and
remote rrprotocol peer wiring are **not yet connected** to this per-rig
PCM view. Values are pure copies; no API call alters the graph or keying.

- `nodes`: entries contain `id`, `type`, `rate_hz`, `rig_uuid`,
  server-local registry `site_id`, `depth` and read-only/provenance flags.
- `links`: directed typed edges with source/destination channel masks,
  `signal_family`, `link_role` and `control_pin`.
- `upstream/downstream`: bounded PCM-only breadth-first visits
  (maximum depth 32); each entry includes a `depth`.
- `origins`: candidate PCM source nodes, `status` (single, multiple,
  unknown), `candidate_count`, `visited_nodes` and explicit
  `physical_source_verified=false` and `ptt_authorized=false`.
- Unknown rig UUIDs and unknown endpoint identifiers return `null`
  for `origins`. Invalid argument types/ranges raise a signature error.
  An unknown endpoint in `upstream/downstream` returns an empty array,
  matching the client-side bounded graph walk convention.

`site_id` is the local server's registered node identity, not
authentication of a distant radio or verification of its Maidenhead
locator. Rig identities are taken from the actual server rig registry,
not a label parsed from a room name. The server script host does not
grant an arbitrary network client access to this API.

**Next protocol step:** expose a versioned, permission-checked snapshot
of the authoritative routing graph to remote clients through the
existing rrprotocol catalog/admin transport, including rig UUID,
site UUID, graph revision and typed edge IDs. Then extend tracing across
explicitly bound transport endpoints; never join merely matching names.
