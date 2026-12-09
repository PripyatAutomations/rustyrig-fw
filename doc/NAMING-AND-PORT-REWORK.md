# Naming and typed-port architecture backlog (alpha)

Status: **partially implemented; remaining architecture migration open**. December 8, 2026.

## Implementation checkpoint

- Shared patchbay numeric sockets and independent display labels: librustyaxe commit [58926647](https://github.com/PripyatAutomations/librustyaxe/commit/5892664706e0b4cf66be5b107d8864d4eab81fd9).
- Numbered script-defined block pins, numeric get/set, and event.port_id: [18336db3](https://github.com/PripyatAutomations/librustyaxe/commit/18336db3bbfa08c1cbeff2f1055bea506bb909c0).
- Generic type-based signal compatibility: [534fa4b6](https://github.com/PripyatAutomations/librustyaxe/commit/534fa4b6030b8a410910ce111b97de7edd976a54). The RustyScript and Native WSS transport workflows passed at that revision.
- Client utility numeric destination sockets and script-accessible property descriptors: commit 0020a991. Integration workflow passed at 6f4f08c4 after correcting the Server Groups duplicate widget ID. The subsequent signal-gate test expectation update c793bae9 had no workflow run when checked.
- Documentation updated in rustyrig-doc at d435754c.
- **Remaining:** generic source endpoints, all other block classes, plugin registry, GTK/TUI rendering and hit-testing from a single descriptor, server graph and wire/persistence migration, script graph-wide API, and control-voltage units/converters. The existing hardware-facing PTT checks remain in place pending a sink authority audit. Utility port IDs are numeric but the source is still a legacy string; do not claim universal graph-wide typed wiring.
- All user-visible block/port/property operations must have a script-facing equivalent. Scripts must consume the same descriptor registry and authoritative graph operations as the UI, not an independent catalogue. Include script API tests in the acceptance criteria for each migrated block type.

The remaining sections record the original design and acceptance criteria. Treat completed items above as the authoritative implementation checkpoint.

 Public names may change during alpha. Do not preserve accidental API inconsistencies as permanent aliases. Coordinate changes across repositories and update all bundled scripts, saved graphs, tests, and docs in the same migration. Current contracts belong in rustyrig-doc, not this proposal.

## December 8 typed-wire implementation update

The portable `librustyaxe` patchbay now retains graph-local cable IDs,
source/destination numeric socket IDs and resolved signal types; cable lookup,
mute and disconnect can address the cable itself without matching captions.
The headless `rrclient/audio.graph` model also supports arbitrary concrete
`RR_SIGNAL_*` port declarations, stable numeric socket IDs, optional display
labels, direction, bounded input multiplicity, PCM clock checks, cycle checks,
and typed wire IDs. Typed descriptors and wires travel in value snapshots and
through transactional rig-namespace merges. A host callback may synchronously
deliver a typed signal to an authorized consumer; it does **not** grant
hardware permissions or run a DSP engine on its own.

The GTK local Routing adapter now displays unknown plugin ports by their
descriptors and uses the shared exact-port renderer for plugin-to-plugin
typed wires. The graph trace and PCM-provenance walker include typed wires.
New headless and GTK regression cases exercise these contracts.

**Still pending:** port registration from every native block/plugin host,
durable core-owned graph edits/replay for arbitrary ports across client and
server, client/server DSP executor adapters and remote revisioned transactions.
The earlier audio `L/R` view still coexists with the typed graph during
migration. Consequently a saved generic connection is **not** proof that
audio or control delivery is active. Server-side transmit/PTT authorization
remains a separate final-sink requirement. This checkpoint must not be
described as complete universal executor parity.

## P0: Typed sockets, not name-based wiring

Follow modular synthesizer/plugin host practice: VCV Rack uses module-local indexed ports with separately configured labels, carrying voltage; Carla distinguishes audio, CV and MIDI using patchbay type flags. References:
- https://vcvrack.com/manual/PluginGuide
- https://vcvrack.com/manual/VoltageStandards
- https://vcvrack.com/docs-v2/structrack_1_1engine_1_1Module
- https://kx.studio/ns/dev-docs/CarlaBackend/group__PatchbayPortHints.html

A socket has an opaque stable module-local ID, direction and signal type. The ID identifies a particular socket (two PCM inputs must remain distinguishable), not its purpose or compatibility. Use a numeric ID allocated by the module descriptor, independent of display order. Labels, tooltips, units, nominal ranges and semantic roles are optional descriptive metadata. No connection decision may match strings like IN_L, PTT, REDUCTION_DB or COS. Do not derive socket IDs from labels, position, type, rig model or current signal. Plugins can register arbitrary sockets without changing a central dispatcher.

Proposed universal types: PCM, IQ, CV/NUMBER, BOOL, EVENT, SERIAL, SPECTRUM, STRING; consider MIDI as a separate typed event stream. Keep existing types until the shared migration is designed. ANY is unresolved, not an unchecked payload. Match output to input by type and compatible format; validate fan-in and clock/domain constraints. Explicit converters for incompatible payloads. PTT and COS are roles for presentation/inspection, not connection allowlists. No role, cable, script or voltage can grant TX authority: final hardware sink independently enforces permissions, lease, interlocks, stale-signal and safe-state behavior.

CV design candidate: normalized virtual control voltage 0–10 V, with optional bipolar range for suitable modules; scaling, offsets, clamps, comparator thresholds and physical-unit conversion owned by the receiving module or explicit adapter. No implication that all numeric values are physically volts, that all Eurorack voltages are unipolar 10 V, or that current 0–1/dB/Hz values can be reinterpreted silently. Decide how BOOL interacts with CV (explicit adapters or documented threshold mapping), and distinguish invalid/unconnected from zero. Audio remains PCM, not CV. Preserve numeric precision, sampling/clock metadata and timing.

A proposed generic script API (illustrative, not implemented):

    block a = routing.block.create("control.slider")
    block b = routing.block.create("audio.autonotch")
    port source = a.outputs()[0]
    port sink = b.inputs()[1]
    routing.connect(source, sink)

The arrays above are discovery order, not persisted endpoint identity. Persist stable block UUID + stable port ID; port discovery supplies type, direction, optional human label and schema version. An optional label lookup helper can be convenient but must never be the runtime connection contract. Trunk circuits use dynamically allocated typed IDs; both ends share circuit identity. Generic renderer draws and hit-tests descriptors and asks graph owner to validate. No renderer-local kind switch for new plugins.

Current blockers:
- rrclient/audio.blocks.c describes utility pins by bit mask/name, rrclient/script.c independently parses pin names and request characters. Alpha fix 148a7713 made names agree for ordinary utilities, but this is an interim repair, not the target.
- rustyscript/signal.gate.h already provides typed signals and direction, but also rejects mismatched semantic roles. Remove role-driven compatibility in the common contract after reviewing safety at the actual sinks.
- rustyscript/patchbay.h stores strings as port IDs and allows application-defined types; local PCM graph, Boolean graph, server PCM graph, sequence graph and script-block interfaces are separate models.
- GPIO uses numeric pin indices and class-specific dispatch; UI rendering and validation remain separate.
- Script block pins BOOL/INT/FLOAT, LV2 metadata, hardware capabilities, trunk descriptors and native utility descriptors need one extensible schema. Preserve plugin stable IDs even if display labels are localized or duplicated.
- Utility rate, mixer and channel semantics need explicit port format, channel layout, fan-in policy and conversion. Do not impose stereo semantics on every A/B socket.

Acceptance tests: connect unlike labels with same compatible type; reject same label with incompatible type; rename labels without breaking persisted wires; duplicate labels; add a plugin with unknown block kind and arbitrary port count; serialize/restore; move through trunks and pages; test CV mapping, stale values, fan-in, cycle checks, and physical TX enforcement; exercise same graph in GTK/TUI, local and remote.

## P1: Names and identity

Extend the existing routing-namespaces.md proposal: owner-qualified lowercase dotted resource paths (local or actual site), immutable object IDs distinct from friendly names; no hardware addresses, captions, raw URLs or slot reuse as permanent identity. Current proc.utility.N, osc.N, gate.N, timer.N, rigN, gpio:NAME, control.NAME and soundboard.N are inconsistent. Audit graph exports, SQLite, server catalog, wire object paths, script state and reconnect behavior before a coordinated change. Keep OS audio names and graph IDs separate. Use type/class ID such as audio.autonotch independent of display name Beep Buster. Choose one convention for indexed families; don't mix osc0, osc.0 and 1-based slot names. Alpha reset/import may be appropriate, but never silently rebind a saved PTT wire.

## P1: Native API contract

Use domain.resource.verb, lowercase identifiers, snake_case multiword segments (or a single agreed alternative). Standardize list/get/create/update/remove; connect/disconnect use endpoint references, not source/destination name parsing. Replace overloaded action strings and single-letter kind codes with descriptor-backed operations. Current routing.block is oscillator-specific; routing.utility, routing.logic, routing.sequence and routing.server.graph overlap yet expose different field shapes, index conventions and return types. Server-owned mutation must be distinct from local mutation by graph handle/authority rather than a parallel ad-hoc API.

Unify argument order (owner/graph first where needed, object ID, operation-specific fields); name units explicitly (frequency_hz, duration_ms, rate_hz, level_dbfs), avoid ambiguous number/boolean flags, checked strings encoded as source-id:0, and overloaded route letters. Use typed values and structured dictionaries. For queued changes return request ID and emit acknowledged result with revision/error, not true as if execution succeeded. Distinguish null/not found, validation errors, false and permission denial. Document actual host scope and ownership, with examples and testable return contracts.

## P1: Widget and control APIs

Executable ui.widget.create uses positional parameters; declarative RustyUI takes a dictionary. Unify descriptors and make the difference in capability/host explicit. Legacy gui.*, panel.*, control.* aliases and widget.id string identity obscure lifecycle. Need generation-safe handles, portable typed properties, consistent create/pack/destroy, no stale handle reuse, and one event namespace. Controls (slider, knob, etc.) are generic typed sources, not tied to hardcoded destination names. Maintain GUI/backend parity via librustyui; graph execution stays outside renderer.

## P2: Project-wide vocabulary

Config keys mix hyphenated segments, underscores and colon-scoped records (gpio:name, si5351:name); receiver-directory.* and sdr.directory.* overlap. Wire schema has group.cmd and dotted operation keys, aliases/short wire tokens, separate event dictionaries. Audit against a registry, not string substitutions; protocol major and application releases are independent. Choose a consistent documented vocabulary for rig alias vs UUID, station/site vs server profile, receiver vs slice, channels vs channel masks, source/sink vs input/output, properties vs pins vs settings, and displayed captions vs script identifiers. Keep config migration deliberate and explicit. Review C naming/prefixes across shared libraries as a separate ABI cleanup.

## Implementation order

1. Agree typed descriptor and ID model in shared library; test generic synthetic modules and register types.
2. Migrate client control and utility adapter without special name mapping; expose common script inspection and connection.
3. Migrate server graph and plugin/device descriptors, preserving authorization and transaction revision semantics.
4. Integrate trunks, persistence, replay, UI/TUI, config migration and transport schema.
5. Remove superseded APIs and update bundled scripts and canonical documentation. Run tests on actual local/remote hardware paths before calling migration complete.

This backlog records architectural findings from a targeted source review; it does not claim an exhaustive audit of every repository or API.
