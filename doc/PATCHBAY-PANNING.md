# Routing Patchbay — Panning

The client patchbay's **gear/settings → Panning** submenu configures the
smooth edge-auto-pan controller. These preferences are UI-only; no audio,
control, PTT, or routing state is changed by panning.

## Defaults

- **Auto-pan at canvas edges:** on. A selected block or group keeps moving
  naturally when dragged into the edge zone; releasing the drag stops it.
- **Auto-pan during area selection:** on. The selection rectangle can expand
  beyond the current viewport without releasing Shift-drag.
- **Pan when hovering at edges (no drag):** off. This optional mode waits for
  the configured hover delay, avoiding accidental navigation during ordinary
  pointer travel.
- **Edge zone:** 64 screen pixels.
- **Maximum speed:** 480 screen pixels/second.
- **Edge resistance:** 2.2. Higher values give more resistance near the
  inner edge of the zone; pointer movement close to the outer edge is faster.
- **Hover delay:** 500 milliseconds (only when idle-hover mode is enabled).

## Motion behavior

A single 16 ms main-loop timer advances the view while the pointer stays
near an enabled edge. Velocity eases smoothly toward a target derived from
the pointer's distance into the edge zone; diagonal travel is normalized to
the same speed limit. The drag's world-space coordinates are recalculated as
the canvas pans so the selected group stays under the pointer. The viewport
is limited to occupied graph bounds plus a small margin.

Hover auto-pan is optional, while manual background panning, block movement,
grid snapping, and normal wire gestures continue to use the existing paths.
Manual pan and Flow membership editing take precedence over auto-pan.
Leaving the canvas stops navigation, and destroying the canvas removes its
timer.

**Reset pan to origin** in the Panning submenu restores the standard viewport
offset. Panning preferences are persisted in the local client database under
`ui.patchbay.panning.*` and apply immediately. They do not modify saved
block positions.
