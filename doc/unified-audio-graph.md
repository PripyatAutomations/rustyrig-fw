# Unified audio graph: one server canvas, many rigs

This is a required migration target, **not an implemented executor**.

## Invariant

rrserver owns **one graph for the entire server**, never one executable graph
per rig. All rigs, SDR slices, physical cards, generated sources, network
transports, mixer/resampler/utility blocks, meters and recording/monitor taps
coexist in that graph. Each rig may have its own independent RX and TX chain,
or deliberately share mixers/processors via explicit cables. No implicit
cross-rig routing is permitted. Pages are purely layout/organization views
of that same graph and never partition the audio engine.

rrclient owns the same kind of graph when editing local Routing. The same
block catalog, typed pin validation, graph document, compiler, DSP processor
implementations and property controls must serve both hosts. The difference
is **who executes**: rrclient executes local Routing; rrserver executes
SrvRouting. The server UI exists only as a client-side remote projection
of the authoritative server document. No server-side GTK is needed.

## What is currently split

- `inc/rrclient/audio.graph.h` + `rrclient/audio.graph.c` already provide
  a shared logical topology, but do **not** execute the complete DSP graph.
- `rrclient/audio.blocks.c` implements local utility processors and slots.
- `rrclient/audio.route.model.c` contains the server-specific v5 routing
  document with fixed per-rig switches and explicit physical card edges.
- `rrserver/media.c` separately executes per-rig PCM mixers, cards,
  transports and playback using special-case paths.
- `rrclient/gtk/gtk.server-routing.c` fabricates hard-coded SB_* nodes for
  each rig. Rendering the same shape as Routing is not executor parity.

The existing server routing document is already a *server-wide* document,
but its executable semantics are still restricted to rig-specific routes.
Do not split it further into per-rig persisted documents.

## Implementation order

1. Move common block descriptions, graph document/edge model, typed port and
   property schemas into a headless RustyAxe audio graph module. Support
   stable IDs and host-scoped resources; no GTK or server-specific globals.
2. Extract existing client DSP utilities (gain, mixers, resamplers, gates,
   notch, generators) into reusable instances run by either host.
3. Attach PCM source/sink adapters: ALSA/Pulse, network codec, bridge SDR,
   internal test source, and null/playback/monitor endpoints. Each host
   opens only the resources it owns.
4. Compile **the whole server graph** transactionally. Changes are validated
   against types, rates, multiplicity, cycles, resource permissions and
   PTT/CAT safety; run-time swaps must never allocate or block audio threads.
5. Change Add > Rig to instantiate an editable default control block and
   the required RX/TX transport, mixers, rate converters, gain and monitor
   taps. Do not hardwire these into private executor structures. Deleting
   or rewiring blocks changes the graph, subject to safety validation.
6. Use a single rendering/editing component for local Routing and the
   read/write remote graph. Preserve page positions, annotations, groups,
   trunks, block health and every explicit cable.
7. Read legacy v5 documents into equivalent general blocks without losing
   saved physical card choices, rig IDs, pages, trunks, gain or topology.
   Avoid implicit physical TX/PTT connections during migration.

## Pages and trunks

A single graph is executable even when its endpoints occupy different pages.
Only visible cables terminating at visible blocks should be drawn. Trunk
A/B is a transparent, typed connection. When ends are on different pages,
no cable between A/B is drawn. When on the same page, draw one thick
*non-interactive* visual link between them. This link must never appear as
an executable edge or be included in hit-testing/disconnect operations.
Remembered inactive blocks retain their topology, with red outlines and
red-dashed inactive wires.

## SrvRouting network traffic

Server graph documents, inventories, meter readings, statistics and
per-block health are request/subscription driven. An ordinary logged-in
client does **not** continuously receive full SrvRouting state. The active
SrvRouting tab subscribes to the selected server and unsubscribes on exit;
administrative safety events and general catalog/discovery are separate.
Use incremental revisioned changes or bounded stats deltas rather than
periodic full documents, with no server/UI coupling.

## Acceptance criteria

- The same saved fixture executes equivalent PCM on local and server hosts.
- Add two rigs, each with its own RX/TX chain, on one graph; send shared
  audio through a deliberate cross-chain mixer without implicit routes.
- Move blocks between pages without changing audio execution.
- Test Pink Noise > Gain > Resampler > Null Sink and AF waterfall tap
  entirely headlessly on rrserver, and identically in the local executor.
- Preserve PTT-controlled recording and reject routes that bypass PTT.
- No graph/stats traffic to clients outside SrvRouting; closing the tab
  releases its subscription and server-side sampling demand.
