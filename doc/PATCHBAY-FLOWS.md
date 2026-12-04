# Patchbay Flows

Flows are visual grouping marks in the **client Routing patchbay**. They do not
own blocks, alter DSP, change wires, or grant new permissions.

## Create

Select one or more blocks (Ctrl/Shift-click or marquee), then right-click and
choose **Label Flow…**. Enter a name. The patchbay stores a stable flow ID,
name and member block IDs in the client database under
`audio.graph.flows.v1`. The translucent region follows the visible bounds of
its member blocks, while its separate header margin displays the label.

## Edit

Right-click **empty space inside a Flow region** (not directly over a block,
port or cable) for **Edit Flow**, **Edit Label…**, or **Delete Flow…**.

**Edit Flow** enters a temporary membership-selection mode. Each primary click
on a block toggles whether that block belongs to the Flow. No dragging, pin
operation, or ordinary control click occurs in this mode. A small floating,
always-on-top **Stop editing** button ends the mode, and its entire temporary
window is destroyed. Membership changes save immediately, including when a
Flow becomes empty. An empty Flow remains accessible from the **Flows**
submenu of the normal routing context menu.

**Edit Label…** edits only the visible heading. Long labels are ellipsized to
fit the separate header strip; the full name remains stored.

**Delete Flow…** requires confirmation and removes only the Flow's drawing,
label and membership. All blocks, ports, wires, audio and control state remain
untouched. If currently editing that Flow, deletion also closes its temporary
editing window.

Overlapping Flow regions choose the most recently added Flow at the clicked
position. Menus for actual blocks, ports and wires have precedence over Flow
background menus.

## Boundaries

Flows are organizational annotations, not subgraphs or script execution
containers. They do not move member blocks as a unit and cannot add shortcuts
around control/PTT authorization. Property schemas and inspector integration
are separate work.
