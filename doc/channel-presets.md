# Client Channel Memories

The client imports the reference `config/radio.channels.json` into its
`client.db` channel library on first startup. Debian/source installations
ship a read-only copy at
`/usr/share/rustyrig/channels/radio.channels.json`. The client stores the
system template's SHA-256 in SQLite and checks it on startup. An unchanged
file is skipped; a changed file is imported transactionally. Factory
deduplication compares group, name, frequency, mode, bandwidth, TX power
and notes, **not the JSON channel number/slot**. Matching content is skipped;
new content is added into a free slot if its preferred one is occupied.
Existing channel records and user edits are never overwritten by automatic
template imports or package upgrades. Manual JSON import retains its
separate checkbox-controlled matching-slot behavior.

The packaged reference now also includes SSTV (14.230/14.233 MHz USB), FT8,
FT4, CW QRP calling/activity centers, PSK31 and SSB calling/activity memories.
These are receive-oriented tuning suggestions, not guaranteed clear channels;
check band plans, privileges and propagation before transmitting. New entries
exercise checksum-triggered imports without overwriting stored memories.

Channel memories are **portable receiver presets**, not server-specific
settings. Each channel contains a group, numeric slot, display name,
frequency in Hz, mode, bandwidth in Hz, optional notes, and a stored
`tx_power` field. Storing TX power is for compatibility with the server
channel file; **applying a preset never keys PTT or changes TX power**.

## GTK editor

Open **Config → Settings → Channel Memories**, or use the main
**Panels (Windows) → Radio & Audio → Channel Memories** launcher. The latter
remains available before the panel has been opened for the first time.
This opens the resizable floating RustyRig editor; its Always on Top preference\nis saved independently for each user.

- Select a memory to populate its fields. Choose group and slot to create
  or overwrite a channel, then use **Save** or **Delete**.
- Memories appear as **expandable groups** with theme-matched alternating rows.
  Use **New Group**, **Rename Group**, or **Delete Group** (also available by
  right-clicking a group). Empty groups persist in `client.db`. Renaming a
  group moves all its memories to the new name transactionally. Deleting a
  group requires confirmation and moves its memories into permanent **Ungrouped**.
  Slot collisions are resolved by assigning free channel numbers, preserving
  every memory. Ungrouped also displays memories lacking a recognized group,
  and cannot itself be renamed or deleted.
- Drag a channel-memory row onto another group heading (or a memory within
  that group) to move it. The operation is atomic and preserves frequency,
  mode, bandwidth, notes and other metadata. Its slot number is retained if
  available, otherwise an unused destination slot is assigned. Ungrouped is
  also a valid drop destination; dragging group headings themselves does not
  change the group structure.
- **Copy from VFO** reads the active receiver/VFO frequency and mode, and
  numeric bandwidth when available, into a new unsaved memory in the chosen
  group (default `USER`). It finds a free slot, sets TX power metadata to 0,
  and focuses the editable name. The values come from the GTK VFO snapshot
  (rather than directly querying core state); unsupported width remains 0.
  CAT signal-strength readback is not treated as transmitter power.
  Existing memories are not overwritten.
- **Import JSON** provides an unchecked-by-default **Replace existing memories**
  checkbox. Unchecked, the import adds only missing group/slot entries and
  preserves all existing memories. Checked, matching group/slot entries are
  updated; unrelated memories are never deleted. Invalid files never
  partially alter the library.
- **Export JSON** writes the same `groups → numbered slots` JSON structure
  used by `config/radio.channels.json`. The server format's bandwidth is
  retained as a decimal string; optional `notes` is supported.
- To tune a receiver, use **Use Current Receiver** to copy the selected
  room/server/VFO, or choose the connected **Server** and enter its
  control **Room** (e.g. `#example-rig0` or `#sdr-...`), choose VFO A/B,
  and press **Apply to receiver**. A local SDR uses `&local-sdr` and
  doesn't need a server. Nothing is transmitted: tuning requests must
  still be accepted by the remote receiver's permissions and capabilities.

The library is shared by GTK, TUI/RustyScript and other client code. The
GTK panel does not need a particular receiver to be connected when editing
presets. It also does not silently retune when selecting a row.

## RustyScript API

These functions use exactly the same client SQLite library as the GTK
manager:

| Method | Result |
| --- | --- |
| `channel.list()` | Array of dictionaries (all memories) |
| `channel.get(group, slot)` | Dictionary or null |
| `channel.save(group, slot, name, freq_hz, mode, width_hz, tx_power[, notes])` | Boolean |
| `channel.delete(group, slot)` | Boolean |
| `channel.import(path, replace)` | Boolean (or script error) |
| `channel.export(path)` | Boolean (or script error) |
| `channel.apply(group, slot, room, vfo[, server])` | Boolean |

For example:

```rustyscript
channel.save("BEACON", 20, "WWV 10 MHz", 10000000, "AM", 12000, 0)
channel.apply("BEACON", 20, "#testsite-rig0", "A", "localhost")
```

The example script `rrscripts/channel-memories.rrs` uses the
new API and offers an independent script-created UI at `/memories`.

## Compatibility and behavior

Old channel libraries use:

```json
{
  "groups": {
    "BEACON": {
      "0": {
        "name": "WWV 2.5Mhz",
        "freq": 2500000,
        "bandwidth": "12000",
        "mode": "AM",
        "tx_power": 0
      }
    }
  }
}
```

The imported slot numbers and group names are preserved, including literal dots and backslashes in group names. The opt-in `librustyaxe` escaped-path APIs distinguish these from path separators. `bandwidth` may
be numeric or a decimal string. An additional optional `notes` field is
supported. JSON parsing and serialization use `librustyaxe`'s opt-in `json2dict_escaped()` and `dict2json_escaped()`, with no additional JSON dependency. Rebuild/install the latest librustyaxe headers and library before building this client branch. Import is limited to 4 MiB and 10,000 records.

Channel application is **RX control only**. For remote rigs, the client
sends the existing room-scoped frequency/mode/width CAT commands. The
local SDR uses its native tuner and receives frequency/mode only, never an
automatic passband-width command; the saved bandwidth remains available for
manual adjustment when supported. A connected remote SDR uses the existing
remote SDR VFO API, which currently accepts only its supported modes and
tuning range; unsupported presets fail rather than forcing a fallback.
No preset implicitly selects a transmit destination.

A returned true from apply means that the tuning commands were accepted
for sending, **not** that the receiving hardware has confirmed them.

## Tests

```sh
bash rrclient/tests/test_channel_presets.sh
make test
```

The standalone C regression test imports the exact server reference JSON,
checks WWV and Wasteland entries, exports and reimports, and verifies an
explicit receiver/VFO tuning request. Full builds and GUI tests still need
to be run on a system with RustyRig's development dependencies installed.
