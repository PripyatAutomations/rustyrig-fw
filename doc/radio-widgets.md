# Graph-owned radio widgets and tuning groups

Add a VFO, RF Waterfall or AF Waterfall under Routing > Add > Radio widgets.
The corresponding floating panel is created from the authoritative graph
snapshot, with independent persisted window geometry. Closing a panel hides
it; open the block's Properties or Open widget action to show it again.
Deleting the block removes the associated display and group membership.
The Window menu launchers also create graph blocks.

VFO dropdowns select a joined server/room/VFO or Follow active rig. Fixed
assignments persist independently of the chat selection. Right-click a
widget or its graph block > Tuning group to choose an existing group,
create a group, or rename/delete any group under Edit groups. Groups use
stable UUIDs. Their member list and shared tuning target are written in a
single SQLite setting; deleting a group clears all member assignments,
including windows that aren't open. VFOs return to their independent
selection after leaving a group.

A grouped RF waterfall follows its VFO's owning bridge/spectrum source.
It never chooses a different receiver if the target or its spectrum is
unavailable. A graph-owned RF waterfall without a group waits for assignment.
RF clicks target the group's exact VFO via the core event boundary and
do not change the selected chat, audio stream or PTT ownership.

AF is independent of RF and tuning metadata. The AF Waterfall block has
one 16 kHz mono S16LE PCM input and no output. Connect the intended source
or the output of an explicit mixer/resampler. No cable means no samples;
it never substitutes the currently heard audio. Group membership does
not create, move or remove audio cables. AF history is invalidated when
the input changes. The prior automatic AF panel is retired in favor of
explicit blocks.

VFO and RF blocks are control/display endpoints, not PCM sources. This
first version has no graph control pins on them. PTT and TX codec ownership
remain with the primary TX controls. A group's target must not silently
redirect a transmission. New radio blocks share the bounded utility slot
pool. The original active-rig VFO and RF convenience views remain available.

## Regression checks

Run `sh rrclient/tests/test_tuning_groups.sh` for persistent group rename and
removal, including absent members. GTK integration: add two VFO blocks and
two AF blocks; wire different 16 kHz sources, then change or disconnect one
cable. Each AF view must show only its own input. Group one RF and VFO on a
receiver, tune by clicking the RF view, then switch the group's VFO. The old
RF source must stop updating and no pending click may tune the new receiver.
Delete the group and restart; every member must be ungrouped and the blocks
must remain. Reconnect two server profiles and disconnect only one; the
other's RF source list must be preserved.
