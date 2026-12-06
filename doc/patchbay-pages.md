# Patchbay pages and inter-page trunks

Status (December 2026): stable page metadata, persisted logic page
IDs, same-page logic cable validation (including import), GTK page selection,
editing, and atomic group moves are implemented. The client Routing canvas
now persists page assignments for PCM, serial, effect and local ON AIR/PTT
blocks and hides their other-page renderings. Its annotation layer is stored
independently by page (legacy marks load on Page 1). The right-click menu
provides **Send to Page** for blocks and selections, including independently
selected annotations; PCM moves reject direct cross-page audio-graph links.
New utility DSP processors inherit the active page. Annotations, rooted
script panels (except global preference controls), and the visual viewport
are page-local. Serial wires and trigger overlays are hidden unless their
endpoints belong to the selected page. The generic RustyScript C patchbay
has paired trunk ends, with interpage delivery covered by native tests.

**December 6 implementation update:** SrvRouting now exposes page select,
add/edit, and guarded Send to Page, and persists page IDs and block ownership
in the server routing document. Add → Audio → Trunk pair creates both ends
on the active page; either may be sent to another. Dynamic typed A/B pins,
one spare pin pair, labels, positions, and endpoint local cables are drawn
through the shared RustyUI adapter. Completed trunk cables call the existing
authorized server routing mutation code, and deletion disconnects the matched
route. Server snapshot parsing includes page and trunk record validation.
Client Routing now also exposes a page-local paired-trunk canvas overlay,
creation, dragging, persistence and Send to Page through the same adapter.

**Page move safety (December 6):** Send to Page moves the selected
connected group as an atomic transaction in SrvRouting, or rejects the
operation and identifies a connected block left behind. Both ends of every
physical cable must have the same destination page; only the internal
A/B trunk peer connection may cross pages. Local Routing already checks
PCM, serial and logic/control links against the entire selected group,
and now prompts the operator to select all connected blocks. Ordinary
dragging within the same page is not restricted by this policy.

**Not yet complete:** Client Routing trunk pins are not hooked into the live
local PCM/serial/control execution model. The server bridge resolves routes
supported by its existing route policy, not arbitrary graph edges or all
typed signal families. The headless model and GTK tests were added but have
not been run successfully in this environment. Server-side admission must
also validate every page-crossing cable (including imported routes);
the current GUI guards do not replace authoritative checking. Do not
claim full end-to-end multi-page trunk support until these are done.

## Shared UI styling (December 5, 2026)

The Hybrid patchbay visuals now use the **toolkit-neutral**
`librustyui/patchbay.style.h` and `librustyui/patchbay.legend.h`, with
shared silhouettes in `librustyui/shape.h`. The GTK adapter in
`rrclient/gtk/gtk.graph.c` renders input/output strips, type-colored
pin backgrounds, triple-chevron labels, and cable tips at exact socket
centers. Local and server views use the same `rr_gtk_graph_draw_foreground`
renderer. The neutral `librustyui/patchbay.style.h` now owns the
named-port face layout, three-chevron connector glyph geometry, and the
single-chevron wire-end geometry. Both the server's explicit typed ports
and the client's legacy gain-backed PCM sockets call the same GTK
chevron adapter. L/R gain ports are redrawn at their respective physical
rows after foreground cables, not mistakenly on one mono row.

A global wire-sag preference affects both. Per-block controls may differ
because local and server graph models have different available audio
capabilities; visual rendering of equivalent ports must not diverge. `Alt+?` toggles the existing modeless contextual
help panel; the patchbay view displays shape, port and cable legends.

## Context actions and cable highlighting

The **Settings** dropdown in both Client and Srv Routing includes a saved,
client-wide **Highlight cables of selected block** checkbox. It brightens only
the immediate links touching **exactly one selected block**. Selecting two
or more blocks suppresses automatic highlighting, but does not change
manual highlights.

Block and selection context menus provide **Wires → Auto-Connect** (disabled
until type-safe routing is implemented), **Disconnect All** (with confirmation)
and **Highlight** (manual toggle). Manual highlights persist across selection
changes, use bright lime lines, and do not recolor underlying signal types.
Client routing supports PCM, control, logic and CAT/GPS/serial links.
Srv Routing uses its own staged, permission-checked routing document:
**Disconnect All** makes draft changes only; **Apply Routing** is required.

**Duplicate Block** constructs a fresh instance from its owning backend.
Configurable properties are copied (including DSP utility rate/threshold,
oscillator waveform/frequency/level, timer configuration, and note/sign
appearance); inputs, outputs, numeric-control bindings and wires are not
copied. Hardware and LV2 blocks remain disabled until the owning backend
can create an independent instance and copy all relevant plugin state.

F1 and `/help` remain general help. **Alt+?** is the contextual
legend/usage/statistics panel.

**Verification:** The repository's routing integration workflow has passed
for the earlier Wires changes. Subsequent commits require their own CI
results. The GTK client has not been compiled or visually inspected in this
editing environment; native RustyUI tests are registered in its Makefile.

## Data model

- Every graph starts with Page 1 (stable ID 1); new pages receive monotonically
  allocated IDs that never change when renamed or reordered.
- Page metadata: optional short name, longer user-editable description, and
  optional display order. Default names are `Page 1`, `Page 2`, etc.
- Every block has a stable page ID, independent of its X/Y coordinates.
  Importing older layouts without a page field assigns Page 1.
- The page model affects display and legal wire topology only. It does not
  fork the DSP/logic engine or alter block processing order.
- Page renaming is presentation-only. Moving a block is a graph transaction;
  moving a block with existing connections requires validation.

## Wiring rules

A cable is allowed only when its endpoints live on the same page. Unlike
simply hiding a cross-page wire, this must be checked by the authoritative
client/server graph mutation API, including import/replay and RustyScript.

A paired trunk provides two separately placed endpoints, one on each page.
The two ends share a stable trunk ID and are linked internally; this pair is
not a drawn physical cable. Local cables connect to a port on the trunk end
on the same page. A trunk supports independently typed channels (PCM,
Boolean, numeric, EVENT, PTT), with explicit direction/rate/permission checks
on each channel. Do not silently change sample rates or allow direct PTT
bypasses across a trunk. Existing bidirectional trunk semantics and pair
deletion behavior should be preserved.

To move a block containing connected wires:
1. Reject a move that would leave cross-page connections unless the user
   explicitly chooses to reconnect via a trunk, or
2. Present a preview that creates a named pair of trunks and rehomes affected
   wire segments in one atomic transaction.
Never silently delete or invisibly span a cable.

Deleting a page must ask whether to move blocks to another page (default
Page 1), or cancel. The simple library model currently defaults placements
to Page 1 when a page is deleted; graph integration must validate every
migrated wire before confirming this operation.

## UI

A list in the Routing toolbar/sidebar shows:
- A page selector with count of blocks and optionally active signals.
- Editable title and multi-line description, with `Page N` fallback.
- Add, rename/edit, reorder, delete, and optional duplicate-page commands.

Each block's right-click menu has `Move to Page >`, listing all pages with
their names and descriptions (as tooltips or subtitle labels). Include
`New Page…`; the current page is marked/disabled as appropriate.
Multiselection moves the entire selected set in a single transaction.

Show only the currently selected page's blocks and local wires. A trunk end
indicates its peer page/name/channel and can be activated to jump there.
Keep separate zoom, pan and viewport offsets per page. Annotation blocks
belong to a page and may contain user-written summaries/diagrams; scripts
can register annotations alongside their own blocks.

Client and server use one shared page semantics and the same
`Move to Page` interaction, with server edits still requiring its regular
administrative authorization.

## Tests and examples

- `librustyaxe/tests/test_patchbay_pages.c`: page IDs, description
  roundtrip, placement, cross-page cable rejection.
- `doc/examples/scripts/roger-beep.rrs`: upcoming modular EDGE,
  DELAY-STRETCH, ONESHOT, PLAYBACK and WATCHDOG chain with a persistent
  annotation. This example remains opt-in and not runnable until the
  sequencing and script-audio bindings land.
- Additional tests needed for moving connected nodes, trunk pair
  deletion, atomic import, mixed signal types, server authorization and
  stale page references.
