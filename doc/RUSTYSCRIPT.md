> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/reference/scripting/native-ui.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# RustyScript reference — RustyRig integration

**New to RustyScript?** Start with the illustrated, chapter-by-chapter [RustyScript beginner guide](RUSTYSCRIPT-START-HERE.md). This page is the detailed language/API reference.

*Reviewed for the widget API documentation update in December 2026.*
This document describes the implemented RustyRig host interface, including
known limits; it does not imply every code path has been build- or
runtime-tested. The host-native API continues to evolve and should be
treated as experimental until the API conformance gate is complete.

RustyScript lives in the **PripyatAutomations/librustyaxe** repository as
a separately installed `librustyscript` shared library. `rrclient` and
`rrserver` load it when `pkg-config librustyscript` is available at build
time. Without the development package, they build without script support.

Install the current librustyaxe source tree with `make install`, or build
the `librustyscript1` and `librustyscript-dev` Debian packages first.

For UI scripting, start with the [canonical first-class widget and packing
API reference](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md)
for `widget`, `ui.*.create`, handle methods, lifetime and the two
factory signatures. Then use the [RustyRig UI and event reference](RUSTYSCRIPT-UI.md)
for concrete widget kinds, events, dialogs, panel commands and backend
limitations. The shared [RustyScript interpreter reference](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/README.md)
documents language syntax; this document describes host-native functions.
The [handbook source map](HANDBOOK-SOURCES.md) identifies canonical chapters
to avoid duplication when generating the user handbook.

## Source and build separation

RustyScript has separate application host implementations:

- `rrclient/script.c` → `build/rrclient/script.o`: client lifecycle, UI panel bindings, and client-specific script natives.
- `rrserver/script.c` → `build/rrserver/script.o`: server lifecycle and server-owned script bindings.
- `rrscript/host.c` → `build/{rrclient,rrserver}/rrscript/host.o`: shared, frontend-independent script loading, event subscriptions, and VM lifecycle.

The client and server **do not compile the same file as their respective
host implementation**. They each register their own capabilities into the
shared script loader, which contains no GTK/frontend dependencies.
The RustyScript interpreter itself remains in `librustyaxe/rustyscript/`.

## Mandatory documentation for slash commands

Every RustyScript slash-command registration **must** include a short
human-readable description between its command name and handler:

```c
script("/example", "Explain what this command does", {
    log.info("Example invoked")
})
```

The parser accepts **only** `script("/name", "Description", { ... })`
for commands. The description is mandatory, nonblank, single-line,
plain text, at most 160 bytes, and appears in the client's
`/help` under `*** SCRIPT COMMANDS ***` with the script's
relative filename. Omitting it causes a parser/validation error and
prevents that script from loading; failed reloads preserve the
currently working registration. The section reflects only active,
reachable local script commands and updates after script load, reload
and unload. Built-in commands take precedence if names conflict.

Scripts that register only event handlers, typed functions, or hotkeys
do **not** need command descriptions. Registering commands is not
a way to reserve names: choose a unique slash command distinct from
built-in client commands.

## Script directories and autoload

`security.scripting.path` configures a **script root**, not the autoload
directory itself.

- Client: `$XDG_CONFIG_HOME/rustyrig/scripts` (usually
  `~/.config/rustyrig/scripts`)
- Server: `/etc/rustyrig/scripts` (local administrator-managed scripts)

The client package ships `ascii-art.rrs` (`/artwork`), `hf-conditions.rrs`
(`/hf`) and `callsign-az.rrs` (`/az`, `/callbook`) in
`/usr/share/rustyrig/scripts/client/autoload/`. These load automatically
without a per-user copy. A matching user script takes precedence over an
administrator or packaged script; upgrades never overwrite user scripts.

The client callsign workbench is opened with `/az` or `/callbook`. Enter
A and Z callsigns, press **Lookup**, or enter Maidenhead/WGS-84 locations
directly. Blank A uses the configured `site:coordinates` or
`site:gridsquare`. The panel displays great-circle kilometers, miles,
forward azimuth and reverse azimuth. The existing `/call` (alias of
`/qrz`) and `/grid` chat commands remain available.

RustyScript clients may call `callsign.lookup(call)` or
`callsign.grid(locator_or_coordinates)`; each queues the existing command
on the client core context. Both local and remote callsign-lookup replies
emit `event client.lookup.line` with `text` and optional
`status`, `callsign`, `field`, `value`, or `done`. Local helper
completion also supplies `success`. `geo.path(from, to)` returns a
dictionary containing `distance`, `azimuth`, `reverse`,
`from_grid`, `to_grid` and `approximate`, or `null` on invalid
input. These calculations reuse the shared Maidenhead/WGS-84 resolver
and great-circle helpers; no external geocoding API is required.

Place scripts in an `autoload/` subdirectory to load them when the process
starts. Only immediate `*.rrs` files are loaded, in lexical filename order;
the parent directory and any other subdirectories are **not** executed.

```text
scripts/
    helper.rrs
    autoload/
        10-hello.rrs
        20-watcher.rrs
```

`helper.rrs` is retained but is not loaded. At startup, both hosts
create the configured scripts root and its `autoload/` subdirectory if
missing. Newly created directories use mode `0700` for rrclient or `0750`
for rrserver (subject to the process umask); existing permissions are left
unchanged. The process must have filesystem permission to create them.
Failures are reported in the `scripting` log and do not abort startup.
After adding a script to `autoload/`, restart `rrclient` or `rrserver`,
or use the appropriate script load command.

When autoload scripts fail, RustyRig logs each filename and failure detail at
`LOG_CRIT` under the `scripting` subsystem. The GTK client also displays a
single **RustyScript startup errors** dialog after autoload, with a scrollable,
selectable error report and a shortcut to the Scripts Manager. Failures do not
abort client startup or prevent other scripts from loading. Runtime invocation
failures and manual script load/reload errors are also logged at `LOG_CRIT`.
Without a graphical frontend, the errors remain available in the client log.

After startup, normal command, hotkey and external-event handlers wait
for their trigger. Two **per-script lifecycle events** are exceptions:

```c
event script.init {
    log.info("My script loaded")
    ui.panel("my-controls", "My Controls")
    ui.add("my-controls", "slider", "level", "Level", "0:100:5:50")
}

event script.fini {
    log.info("My script is unloading")
    // Optional explicit cleanup; all script-owned UI and timers are
    // released automatically immediately afterward.
}
```

`script.init` runs exactly once when that script is successfully activated,
whether via autoload, manual load or reload. `script.fini` runs exactly once
before its VM is torn down on unload, successful reload or host shutdown.
On reload the outgoing script's `fini` runs **before** the new script's
`init`. If a replacement fails to parse or register, the old script remains
loaded and neither lifecycle transition occurs. A script that never
successfully activates receives neither lifecycle callback.

These are **not published on the global event bus**; another script cannot
subscribe to them to observe someone else's lifecycle. Lifecycle handlers
execute synchronously and cannot be used as background jobs. Script-owned
widgets and timers are automatically reclaimed after `fini`, even if the
script does not explicitly call `ui.destroy` or `timer.cancel`.



The client provides these local commands, even when disconnected:

```text
/script list
/script load helper.rrs
/script unload helper.rrs
/script reload helper.rrs
/script reload autoload/10-hello.rrs
/script debug
```

A simple name searches the script root first, then `autoload/`.
Use `autoload/name.rrs` to select an autoload script explicitly.
`list` shows script filenames with their loaded/available status.
`reload` parses the replacement before unloading the old version;
a syntactically invalid replacement leaves its previous handlers active.
`unload` unregisters the script's commands, hotkeys and event subscriptions.
Files are never deleted by these operations.

`/script` is exclusively for **local rrclient scripts**. It never sends
script commands to a connected server.

### GTK Scripts manager

The main GTK toolbar has a **Scripts** button. It opens a floating local
file browser rooted in `security.scripting.path` (or
`~/.config/rustyrig/scripts` by default). The list shows relative script
filenames and **Loaded** / **Available** status. The reusable browser widget
(`rrclient/gtk/gtk.local-browser.[ch]`) provides a caller-defined action
toolbar, selection and status columns for future local file managers.

- **Load** registers the selected script's handlers; **Unload** unregisters
  them. **Reload** is enabled only when the selected script is loaded, and
  parses the replacement before removing the old handlers.
- **Edit** opens the existing GTK local file editor. Saving does not reload
  a running script automatically; choose **Reload** to apply edits.
- **Move / Rename** accepts a path relative to the script root. Use
  `autoload/name.rrs` to put it under autoload. Loaded scripts are unloaded
  before the move and loaded at the new path; an unsuccessful file move
  restores the old loaded script.
- **Delete** confirms first and unloads before removing a file. The manager
  does not traverse symlinks and refuses overwriting existing destinations.
- **Refresh** rescans the directory and updates loaded status.

Only immediate `.rrs` filenames in the root or `autoload/` are accepted
by the runtime; the browser may display other nested `.rrs` files, but
script operations are disabled for unsupported paths. Scripts in
`autoload/` will load again on the next client startup even if manually
unloaded during this session. Without optional RustyScript support the
manager remains available for file editing, but runtime actions are disabled.

Server script management is separate, under the authenticated administrative
command channel. Administrators can use `/admin script-list`,
`/admin script-load <name.rrs>`, `/admin script-unload <name.rrs>`, and
`/admin script-reload <name.rrs>` when connected to that server.
Server operations require `admin|owner` authorization, operate only on files
already present in the server's configured scripts directory, and provide no
remote upload functionality.

For example, in the client:

```sh
mkdir -p ~/.config/rustyrig/scripts/autoload
cat > ~/.config/rustyrig/scripts/autoload/hello.rrs <<'EOF'
script("/hello", "Run hello-world example", {
    log.info("Hello from RustyScript")
});
EOF
```

Restart `rrclient` and type `/hello` into any appropriate chat/status
input. Check the client logs under the `scripting` subsystem.

For the server, install the same script syntax in
`/etc/rustyrig/scripts/autoload/`, owned/managed by an administrator,
then restart `rrserver`. Server scripts currently support event
subscriptions; their registered slash command bindings cannot yet be
invoked by remote users. The server supports admin-only management of
existing files through the authenticated admin protocol, but has no
script upload endpoint.

Scripts are trusted code running in the host process. They can access
files readable/writable by the host OS account and should be installed only
from trusted sources.

## Filesystem primitives (client and server)

User-owned and administrator-installed RustyScript handlers can use
`file.read(path)`, `file.write(path, text)`, `file.append(path, text)`,
`file.list(directory)`, `file.exists(path)`, `file.copy(from, to)`,
`file.rename(from, to)`, `file.remove(path)`, `file.mkdir(path)`, and
`file.rmdir(path)`. All accept normal local filesystem paths, not remote
cluster filenames. `file.mkdir` creates missing parents. `file.rmdir`
requires an empty directory; `file.remove` removes files. `file.list`
returns a newline-separated string of immediate directory entries.

`file.read` returns a UTF-8 string for a regular file up to 1 MiB;
`file.list` limits returned filenames to 64 KiB and `file.copy` handles
regular files up to 16 MiB. File writes and destructive operations use the
same permissions as the host process; these are *not* sandboxed APIs. They
do not grant network privileges or remotely change server access rights.


## Scriptable routing objects (experimental)

Native I/Q oscillators are the first exposed kind in the generic
`routing.block.*` API. These methods enqueue typed requests in the client
core domain; a `true` return means submitted, **not** a confirmed render
or hardware operation. Pin-level output connections are supported for oscillators;
graph snapshots and lifecycle notifications for other block types remain
future additions.

```c
routing.block.create("oscillator", 1, 136.5, -18, "sine")
routing.control.set("control.ctcss", 123.0)
routing.connect("control.ctcss", "osc.1.frequency")
routing.connect("osc.1.I", "tx.mix")
routing.connect("osc.1.Q", "proc.lv2.1.in.R")
routing.block.set("osc.1", "frequency", 123)
routing.disconnect("osc.1.I", "tx.mix")
routing.block.remove("osc.1")
```

Frequency, level (dBFS), and waveform each have a typed green numeric
input. A connected numeric control overrides that property; the saved
oscillator setting remains the fallback. Disconnecting a control restores
the fallback without restarting oscillator phase. Use
`routing.control.set("control.NAME", number)` for live, nonpersistent
updates; Routing → Add → Numeric Control creates a reusable saved source.
An oscillator is **not connected to a speaker, microphone, TX mixer or radio**
just because it was created. Its `I` and `Q` output pins are connectable
to `rx.mix`, `tx.mix`, `hq.mix`, `proc.lv2.N.in.L`/`.R`, or
`modemN.rx`. Both the GTK Routing view and RustyScript send the same
core-domain connection requests. The named mixer must already be available;
LV2 processors and modems must exist before being connected. TX mixer
connections remain subject to existing interlocks and do **not** key PTT. For server-side RF DDS devices, a future hardware
provider uses compatible controls without claiming to generate client audio.

## Script-controlled soundboard pads

Client scripts can use `soundboard.request(action,board[,value[,value]])` to
request operations on the existing C-owned audio soundboard. Supported calls:

```c
soundboard.request("add", 1, 4, 4)
soundboard.request("file", 1, 1, "/home/user/Music/cue.ogg")
soundboard.request("select", 1, 1)
soundboard.request("trigger", 1, true)
soundboard.request("trigger", 1, false)
soundboard.request("play", 1, 1)
soundboard.request("size", 1, 6, 4)
soundboard.request("remove", 1)
```

Boards are 1..8, pad indices are 1..64, and grids are 1..8 rows and columns.
`soundboard.info(slot)` returns a dictionary with `slot`, `columns`, `rows`,
and `selected`, or `null` when the board does not exist. The file operation
accepts absolute Ogg, WAV, or MP3 paths; actual file existence and decode
success are checked when played. Requests are asynchronous; scripts cannot
bypass routing or PTT interlocks.

Packaged `soundboard.rrs` is installed under the client autoload directory.
It creates one script-owned colored pad widget per live soundboard, rooted
in Routing/Srv Routing rather than the main chat workspace. On startup it
enumerates restored boards; `soundboard.changed` events create, resize, and
remove the corresponding panel. Add Soundboard and double-click on a node
select the same scripted controls. A native GTK panel remains available if
the scripting host is unavailable. `ui.background(id, "#RRGGBB")` gives
each pad a distinct color without exposing GTK or CSS to scripts.
`select` changes the pad without playback; `trigger` reacts to rising edges;
`play` issues a one-shot playback request.

## Live Boolean routing graph

The C control graph remains authoritative. These RustyScript calls edit the
same saved Boolean gates and wires used by the GTK Routing canvas; they do
not instantiate a VM-local graph. UI drawing and actual PTT authorization
remain separate from script execution.

```c
string source = routing.logic.create("TRUE")
string gate = routing.logic.create("AND")
routing.logic.connect_ports(source, "out_a", gate, "in_a")
routing.logic.move(gate, 320, 160)
routing.logic.set(source, true)
bool high = routing.logic.state(source)
array blocks = routing.logic.blocks()
array wires = routing.logic.wires()
routing.logic.disconnect_ports(source, "out_a", gate, "in_a")
routing.logic.remove(gate)
routing.logic.remove(source)
```

`routing.logic.create(kind)` returns a stable block ID. Supported kinds are
the existing Boolean gate names (AND, OR, XOR, NAND, NOR, XNOR, NOT),
plus TRUE and FALSE constant sources. `routing.logic.configure(id,kind,inputs)`
updates a gate without dropping connected pins; NOT takes exactly one
input. `routing.logic.connect(from,to,pin_index)` and
`routing.logic.disconnect(from,to,pin_index)` are zero-based alternatives
to the named-port operations. `routing.logic.state(id)` returns `null`
for an invalid/stale signal. All updates use the normal C graph validation
and persistence, including cycle rejection. A successful Boolean return
means the graph mutation succeeded, not that any physical PTT action occurred.

This API currently covers the Boolean graph. The broader typed patchbay
topology API is in `librustyscript/patchbay.h` and still needs to be
adopted by the audio/serial frontend and backend providers before a script
can wire every block family through the same generic interface.

## Initial registration syntax

```c
script("/hello", "Run hello-world example", {
    log.info("A user invoked /hello")
});

hotkey _&^X {
    log.info("Shift+Alt+Ctrl+X")
}

event irc.privmsg {
    log.info("IRC message received")
}

event talk.msg {
    log.info("RustyRig chat message received")
}
```

`_` represents Shift, `&` Alt, and `^` Control. Braces are required.
The client dispatches script commands only when the name does not shadow an
existing built-in command; existing built-ins take precedence.
GTK dispatches custom script hotkeys after its priority shortcut handling.
The server has no hotkey dispatcher; server scripts can register event handlers.

Event data is passed as a typed `event` dictionary. IRC PRIVMSG handlers get
`event.text`, `event.nick`, and `event.room`/ `event.target` aliases
for the corresponding `talk.*` fields. The native `talk.msg` event remains
available on both sides.

Loading a script only registers handlers; it does not run them.
The initial interpreter supports scalar/dictionary values, local declarations,
arithmetic, `if`/`else if`/`elsif`/`else` with mandatory braces, equality comparisons and
registered native calls. `log.info()` and `log.warn()` are initially exposed.

**Not implemented yet:** strict typing for all variable assignments/returns,
automatically persisted script variables (distinct from explicit client settings), `async`/`await`,
`try`/`except`/`success`/`finally`, built-in `exec()` or `subproc`,
the full routing/pipeline/control APIs, workspace restoration, and server invocation
of slash-command bindings. Some UI primitives are already implemented.
Function declarations and arrays are supported; source registration checks
braces but many handler/function body errors are still deferred until invocation.

## Core API reference (November 22, 2026)

All native functions below execute in the current script process. Client and
server share the core APIs; the extra client bindings require rrclient and
some require GTK. Values passed to APIs must have the documented types.

| Core function | Returns / behavior |
|---|---|
| `log.info(text)`, `log.warn(text)` | Write a string to the scripting log and diagnostic console |
| `string.regex(text, pattern)` | Boolean GLib regular-expression search (not automatically anchored) |
| `string.chr(number)` | One-character string for ASCII codes 1–127, including IRC control codes 3 and 4 |
| `string.slug(text)` | Filename-safe ASCII result, up to 48 characters; other bytes become underscores |
| `string.hash(text)` | First 32 hexadecimal characters of the SHA-256 checksum |
| `string.length(text)` | **Byte** length of a UTF-8 string, not Unicode code-point count |
| `string.slice(text, start[, length])` | Byte-offset substring; negative positions/lengths produce an empty string |
| `string.line(text, index)` | Zero-based line, or `null` when out of range |
| `string.lines(text)` | Number of nonempty-length line segments (trailing newline adds no extra segment) |
| `string.str(value)` | Convert string/integer/float/boolean to text; unsupported types become empty text |
| `time.now()` | Unix epoch **milliseconds** |
| `time.stamp()` | Local time string `YYYYMMDD-HHMMSS` |
| `env.data_dir()` | GLib user data directory (`$XDG_DATA_HOME` or system fallback) |
| `state.get(key)` | Copy value from current namespace, or `null` |
| `state.set(key, value)` | Set value (including dictionaries); `null` removes a key |
| `state.use(name)` | Select named shared namespace; `""` selects private script state |
| `state.namespace()` | Current namespace, or empty string for private |
| `state.namespaces()` | Newline-delimited names of shared namespaces created in this host |
| `state.keys()` | Newline-delimited keys in the current namespace |
| `timer.after(id, milliseconds)` | One-shot timer; reusing ID replaces the previous timer |
| `timer.every(id, milliseconds)` | Repeating timer; reusing ID replaces the previous timer |
| `timer.daily(id, seconds_of_day)` | Fire once per local day at seconds 0..86399 after midnight |
| `timer.dawn(id, latitude, longitude, offset_seconds)` | Fire at civil dawn plus signed offset |
| `timer.dusk(id, latitude, longitude, offset_seconds)` | Fire at civil dusk plus signed offset |
| `timer.cancel(id)` | Cancel a timer owned by this script |

Timers accept numeric delays between **100 and 86,400,000 milliseconds**;
timer IDs are 1–63 bytes and are **script-local**, even with shared state.
Timer callbacks arrive as `event ui.timer` with `event.id` and only
fire for the script that registered them. They are cancelled on unload.
Daily uses the host's local clock (including its timezone/DST setting).
Solar events use explicit coordinates (latitude -90..90, longitude -180..180,
positive east), with offsets of +/-86400 seconds. If dawn or dusk does
not occur on a polar day, no event fires. Calendar triggers do not replay
past events on script load or resume. All timer events still require normal
hardware/output authorization if used to control station equipment.
The shared `global` state lasts only until the client/server script
host exits; it is not persistent storage.

| Client-only function | Returns / behavior |
|---|---|
| `setting.get(key)` | String from client settings database, or `null` |
| `setting.set(key, value)` | Persist string, numeric, or boolean value; values are read back as strings |
| `chat.send("#room@network", text[, tag[, interval_ms]])` or `chat.send(rooms[], text[, tag[, interval_ms]])` | Queue into one or more joined rooms through any connected IRC/RustyRig profile; returns whether all destinations enqueued. Explicit interval 0 selects caller-managed pacing; otherwise normal flood control applies |
| `chat.cancel(tag)` | Remove this script's unsent queued messages with the supplied tag |
| `routing.block.create("oscillator", slot, hz, dbfs, waveform)` | Create/update one native I/Q oscillator (slots 1–8; waveform `sine`, `square`, `triangle`, `saw`); unconnected by default |
| `routing.block.set("osc.N", property, value)` | Configure an existing oscillator's `frequency`, `level` or `waveform` without changing its phase |
| `routing.block.remove("osc.N")` | Remove a native oscillator |
| `routing.connect("osc.N.I|Q", destination)` | Connect one I/Q source to a compatible mixer bus, LV2 effect input, or modem RX |
| `routing.disconnect("osc.N.I|Q", destination)` | Disconnect a specific sink (or use `"all"` to disconnect every consumer of that pin) |
| `routing.control.set("control.NAME", number)` | Update a numeric signal source without writing to persistent settings (suitable for modulation) |
| `routing.connect("control.NAME", "osc.N.frequency|level|waveform")` | Patch a live numeric signal to one oscillator control-input pin |
| `routing.disconnect("control.NAME", "osc.N.frequency|level|waveform")` | Remove the numeric override; restore its configured fallback |

| `window.find(pattern[, location])` / `panel.find(...)` | Look up existing panel (GTK only) |
| `window.move(id, location[, x, y])`, `window.zoom(id, percent)`, `window.opacity(id, percent)` | Change panel placement/display (GTK only); `panel.*` aliases available |
| `ui.*`, `gui.*`, `control.val/set` | Build and control logical UI widgets; see [RustyScript UI model](RUSTYSCRIPT-UI.md) |

Destination strings use **`#room@network`** (or `&room@network`) where `network` is the configured client connection/profile name, whether IRC or RustyRig WS. The legacy `profile|room` form still works. You may pass an array literal such as `["#hamradio-test@efnet", "#test@rig-profile"]` or a `char rooms[][]` variable. The optional tag defaults to `"message"`; the array limit is 32 rooms and sends are queued independently to each already-joined room. A failure may mean earlier destinations were queued; check the boolean result. The default chat interval is **1,000 ms** and explicitly supplied intervals
must be **100–10,000 ms**. A tag is 1–40 bytes and belongs to the script's
generation, preventing another script from cancelling its queued lines.
The target must already be an open chat or query. `setting.*` keys are
stored using the client `script.` prefix and survive restarts; do not use
them for temporary events or large buffers.

### Filesystem API

`file.read/write/append/exists/list/rename/remove/mkdir/rmdir/copy` are
available to both hosts. See the [filesystem section](#filesystem-primitives-client-and-server)
for path handling, size limits, and access warnings. These calls act with
the process's OS privileges, including when evaluated in the debugger.

### Value assignment, managed references, and const

RustyScript uses familiar C-style declarations, including `char rooms[][] = ["general", "radio"]`. The older `char[][] rooms` spelling remains accepted for compatibility. Text is represented by strings; a single character can be written as a one-character string.

`=` makes a value copy, including recursively copied arrays and dictionaries. `:=` binds a managed reference to an **existing variable**; assigning through that reference updates its original storage. The binding can be redirected with another `:=`. Neither operator exposes an address, and reference storage remains alive while any binding owns it.

```c
int a = 10;
int copy = a;
int alias := a;
copy = 20;      // a is still 10
alias = 30;     // a becomes 30

int other = 100;
alias := other;  // Rebind, not a value copy
alias = 200;     // other becomes 200

const int limit = 5;
const int view := a;
a = 40;         // Allowed, view observes 40
view = 50;      // Error: const binding
```

`const` is read-only **through the binding**, not a global freeze of the underlying value. A mutable reference cannot bind to a const variable; a const reference may bind to a mutable variable. Const references cannot be rebound. Const declarations require an initializer. Reference binding to expressions or temporary values is rejected.

**Current implementation:** managed, reference-counted variable storage and
user-defined typed functions with variable parameters passed by reference.
Expressions/literals become temporary parameter values. Const arguments cannot
be passed to mutable parameters. Host-native functions retain their existing
value-copy API. Nested member mutation and recursively enforced const are not
yet supported, nor is a cyclic tracing GC. See below for available statistics.

## While loops

### Switch and collection iteration

A `switch` selects the first matching braced case. Cases never fall through,
and comma-separated values can share a case. A `default` arm, if present, must
come last. Switch comparisons are strict (no implicit numeric coercion).

```javascript
switch (event.action) {
    case "rig", "device" {
        log.info("Resource changed")
    }
    case "end" {
        log.info("Catalog complete")
    }
    default {
        log.warn("Unknown action")
    }
}
```

`foreach` works with arrays or dictionaries. Dictionary iteration supports a
key and a value variable. Iteration snapshots both keys and values at entry,
so changes to the original collection do not affect the current traversal.
Iteration variables are scoped to the loop. The existing while-loop iteration
limit also applies.

```javascript
foreach (item in rooms) {
    log.info(item.name)
}
foreach (key, value in settings) {
    log.info(key + " = " + string.str(value))
}
```

`break` exits the innermost loop or switch; `continue` skips to the next loop
iteration (including when used inside a nested switch). All bodies require
braces. C-style `for` loops and `collection.foreach(...) { }` are not yet part
of the language.

Condition-controlled loops use a parenthesized condition and mandatory
braces. RustyScript re-evaluates the condition before each iteration.

```c
int slot = 1
while (slot <= 8) {
    log.info(string.str(slot))
    slot++
}
```

A `return` exits an enclosing function or handler, including from
inside a loop. `break` exits the innermost while loop; `continue`
skips the rest of that loop body and rechecks its condition.
Both keywords are invalid outside a while loop. RustyScript intentionally
has no `for` loop.

Each while loop defaults to a limit of **1,000 iterations**. A script
requiring more can declare an override at the top of its source file,
before any script code:

```c
// rustyscript: while_limit=5000
```

A leading `# rustyscript: while_limit=5000` is also accepted.
The allowed range is **1–1,000,000**. Zero, overflow, unknown or
duplicate directives reject the new script; the last successfully loaded
version remains available. The limit applies independently to each while
loop, not as one lifetime-wide counter. A failing loop reports its limit.

Declarations currently use function-level scope, so initialize repeatedly
updated loop variables outside the body.

## Mutation operators

RustyScript supports `++` and `--` in prefix and postfix forms,
plus `+=`, `-=`, `*=`, and `/=` for existing mutable variables.

```c
int slot = 1
slot++
++slot
slot += 4
slot -= 1
slot *= 2
slot /= 2
```

Prefix increments return the new value; postfix increments return the old
value when used in expressions. Numeric operations support `int` and `float`,
`+=` also accepts string concatenation, and division yields a `float`.
They honor managed aliases (`:=`) and reject writes to `const`.
Dividing by zero raises a runtime error without changing the variable.

## Execution and language limits

The current interpreter supports `int`, `float`, `bool`, `char`,
strings, `char rooms[][]` array variables, array literals (`["a", "b"]`), and `dict` values; local declarations/assignments,
arithmetic, comparisons, property access (`event.room`), synchronous
native calls, and `if`/`else if`/`elsif`/`else` blocks. Curly braces are mandatory for
conditionals; semicolons are optional separators. Line comments may use
`//` or `#`; block comments use `/* ... */`. Scripts register
`script("/command", "Describe this command", { ... })`, `hotkey ... { ... }`, or
`event name { ... }` handlers. Top-level registrations do not run
their bodies until dispatched.

The debugger's snippet evaluator has a persistent **console-local**
variable scope. Use a single expression for its displayed return value,
or statements/declarations to modify console-local variables. It is
**not** a full JavaScript REPL: no JavaScript objects, DOM, breakpoints,
stepping, async execution, or direct reads of another VM's local stack
variables. Use the read-only `debug.*` helpers to inspect another script's
published `state.*` values.

### Functions and runtime memory

Define functions at the top level of a `.rrs` file, alongside command/event
registrations. Parameters are managed references to the caller's variables
by default, with no `ref` annotation needed. Arguments that are expressions
or literals become temporary values. `const` parameters prevent writes and
cannot be bypassed by passing a const variable to a mutable parameter. Calls
are limited to 64 nested frames.

```c
void increment(int value) {
    value++;
}

int square(const int value) {
    return value * value;
}

script("/counter", "Increment demonstration counter", {
    int n = 4;
    increment(n);  // n is 5
    log.info(string.str(square(n)));
});
```

A ready-to-load [functions and references example](../rrscripts/functions.rrs)
demonstrates copy assignment, reference binding, const parameters, and
memory accounting. Load it with `/script load functions.rrs` and invoke
`/references`.

Top-level functions are available to all handlers in the same script VM.
Assignments with `=` copy values; `:=` binds an alias; writing `=` through
a reference updates its shared target. Function return values are copied,
not returned as references. Native host functions currently accept value
copies, so they do not mutate script arguments.

`runtime.memory()` returns a dictionary with `used`, `peak` (managed
bytes), `objects`, `allocations`, `releases`, `references`, and a
`gc` dictionary containing `collections`, `requests`, and `reclaimed`.
`runtime.gc.collect()` requests collection and returns zero with the
current acyclic reference-counted storage model. Currently `gc.collections`
is zero, `gc.requests` counts explicit requests, and `gc.reclaimed`
counts cells released when their last reference disappears. Values include
copied strings, arrays, and dictionaries; byte accounting does not include
host-native allocations. A tracing cycle collector is not implemented
because managed references cannot currently form reference cycles.

```c
dict memory = runtime.memory();
log.info("Managed bytes: " + string.str(memory.used));
log.info("Managed peak: " + string.str(memory.peak));
```

### Debugger inspection API

| Console function | Result |
|---|---|
| `debug.scripts()` | Newline-separated list of loaded script names |
| `debug.namespaces()` | Newline-separated shared namespaces |
| `debug.keys("script.rrs")` | Keys from that loaded script's current state namespace |
| `debug.state("script.rrs", "key")` | Its current state value |
| `debug.keys("@global")` | Keys directly in the shared `global` namespace |
| `debug.state("@station.audio", "gain")` | Value from a specifically named shared namespace |

Inspecting a script does **not** run its handlers. The console itself uses
an independent VM and can join namespaces with `state.use(name)`. Thus
`state.set` from the console intentionally changes shared state, while
`debug.state` is read-only. String lists are newline-separated, rather
than arrays (array support is not implemented yet).

## Callsign decode events

When a client-local modem decoder (FT8, Olivia, PSK, etc.) decodes a message
containing the operator's callsign or a configured watched callsign, RustyRig
publishes **`event watch.callsign`** to RustyScript. This source-neutral name also allows other future callsign monitors to publish the same event. For modem decodes, matching happens in the client core regardless of whether the GTK Terminal tab is visible.
The existing watched-calls database filters by mode and RF band, including
the `Any` wildcard. Callsigns are matched case-insensitively as complete
tokens, not substrings. The My callsign field in the Terminal toolbar is now
stored as `modem.my_callsign` in client settings and reused after restart.

```c
event watch.callsign {
    if (event.kind == "own") {
        log.info("My callsign heard: " + event.callsign + " " + event.text)
    } else {
        log.info("Watchlist hit: " + event.callsign + " " + event.text)
    }
}
```

Each matching watchlist entry produces a notification with `kind="watchlist"`;
matching the user's callsign produces `kind="own"`. A single decode may
produce both if the callsign is also on the watchlist.

| Event field | Description |
|---|---|
| `event.callsign` | Matched callsign, retaining the configured case |
| `event.kind` | `"own"` or `"watchlist"` |
| `event.text` | Decoded text, without FT8 JSON envelope |
| `event.raw` | Original worker decode record (including JSON when supplied) |
| `event.time_ms` | Client timestamp in Unix epoch milliseconds |
| `event.own` | Boolean, true for the operator callsign match |
| `event.origin` | Producing subsystem, currently `"modem"` |
| `event.modem` | Local modem identifier, e.g. `modem1` |
| `event.audio_source` | Exact receiver/audio stream feeding the decoder |
| `event.vfo_uuid` | Source VFO resource UUID, if known; empty otherwise |
| `event.rig` | Rig room name such as `dsmiia00-rig0`, if established by the RX stream |
| `event.model` | Rig model such as `FT-891`, resolved from its catalog owner where available |
| `event.server` | Connection/profile providing the source stream, if known |
| `event.engine` | Decoder engine (`ft8`, `olivia`, `psk`) |
| `event.mode` | Normalized mode used for watchlist matching (e.g. `FT8`) |
| `event.band` | RF amateur band name, or empty if unavailable |
| `event.frequency_hz` | RF dial frequency (integer Hz; 0 if unavailable) |
| `event.source` | Source audio stream identifier |
| `event.slot` | Local decoder slot, starting at 1 |
| `event.watch_id` | Watched-call database row ID; 0 for own-callsign matches |
| `event.audio_hz`, `event.dt`, `event.sync_score`, `event.snr` | Optional decoder-provided metrics, included when present; numeric worker values remain numeric, string worker values remain strings |

The [callsign-alert example](../rrscripts/callsign-alert.rrs) begins with
an easy configuration block: a `const char rooms[][]` array of `#room@network`
destinations (default `#hamradio-test@efnet`), a popup toggle, a room
announcement toggle, and a 30-minute per-callsign *absence* window (reset by every matching decode). It assembles a
single message like `Spotted K1ABC on 20m FT8 at 14.074 MHz, using
dsmiia00-rig0 (FT-891)`, logs it, optionally shows a dialog, and queues
it into all configured, joined IRC/RustyRig rooms. The last-seen timestamps live in shared in-memory state and reset on client restart. A callsign detected continuously will not repeat announcements until it disappears for the configured duration and reappears. A per-watch-entry
notification checkbox in the C watchlist editor is not implemented yet.

Only decoded text messages generate this notification; worker status JSON,
configuration messages, and unrelated lines are ignored. A rig identifier is not inferred when the audio source cannot reliably be mapped; scripts can use `event.vfo_uuid` and `event.source` for further lookup. The signal is **notification-only** and never keys a transmitter or modifies modem
routing. This event currently covers client-local decoder workers; it
does not imply that remote server-side serial modem output is subscribed
or analyzed on the client.

### Every successful modem decode

In addition to watchlist-only `watch.callsign` notifications, RustyRig emits
`event modem.decode` for **every** decoded modem text message from local or
subscribed remote decoders. The event is generated by the client core whether
or not the Map tab is open. Status/control JSON is excluded. Example:

```c
event modem.decode {
    if (event.cq) {
        log.info(event.engine + ": " + event.text)
    }
}
```

Fields include `text` (plain decoded message), `raw` (original worker line),
`source` (RX stream), `engine`, `mode`, `slot`, `frequency_hz`, `time_ms`,
`cq`, and `origin="modem"`. Optional decoder-provided metrics include
`audio_hz`, `dt`, `sync_score`, and `snr` as separate fields. The current
FT8 decoder supplies sync score, **not SNR**; no dB estimate is fabricated.
`modem.decode` does not grant PTT access or transmit any data.

## IRC artwork archiver example

The example `rrscripts/ascii-art.rrs` demonstrates ordinary user
automation, with all capture, burst-grouping, filenames, and playback logic
implemented **in RustyScript**, not hardwired into the client.

Copy it to the scripts directory and load it:

```text
/script load ascii-art.rrs
/artwork
```

The collector watches transport-neutral `talk.msg` for live public messages from IRC and RRPROTO. An indexed mIRC color (`0x03` plus
digits), an extended RGB color (`0x04` plus six hexadecimal digits), or
Unicode block graphics can start a capture. Subsequent lines from the same
nick/channel join the current burst. A resettable `timer.after` saves one
completed artwork after **3.5 seconds of silence**, provided at least two
lines were collected. Each burst has an 80-line cap. The original formatting
bytes are retained as `chan-nick-yyyymmdd-hhmmss.mac` under
`$XDG_DATA_HOME/rustyrig/artwork/`. A small filename suffix is used when
necessary to avoid overwriting an earlier capture.

The example also declares a floating manager via `ui.utility`. It uses the
generic `filelist` widget, a read-only `irc-preview` backed by RustyRig's
existing IRC color renderer, and a `roomlist` of open conversations.
Send and Stop are implemented through `timer.every`, `string.line`,
`chat.send` and `chat.cancel`. Playback has separate **sustained** (X lines per Y seconds) and
**burst** (X lines per Y seconds for at most Z lines) controls, remembered
per profile/target using `setting.get/set`. Burst maximum 0 disables the
faster initial phase. The send timer schedules the artwork line by line;
the client also enforces its shared chat token bucket and bounded queue
on script-tagged sends, so an aggressive macro configuration cannot bypass
the client's `chat.send.burst` and `chat.send.interval-ms` limits.
IRC networks may impose stricter limits. Buttons demonstrate `ui.edit`,
file rename/move/delete, `file.mkdir`, and confirmation dialogs.

These primitives are reusable for other station automations:

- `timer.after(id, ms)`, `timer.every(id, ms)`, `timer.cancel(id)`
  deliver `event ui.timer` with `event.id`; timers stop on script unload
- `state.get(key)` and `state.set(key, value)` access **shared**
  state by default. `state.use(namespace)` selects a named shared table;
  `state.use("")` switches back to private state. `state.namespace()`,
  `state.namespaces()` and `state.keys()` inspect the available scopes
  and keys; setting a value to `null` deletes it
- `string.regex`, `string.chr`, `string.slug`, `string.hash`,
  `string.slice`, `string.length`, `string.line`, `string.lines`,
  and `string.str` provide basic text operations
- `time.now()`, `time.stamp()`, and `env.data_dir()`
  provide time and the per-user data location
- Client `setting.get/set` persists simple values in `client.db`;
  `chat.send(profile|target, text, tag[, interval_ms])` queues a message
  for an existing chat, and `chat.cancel(tag)` drops unsent tagged lines

No C API named `art.capture` or `art.play` is needed. The example is
intentionally readable and modifiable by people who aren't C developers.

## Shared namespaces and naming

Each loaded script has its **own interpreter VM, handlers, timer IDs and local
variables**. Scripts share a `global` **state namespace by default**, so two
scripts can communicate by reading and writing the same `state.*` keys.
Namespaces belong to the client or server script host; they are not network
synchronized or persisted across application restarts. Use `setting.get/set`
for client settings that must survive a restart.

```text
// Script A — shared global state
state.set("station.audio.gain", 12)

// Script B — reads the same value
state.get("station.audio.gain")

// Use a named shared namespace for a particular station subsystem
state.use("station.audio")
state.set("gain", 12)

// Another script joining the same namespace sees it
state.use("station.audio")
state.get("gain")

// For scratch data that must not be shared
state.use("")
state.set("temporary.value", 42)
```

**Naming convention:** namespaces and state keys use lowercase
dot-separated components, for example `station.audio.gain` or
`artwork.capture-1234.body`. Each component begins with `a`–`z`
and may contain lowercase letters, digits, underscores and hyphens.
Empty components, spaces, uppercase letters and trailing dots are rejected.
Namespace names are limited to 64 bytes; state keys to 256 bytes.
The reserved default scope is `global`.

## Script Debugger

Use `/script debug` to open the dockable **Script Console**, modeled on a
browser's JavaScript console. It defaults to the bottom dock, expanding across
the available workspace width; saved user docking preferences take precedence. It records script load/runtime errors and
`log.info`/`log.warn` messages. Entries include timestamp, severity,
script filename, handler name, line/column, and diagnostic text. Repeated
identical messages are grouped by an occurrence count; the console retains
up to 1,000 entries, even while its panel is closed.

Filter by all messages, warnings/errors, or errors only. Select a row to
**Copy** the diagnostic or **Open Script** at its source location; click a
Script or Line:Col cell to open the file immediately, position the caret at
the diagnostic, and shade the affected line. Double-clicking any row also
opens its source. **Clear** empties the current console history.
The ordinary client log remains available independently.

The editor highlights `.rrs`/`.cfg` syntax and basic lexical errors.
Diagnostic line shading is driven by actual errors emitted by the runtime;
the lexical highlighter itself is not a complete RustyScript syntax check.

The console supports optional per-script **call tracing** through
`debug.trace("autoload/example.rrs", "on")`, `debug.trace("autoload/example.rrs")`,
`debug.trace("autoload/example.rrs", "off")`, and `debug.trace("autoload/example.rrs", "clear")`.
It records handler/function entry only, not each instruction; each script's
trace is bounded to the newest 256 calls. Normal execution is uninterrupted.

Scripts can also contain `breakpoint("Some message here")` as an explicit
source breakpoint. It is a no-op without an attached debugger; the runtime
passes its location and message to a debugger hook when one is attached.
The hook must run in an isolated execution worker before it can safely pause.

The console does not yet offer working pausing breakpoints, stepping, stack frames, or
instruction tracing. These require a VM debug API in `librustyscript`, with
statement-level hooks, per-VM pause/continue state, trace buffering, and
careful handling of event callbacks to avoid freezing the GTK main loop.
The UI should only enable breakpoint/step controls once that backend exists.

The console also includes a **multiline RustyScript input**. Paste expressions
or snippets and click **Evaluate** (or Ctrl+Enter). Console variables persist
between evaluations and do not enter another loaded script's interpreter scope.
Examples: `debug.scripts()` lists loaded scripts;
`debug.namespaces()` lists shared state scopes;
`debug.keys("@global")` lists shared keys; and
`debug.state("@global", "station.audio.gain")` prints a value.
Use `debug.keys("autoload/ascii-art.rrs")` and
`debug.state("autoload/ascii-art.rrs", "artwork.play.rate")` to inspect
the namespace used by a particular loaded script. Values, including
nested dictionaries, are formatted for inspection.

New runtime diagnostics include positions like `line 17:24: unknown variable`.
Because the interpreter lives in **librustyaxe**, rebuild/install that library
before rebuilding the client to get the new line/column reporting.

## Scriptable GTK panels and docking

The initial window/panel API is available in **rrclient with GTK**. It
operates on RustyRig's `RRFloatPanel` windows (including the same instances
used when dragging windows into the chat's four docks). It does not yet
move arbitrary operating-system toplevel windows, GTK notebook pages, or
separate native dialogs. No GTK widget pointers are exposed to scripts.

Both `window` and `panel` are aliases for this first API:

| Function | Operation |
|---|---|
| `window.find(pattern)` | Find the first title matching a case-insensitive GLib regular expression; exact panel ID also accepted |
| `window.find(pattern, location)` | Restrict discovery to one location |
| `window.move(id, location[, x, y])` | Move an existing panel to a dock or the main overlay, with optional coordinates |
| `window.move(id, "T")` | Present a panel floating, raised at the top and horizontally centered in the main window |
| `window.zoom(id, percent)` | Set local panel zoom, 10–200 percent |
| `window.opacity(id, percent)` | Set panel opacity, 30–100 percent |

`panel.find`, `panel.move`, `panel.zoom`, and `panel.opacity` have
identical behavior.

Locations are **N** (north/top), **E** (east/right), **W** (west/left),
**S** (south/bottom), **M** (main floating workspace); `*` means any
location **for discovery only**. When supplied, coordinates are nonnegative integers in pixels relative to
the destination dock's slot, or the main overlay for `M` (range 0–8192).
If omitted, the panel reuses its previously saved position for that
destination type (`window.move(w.id, "E")`).

`find` returns either `null` or a **dictionary** containing `id`,
`title`, and `location`. Store the returned stable ID instead of
relying on a mutable visible title. Search returns the first match; a
`find_all` or typed `window[]` API will follow after arrays and handles
are implemented by the language runtime.

Example — move the first RF spectrum panel into the east dock:

```c
script("/spectrum-east", "Move spectrum panel to east", {
    dict w = window.find("RF Spectrum|Waterfall", "*")
    if (w != null) {
        window.move(w.id, "E", 20, 40)
        window.zoom(w.id, 125)
        window.opacity(w.id, 85)
    }
});
```

Example — return an existing panel to the main area:

```c
script("/spectrum-main", "Move spectrum panel to main view", {
    dict w = window.find("RF Spectrum|Waterfall")
    if (w != null) {
        window.move(w.id, "M", 50, 40)
    }
});
```

Example — find a panel currently in the west dock by a substring:

```c
script("/west-east", "Move panel between west and east", {
    dict w = panel.find("VFO", "W")
    if (w != null) {
        panel.move(w.id, "E", 10, 10)
    }
});
```

Local RustyScript slash commands can run while the client is offline; normal built-in command precedence and restrictions still apply.

A ready-to-load demonstration is included at `rrscripts/panel-layout.rrs`.
Copy it to your client scripts root or `autoload/` and invoke
`/spectrum-east`, `/spectrum-main`, or `/vfo-west` after loading it.

**Behavior:** Movement reparents the existing GTK panel chrome and contents
through the docking manager, not by destroying and recreating it. It
preserves the panel's content, zoom, opacity and saved identity. Dock and
floating locations are saved through the normal client layout storage.
The zoom and opacity functions adjust the existing UI sliders to keep
the settings popover synchronized.

**Current limits:** Docking requires an active chat workspace whose docks
exist; inactive-room panels are not moved into the active room. Nonexistent
IDs, unavailable docks, invalid percentages and coordinates raise script
errors. Non-GTK client frontends and rrserver have no panel API. For now,
window functions must run on the GTK main thread (as they do for UI
slash-command and hotkey handlers). Calling them from an event delivered on
another thread raises an error rather than accessing GTK unsafely. A future
asynchronous UI-dispatch bridge can lift this restriction. Arbitrary OS
windows, modal dialogs, cross-room docking, multi-match selection and
moving entire groups are not yet supported.

## External program execution policy

Both client and server default to:

```ini
security.scripting.allow-unsafe-exec=false
```

Once a subprocess API is implemented, this setting must be checked for
**every script-initiated executable spawn**, including any future `exec`,
`process.spawn` or `subproc` wrapper. There are currently no such script
functions to invoke or bypass the policy. Ordinary RustyRig-managed workers
for audio, modems, or CAT are not script-initiated arbitrary binary execution.

## Testing

Within the librustyaxe repository:

```sh
make -C rustyscript test
make test
```

The standalone tests cover syntax, typed value copying, registrations,
handler dispatch, console variable persistence/value formatting, and
preservation of previous registrations after a failed load. They do not
exercise the real GTK frontend, network, or server authorization.

In the RustyRig checkout, run `make test` to include the example script
smoke test (when `librustyscript` is installed). After changing
`librustyaxe`, rebuild/install it before rebuilding the client.
**Documentation review is not a substitute for successful local builds
and functional tests.**

## SDR and HTTP automation

Client-only `sdr.connect_favorite(frequency_hz, mode)` chooses an accessible favorite
and requests a new temporary receiver with initial RX tuning. Returns the selected
URL or null. This is acceptance, not a guarantee of a successful tune. Requires
an authenticated RustyRig connection and matching updated server.

`net.http.fetch(url)` and `net.http.post(url, body[, content_type])` return
opaque request IDs immediately. POST defaults to application/json. Both client
and server scripts can call `net.http.result(id)` to collect a completed dictionary
with status (HTTP status or zero), body (UTF-8 text), and error (null on successful
transport). Pending requests return null; a result can be collected only once.
HTTP errors such as 404 retain their status and body. Poll from an existing timer
rather than busy-waiting. There are four outstanding requests per script, 1 MiB
request/response limits, 5-second connect and 15-second total timeouts. TLS
verification is mandatory; redirects are not followed automatically. Unloading
a script cancels and joins its outstanding workers. WebSockets are not yet exposed.

### SDR manager example

Install `rrscripts/sdr.rrs` under the script root, then
`/script load sdr.rrs`. The script implements `/sdr`, `/sdr open Hz MODE`,
`/sdr Hz MODE`, `/sdr favorites`, `/sdr list`, and `/sdr close URL-or-room`.
The list and close operations are scoped to the selected RustyRig server.
`chat.print(text)` writes locally to the active chat, never to the server.
