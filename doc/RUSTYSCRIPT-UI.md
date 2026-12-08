> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/reference/scripting/ui.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# RustyScript UI API — RustyRig client and reusable RustyUI

> **Reference status:** experimental, source-based (December 2026). See the
> [canonical widget/packing API chapter in librustyscript](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md)
> for exact factory signatures, handle methods, ownership, and the
> **difference between executable client scripts and declarative RustyUI
> layout files**. This document covers RustyRig's concrete frontend features,
> widget kinds, events and examples. Both are intended as handbook sources.
>
> [Language reference](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/README.md) ·
> [RustyRig API](RUSTYSCRIPT.md) · [Getting started](RUSTYSCRIPT-START-HERE.md) ·
> [Handbook source map](HANDBOOK-SOURCES.md)

## First-class widget handles and packing

RustyScript now supports the `widget` value type for script-owned windows
and controls. Handles contain an opaque widget ID, not a GTK pointer;
the script VM's GUI owner continues to isolate widgets from other scripts.
The existing string-ID APIs (`ui.add`, `ui.set`, `ui.val`) remain supported.

```c
widget win = ui.window.create("audio_window", "Audio")
widget column = ui.column.create(win, "audio_controls")
widget entry = ui.entry.create(column, "rig_name", "Rig name", "rig0")
widget save = ui.button.create(column, "rig_save", "Save")

column.pack(entry, dict { expand=true; fill=true; hexpand=true; padding=6; })
column.pack(save, dict { expand=false; fill=false; align="end"; padding=6; })
save.text = "Apply"
win.show()
```

**Executable client scripts:** `ui.widget.create` takes positional arguments.
**Declarative `rrscripts/ui/*.rrs` models:** the shared RustyUI layout loader
uses `ui.widget.create(dict { kind=...; id=...; parent=...; })` instead.
The syntax is **not interchangeable**; see the [dedicated API chapter](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md#declarative-rustyui-layout-files-different-api).

Use `ui.widget.create(parent,type,id,label[,value])` for arbitrary widget
kinds, or `ui.row.create`, `ui.column.create`, `ui.button.create`,
`ui.entry.create`, and `ui.window.create`. Existing controls can be
referenced with `ui.widget.get(id)`. A window may have its own ID, and
one script can own multiple windows. `widget.id` returns the stable ID;
`widget.text` and `widget.value` read current cached values and can
be assigned, while `.show()`, `.hide()`, `.destroy()`, `.set(value)`,
`.val()`, and `.pack(child[,options])` dispatch existing UI requests.

A `widget` is a typed value: it compares equal to its ID string, which
allows handlers such as `if (event.id == save)`. References may be placed
in arrays and dictionaries. UI mutations still run asynchronously on the
GTK thread. Do not use a handle after destroying its widget, and do not
assume that assigning a value automatically makes it a RustyScript global.

Packing uses GTK-like *expand* versus *fill* semantics, but is represented
independently of GTK:

| Key | Meaning |
| --- | --- |
| `expand` | Allocate additional space along the parent's box axis |
| `fill` | Fill the allocated box slot |
| `hexpand`, `vexpand` | Request extra horizontal/vertical space |
| `fit_width`, `fit_height` | Expand and fill the respective axis |
| `align` | `start`, `center`, `end`, `fill` on the cross axis |
| `padding` | Box packing pixels, 0–256 |
| `min_width`, `min_height` | Minimum pixel size, 0–4096 |
| `position` | Position within the box, starting at zero |
| `side` | `start` (default) or `end` |

`ui.pack(parent,child[,dict])` also accepts string IDs, so existing scripts
can incrementally opt into packing. Unspecified values keep the existing
widget defaults. These packing properties currently apply to GTK row and
column containers; non-GTK backends can implement the same protocol without
changing script source.

**Getting started:** [RustyScript illustrated guide](RUSTYSCRIPT-START-HERE.md).

# RustyScript script-defined user interfaces

The RustyScript UI API describes **logical controls**, not GTK widgets.
The core and VM use owned, toolkit-independent value messages from
`inc/rrclient/script.gui.h`. Each frontend renders those controls using
its own native toolkit. GTK is the first implementation; a TUI, another
native desktop toolkit, or a third-party frontend can implement the same
model without requiring different .rrs scripts.

A frontend advertises the optional `rr_frontend_ops_t.script_gui_available`
capability. Frontends without it reject UI creation with an explicit
capability error. They can still run non-UI RustyScript handlers.

The historical `gui.*` names are supported as aliases for `ui.*` where
applicable, but `ui.*` is recommended so scripts read naturally under GTK,
TUI, or another native frontend. Event aliases `gui.click`, `gui.change`,
and `gui.response` remain available; prefer `ui.click`, `ui.change`,
and `ui.response` for new scripts.

## Persistent logic-note introspection (experimental)

Logic notes are persistent, pinless graph objects, not script-widget instances.
In addition to `routing.logic.note(text)`, `note_set(id,text)` and
`note_size(id,width,height)`, scripts can now use:

- `routing.logic.note_list()`: array of stable note IDs in the active logic graph.
- `routing.logic.note_get(id)`: snapshot dictionary with `id`, `text`,
  `x`, `y`, `width`, `height`, `font`, `foreground`, `background`,
  and `page`; unknown/non-note IDs return `null`.
- `routing.logic.note_remove(id)`: delete a note by ID and persist the
  change, returning `false` for unknown/non-note IDs.

These operations intentionally cannot delete or inspect other logic blocks.
Existing `routing.logic.move(id,x,y)` can reposition a note; the existing
model's save path stores these changes. These APIs cover **logic notes only**. Freeform GTK canvas annotations
have separate `routing.annotation.*` bindings, described below.
The note APIs are experimental and do not establish a stable ABI.

## Styled text, label maker and voltage displays

RustyRig's canonical scripting namespace for widgets is `ui.*`. 
`gui.*` and `control.val/set` remain compatibility aliases; new scripts
should use `ui.add`, `ui.set`, `ui.val`, `ui.font`, `ui.text_style`, and
`ui.wrap`. None of these functions expose GTK pointers or raw CSS.

```c
event script.init {
    ui.panel("readouts", "Signal indicators")
    ui.add("readouts", "column", "stack", "")
    ui.add("stack", "labeler", "warning", "🎧 RX only — monitor")
    ui.font("warning", "DejaVu Sans Bold 12")
    ui.text_style("warning", "BIU")
    ui.wrap("warning", "true")
    ui.add("stack", "voltmeter", "pitch_cv", "Pitch")
    ui.set("pitch_cv", -0.5)
    ui.show("readouts")
}
```

- `labeler` is a tape-like, wrapping Pango label; emojis and pasted Unicode
  use the system's font fallback.
- `font-picker` provides a generic font chooser control:
  `ui.add(parent, "font-picker", id, "Font", "Sans Bold 11")`. Use
  `ui.val(id)` or `event ui.change` to obtain the font and feed it
  to `ui.font(label_id, chosen_font)`. This is reusable for script-written
  dialogs rather than a one-off hardcoded label editor.
- `ui.font(id, "family [Bold] [Italic] size")` selects the Pango font description.
  `ui.text_style(id, "BIU")` toggles bold, italic and underline independently;
  an empty string clears these overrides. `ui.wrap(id, "true")` enables
  multiline word/character wrapping.
- `voltmeter` is a script-built display: `ui.set(id,volts)` changes
  its reading, an invalid/unset value shows `-- V`, and values outside
  0–10 V explicitly show LOW/HIGH (not silently clipped). The script may
  style or replace the face. Updating at audio-sample frequency is unsupported.

### Real 0–10 V probe blocks

Routing → Add → Controls → Voltmeter creates a persistent, passive
`meter.voltage.N` block with **one green numeric input**. The GTK and
TUI patchbays can connect a `control.*` VALUE output to it. A supported
`proc.utility.N` numeric VALUE output can also be bound by ID.
`routing.voltmeter.create(slot)`, `bind(slot,source_id)`,
`get(slot)`, `list()` and `remove(slot)` expose 16 independent probes
(slots 1–16). Empty `source_id` disconnects the probe.

`get(slot)` returns `{id,slot,connected,valid,unit,minimum,maximum,value}`,
where `value` is `null` without a live finite numeric sample. The
bundled `rrscripts/voltmeter.rrs` renders probe 1 using
`ui.add(...,"voltmeter",...)` and samples it at 250 ms, completely
independently of the physical graph pin and wiring. The probe survives
script unload and client restart.

**Measurement caveat:** This is a numeric input interpreted as volts
according to the source's declared convention, not a hardware-calibrated
ADC and not a PCM/PTT/Boolean converter. An arbitrary numeric source that
represents Hz, dB or an uncalibrated ratio must be converted into volts
explicitly before wiring. 0–10 V is the meter's intended range, not a
Eurorack absolute maximum.

For annotations placed directly in PatchBay/RackBay, saved canvas
labels and sections now expose `routing.annotation.list/get/create/update/
move/remove` using the original stable UUIDs, serialization and undo
history. `get(uuid)` returns `uuid,text,font,x,y,wrap,underline`; missing
UUID returns `null`. Create accepts text and world coordinates; update
accepts UUID, text, Pango font, wrap width and underline; move accepts
UUID and new coordinates. These are **GTK frontend operations**, not the
independent logic-note store.

The installed `annotation-editor.rrs` is a script-built dialog. It
registers itself using `routing.annotation.editor_active(true)` and
receives `client.annotation.edit` on label double-click in Select mode.
If the script is unloaded, the original native GTK editor remains the
fallback. A script can also open the editor via `/annotations`.
The same `theme.patchbay.label.*` / `theme.rackbay.label.*` settings
still define default tape styling.


## Editor validation and indentation

The GTK file editor has a **Validate** button for `.rrs` and `.cfg` files.
Validation checks the in-memory editor buffer without saving or executing it.
For RustyScript it checks delimiters, strings, comments, and (when
`RR_HAVE_RUSTYSCRIPT` is enabled) registration structure through
`rrscript_parse_registrations()`. It reports the first detected error,
moves the caret to its line/column, and shades the affected line. It is not
yet a full expression/type checker. CFG validation checks section headers,
`!include` directives, and `key=value` lines, without resolving includes
or applying configuration.

The **Indent** button reformats RustyScript block indentation to four
spaces per brace level without running the script. It attempts to preserve
quoted text and comment contents. Select multiple lines and press **Tab**
to indent them one level, or **Shift+Tab** to unindent; the selection remains
active. **Shift+Tab** also unindents the current line without a selection.
With completion open, Tab accepts the selected candidate first. An ordinary
Tab without a selection retains GtkTextView's normal insertion behavior.

Formatting is a text edit; review the changes before saving, particularly
in scripts with unusual multiline literals or continuation indentation.

## Editing and completion

The GTK text editor provides syntax colors for `.rrs` and `.cfg` files,
plus lexical error shading. Press **Ctrl+Space** to list matching completions
at the caret; type a RustyScript member separator (`.`) to show member
suggestions automatically. Use **Up/Down** to select, **Tab/Enter** to insert,
or **Escape** to dismiss. Editing filters an open suggestion list.

RustyScript proposals include language keywords, common client scripting
APIs, typed variable declarations before the caret, and user-defined function
names found in the buffer. Hovering a user-function completion shows its declared
parameters, and opening its call with `(` shows a signature hint below the
editor. Suggestions in comments and strings are suppressed. This is source
indexing, not full lexical scope resolution or VM type inference.

Configuration proposals come from RustyRig's registered `defcfg` keys,
with help text in tooltips. Suggestions only insert text; they never execute
script code.

Where RustyScript support is compiled in, the editor runs the **registration
parser** on a short debounce and highlights structural errors by line, showing
the parser's message below the editor. This checks registration syntax and
balanced bodies, **not** all expressions inside handlers. Other basic lexical
errors (strings, brackets) and existing runtime diagnostics are highlighted
independently.

The debugger can jump to an error's line/column and highlight its source line.
Full expression checking, exact lexical scope resolution, and paused-frame
variable inspection require further interpreter/debugger interfaces.

## Script API

```c
script("/meter", "Open signal meter example", {
    ui.panel("meter", "Signal meter")
    ui.add("meter", "column", "content", "")
    ui.add("content", "label", "status", "Monitor")
    ui.add("content", "slider", "gain", "Gain", "35")
    ui.add("content", "button", "apply", "Apply")
})

event ui.change {
    if (event.id == "gain") {
        log.info("Gain changed")
    }
}

event ui.click {
    if (event.id == "apply") {
        log.info("Apply clicked")
    }
}
```

### Message and confirmation dialogs

The convenience call `ui.message(id, title, message[, buttons])` creates
a standard modal message dialog, without requiring scripts to pack buttons
or labels. `ui.dialog(id, title, message[, buttons])` is an equivalent
form; the existing two-argument `ui.dialog(id, title)` still creates an
empty customizable dialog.

The optional `buttons` argument is `"ok"` (default) or `"yesno"`
(`"yes/no"` is accepted too). The call returns the dialog ID immediately;
it **does not block** the RustyScript VM or return the user's answer.

```c
script("/ask", "Show confirmation dialog example", {
    ui.dialog("confirm", "Transmit?", "Enable transmitter?", "yesno")
})

event ui.response {
    if (event.id == "confirm") {
        if (event.answer == "yes") {
            log.info("User agreed")
        } else {
            log.info("User declined or dismissed the dialog")
        }
    }
}
```

The `ui.response` event includes `id`, `kind`, `answer` (`"ok"`,
`"yes"`, `"no"`, `"cancel"`, or `"close"`), and boolean
`accepted` (true for OK/Yes). It also retains the original numeric
`response` field for compatibility with existing custom dialogs.
Closing a dialog without choosing a button yields `"cancel"`, not
`"no"`. Reusing an ID replaces the previous message dialog; use
`ui.destroy(id)` to discard it explicitly.

A TUI or third-party frontend should implement the same logical message
request and response names using its own native dialog presentation.

`ui.panel(id, title)` creates a dockable floating panel;
`ui.utility(id, title)` creates an overlay-only floating utility panel
that stays above the workspace; `ui.dialog(id, title)` creates a dialog.
`ui.add(parent, type, id, label[, initial_value])` appends a logical
widget to a container. Supported GTK3 types:

- Containers: `row`, `column`, `frame` (captioned group), `separator`.
- Display: `label`, `readonly` (scrollable multiline text),
  `progress` (0–100 percentage), `irc-preview` (colorized .mac artwork).
- Input: `key-input` (focusable physical keyboard capture), `momentary` (hold/release without taking key focus), `button`, `entry`, `password`, `multiline`, `check`
  (checkbox), `switch`, `slider`, `spin`, `knob`, `combo`, `color`,
  `file` (file chooser), `folder` (directory chooser).
- File/room selectors: `filelist` uses RustyRig's reusable local file browser;
  its initial value is the root directory, optionally followed by `|suffix`
  (e.g. `"/home/user/macros|.mac"`), and the label is the list title.
  Without a suffix, all regular files are listed. A live case-insensitive filename filter appears above the list.
  `roomlist` enumerates open conversation tabs, including private queries,
  and returns the `profile|room` identity rather than a display caption.

Combo options are comma-separated. Slider, spin and knob default to the historical
0–100 range; optionally pass `"min:max:step:value"` to give them explicit
bounds (for example `"1:10:1:1"` for lines/sec). `ui.set(id, value)`
sets numeric, boolean and text controls. For `filelist`, setting a value
refreshes the list; for `irc-preview`, set a local file path (the content is rendered with IRC indexed and RGB colors);
for `roomlist`, set `"refresh"` to rescan open tabs.

**Live property bindings.** `ui.bind(id, property)` binds a script-created
numeric knob, slider or spin control to a whitelisted client property.
Currently the supported property is `"ui.patchbay.wire-sag"` (0–240).
Moving the knob persists the new value and immediately redraws the
Routing and logic patchbay wires; opening the panel reads the current
value, including edits made in Routing. Unapproved property names fail
with an explicit runtime error. Example: `rrscripts/wire-sag.rrs`.
The script can create this panel in `event script.init` and expose a
`script("/wires", "Open PatchBay wire sag controls", { ui.show("wires") })` command to reopen it.

**Identifying widget events.** Each `ui.change`, `ui.click`,
`ui.response` and `ui.close` contains `event.id` (the script-local
widget or dialog identifier) and `event.kind`. A script should check
`event.id` before responding, e.g. `if (event.id == "confirm")`.
The `owner` token scopes delivery to the script VM: another script's
widget events are not delivered to your handlers even if IDs collide.
`ui.response` also carries `event.answer` and `event.accepted`.

### Script-owned panel layout and workspace rooting

Script-owned panels accept these GTK-neutral commands (queued to the frontend,
so they do not return synchronous geometry measurements):

- `ui.shrinkwrap(id)`: remove spare child margins, border widths and packing
  gaps, and resize the floating panel to its natural contents. The panel then
  follows its controls' size and is zoom-only rather than border-resizable.
- `ui.size(id, width, height)`: request an explicit outer-panel size
  (60–4096 px per dimension), re-enabling resizing after shrinkwrap.
- `ui.place(id, location, x, y)`: move a panel to main overlay (`"M"`) or
  dock edges (`"N"`, `"E"`, `"S"`, `"W"`), where applicable;
  coordinates are nonnegative pixels.
- `ui.zoom(id, percent)`: set panel-local zoom, 10–200 percent.
- `ui.opacity(id, percent)`: set panel opacity, 30–100 percent.
- `ui.root(id, "patchbay")`: attach the panel to the actual Routing
  workspace overlay. It is visible only on **Routing** and **Srv Routing**
  subpages, never the global chat/status workspace. The command
  `/wires` reopens it and switches to Routing if necessary.

The scripts API is asynchronous, and scoped IDs do not grant control over
other scripts' panels. The example in `rrscripts/wire-sag.rrs`
uses `ui.root("wires", "patchbay")` followed by
`ui.shrinkwrap("wires")`.

`ui.show(id)`, `ui.hide(id)`, and `ui.destroy(id)` change visibility or
ownership. Closing a script-created floating panel hides it and emits
`ui.close`; the script may reopen the same panel with `ui.show(id)` from a
slash command or other handler. `ui.destroy(id)` and unload/reload still
remove the widgets completely. Script-created widgets are removed automatically on unload/reload.
The client example `rrscripts/ascii-art.rrs` creates a working
script-owned .mac browser, previewer and paced sender. `ui.edit(path)` opens
any local regular file in RustyRig’s reusable editor.

`ui.val(id)` (also `control.val(id)`) returns the last known logical value: boolean for
checkboxes, numeric for slider/spin, string for other value controls.
`ui.set(id, value)` (also `control.set(id, value)`) changes the value. Both use script-local IDs; a
script cannot access another script's controls. Typed widget handles already implement `widget.val()` and
`widget.value`, both of which delegate to the last known UI value; these
are **not live GTK pointer reads**. The legacy `control.val(id)` alias
remains for string-ID scripts.

Creating widgets and setting values is asynchronous: the core sends an
owned message to the active frontend rather than directly manipulating
native widgets. `ui.val(id)` is an immediate cache read, not a
blocking cross-thread toolkit query. GUI widgets are cleaned up when the
owning script unloads or reloads.

## Events (same contract for all frontends)

A script binds `event ui.click`, `event ui.change`,
`event ui.response`, or `event ui.close`, filtering by `event.id`.
The `ui.close` event is emitted when the user closes a script-created
floating panel, allowing scripts to cancel timers, playback and other work.
Event payloads include widget `id` and `kind`; the host isolates these
events to the owning script.

`ui.click` includes:
- `button`: 1=left, 2=middle, 3=right; **0** for keyboard or semantic
  activation, important for text interfaces and accessibility
- `count`: click cadence 1/2/3
- `interval_ms`: interval since last relevant click
- `time_ms`: backend-local event timestamp
- `shift`, `ctrl`, `alt`, `super`: modifier key state

`ui.change` includes the updated `value`.
`ui.response` includes a numeric dialog `response`.
Mouse-only fields have portable neutral defaults when invoked by keyboard.

## Frontend implementers

Do **not** expose native widget pointers or toolkit object names through
the scripting ABI. Messages contain `RR_SCRIPT_GUI_PROTOCOL_VERSION`; reject unknown versions.
The renderer subscribes to
`RR_SCRIPT_GUI_COMMAND`, using its own event domain, maintains the
owner-scoped container tree and creates native controls. It emits
`RR_SCRIPT_GUI_CHANGE` for value-cache updates and the logical
`ui.click`, `ui.change`, `ui.response` events for scripts.
The core delivers handlers on its scripting domain.

The renderer handles layout, resizing, focus, accessibility, input
devices, and native look independently. A TUI can display dialogs as
terminal overlays and rows/columns as character-cell layouts. A new
native GUI could implement the same command/event interface and
opt into `script_gui_available`; existing scripts remain portable.

Keep widget IDs stable and owner-scoped, avoid synchronous cross-thread
calls, do not expose raw frontend pointers through messages, and dispose
all widgets on the `RR_GUI_RELEASE` operation. Unrecognized widget
types or unsupported capabilities should fail safely.

This initial implementation supports common controls and events; a
versioned capability negotiation mechanism should be added before
expanding to advanced widgets and independent external modules.

## Floating sticky notes

Named notes are user-owned persistent objects, independent of routing graph
annotations and script lifetimes. The name is the bold heading; text is the
editable body. GTK displays them as ordinary resizable floating panels.

```c
note.new("Station reminders", "Check antenna SWR.")
note.set("Station reminders", "Antenna checked.")
auto text = note.get("Station reminders")
note.remove("Station reminders")
```

new returns false if the name already exists; set returns false if absent;
get returns null if absent; remove deletes the saved note. Names are case
sensitive, single-line UTF-8 (up to 63 characters). The GTK view synchronizes
with the saved body every 250 ms. Closing the panel hides the note; deleting
it with note.remove removes the saved object. The Panels menu offers New
Sticky Note and visibility controls for existing notes.
