# Shared patchbay renderer ownership

RustyRig uses a **single GTK3 graph renderer** maintained in
`librustyaxe/librustyui`. Do not add new renderer geometry, type colors,
socket label layout, cable paths, faceplates, hit testing or auto-layout
algorithms to `rrclient/gtk/gtk.audio-routing.c` or
`rrclient/gtk/gtk.server-routing.c`.

The shared implementation is in
`librustyui/gtk.patchbay.render-impl.h`, with public declarations in
`librustyui/gtk.patchbay.render.h`. `librustyui/patchbay.wire.h`
provides the same wire geometry to drawing and picking.

The legacy files `rrclient/gtk/gtk.graph.c`, `gtk.graph.h` and
`gtk.wire-sag.h` are **compatibility wrappers** for installed client code.
When adding a new faceplate, port presentation, Rackbay rendering feature,
or geometry fix, change `librustyaxe` first.

Client Routing and SrvRouting still adapt their own data models into
`rr_gtk_graph_node_t` / `rr_gtk_graph_edge_t`; these view snapshots
are rendered through the same shared painter. The hosts keep the
device/SDR inventory, access control, live/staged operation policy,
server selector, persisted graph state and script instance ownership.
Rendering must not implicitly transmit, instantiate hardware, or run
RustyScript inside DSP callbacks.

The renderer is configured explicitly through
`rr_gtk_graph_set_appearance(style, decoration)`, which avoids reading
a RustyRig configuration singleton in RustyUI. Script/graph pin-role IDs
are numeric-compatible, but the painter does not include RustyScript headers.

For another application, compile exactly one translation unit including
`<librustyui/gtk.patchbay.render-impl.h>` or link the optional
`librustyui-gtk` library, then call `rr_gtk_graph_draw(...)` on your
view objects. The implementation retains its GPL-2.0-only licensing.

**Still to migrate:** the large, host-specific canvas controllers
`gtk.audio-routing.c` and `gtk.server-routing.c` contain separate
interaction, persistence and page-handling implementations. Their shared
zoom, menu and page-color utilities have started moving to RustyUI,
but they are **not yet** instances of one reusable patch editor controller.

Portability compilation is checked by
`librustyaxe/.github/workflows/gtk-patchbay-renderer.yml`.
RustyRig's existing graph shape, layout and server-routing tests remain
necessary before packaging or releasing.
