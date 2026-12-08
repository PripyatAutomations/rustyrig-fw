> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/handbook/03-scripting.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# RustyScript — from first script to RackBay instruments

*A practical RustyRig scripting guide. Start here; the
[complete RustyRig API](RUSTYSCRIPT.md),
[canonical widget API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md),
[RustyRig UI/events](RUSTYSCRIPT-UI.md), and
[RackBay guide](RACKBAY.md) are the deeper references.
This is also a source chapter in the [handbook map](HANDBOOK-SOURCES.md).*

RustyScript is RustyRig's small C/JavaScript-like language for local automation, windows, logical controls, and responding to radio/decoder events. **The script describes behavior; RustyRig's host enforces hardware permissions, routing and thread ownership.** You don't need GTK pointers or direct access to an audio worker.

> Scripts run **inside the client or server scripting host**, unlike modem decoder workers, which use separate processes. Keep event handlers quick and use registered host APIs rather than blocking their execution context.

## 1. Hello radio! — a complete script

Save this as `~/.config/rustyrig/scripts/hello.rrs` (or under the configured `security.scripting.path`). Then type `/script load hello.rrs` and `/hello`.

```c
// hello.rrs
script("/hello", "Print a greeting to the scripting log", {
    log.info("Hello from RustyScript!")
})
```

**Every slash command must have a nonblank description.** It appears in `/help` under `*** SCRIPT COMMANDS ***`, together with the script filename. A missing description prevents the script from loading. That is a language rule, not just an editor warning.

```text
script("/name", "Help description", { your_code_here })
       │              │                   │
       ▼              ▼                   ▼
  /help command  /help explanation  runs on invocation
```

A command is *registered* when the script loads; its body runs only after someone types it. Type `/script reload hello.rrs` to try edits. A failed reload keeps the previous working script. `/script unload hello.rrs` releases its handlers, UI and timers.

## 2. Words, values and functions

RustyScript uses braces around `if`, `while`, function and event bodies. A semicolon is optional after a statement.

```c
int seconds = 15
float gain = 0.5
bool enabled = true
char message = "Listening"
dict state

int twice(int n) { return n * 2 }

script("/demo", "Show a basic calculation", {
    int result = twice(seconds)
    if (enabled) {
        log.info(message + ": " + string.str(result))
    }
})
```

There are integers, floats, booleans, strings, dictionaries and arrays; `null` represents a missing value. Variables inside handlers do not automatically persist between events. Use `state.set("key", value)` and `state.get("key")` for temporary shared state; use `setting.set/get` when a client setting must survive a restart. The language is still growing: consult the [reference](RUSTYSCRIPT.md) for supported syntax rather than assuming all of C or JavaScript is implemented.

## 3. Events — listen without polling

Handlers subscribe to named events such as `ui.click`, `ui.timer` or `talk.msg`. Every handler receives an `event` dictionary whose fields depend on the event source.

```mermaid
flowchart LR
  A["SDR / decoder / UI"] --> B["RustyRig event bus"]
  B --> C["event my.event"]
  C --> D{"Your condition?"}
  D -->|yes| E["log, update widget, or request an action"]
  D -->|no| F["Return"]
  E --> F
```

```c
event talk.msg {
    if (event.text != null) {
        log.info("Chat: " + event.text)
    }
}
```

Other common handlers are `event script.init` (once after successful activation) and `event script.fini` (before unloading), `event ui.change`, `event ui.click`, `event ui.key`, `event ui.press`, `event ui.release`, `event ui.blur` and `event ui.close`. Check fields like `event.id` before acting because several widgets share the same event name. Do not subscribe to two representations of the same underlying message unless you really want duplicate events.

## 4. Timers and the log subsystem

Timers publish `ui.timer` to their owning script. IDs are script-local.

```c
event script.init {
    timer.every("heartbeat", 5000)
}
event ui.timer {
    if (event.id == "heartbeat") {
        log.info("Still listening")
    }
}
event script.fini {
    timer.cancel("heartbeat")
}
```

Use `timer.after` for a one-shot delay, `timer.every` for repetition, and `timer.cancel` to stop either. Delays must be **100 ms to 24 hours**. Calendar helpers `timer.daily`, `timer.dawn`, and `timer.dusk` are explained in the full reference.

Use `log.info(text)` for normal diagnostics and `log.warn(text)` for suspected problems. Errors during load and execution are also reported in the scripting log and editor diagnostics. The core's log level/filter controls operate separately from your script's own choice of severity; there is no requirement to print debugging output to chat.

```mermaid
sequenceDiagram
  participant S as Script
  participant T as Timer scheduler
  participant E as Event bus
  S->>T: timer.every("heartbeat", 5000)
  loop Every 5 seconds
    T->>E: ui.timer {id: "heartbeat"}
    E->>S: invoke matching handler
    S->>S: log.info(...)
  end
  S->>T: timer.cancel("heartbeat")
```

## 5. Build a panel and wire up its buttons

`ui.*` is the **canonical executable-client widget namespace**. Scripts
can keep typed `widget` handles and use optional GTK-style packing without
receiving GTK pointers. See the
[full widget/packing reference](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md)
and [RustyRig widget/event reference](RUSTYSCRIPT-UI.md).

```rustyscript
event script.init {
    widget panel = ui.panel.create("tools", "Station tools")
    widget items = ui.column.create(panel, "items")
    widget note = ui.widget.create(items, "labeler", "note", "Receive only")
    widget check = ui.button.create(items, "check", "Check connection")

    items.pack(note, dict { expand=true; fill=true; fit_width=true; padding=6; })
    items.pack(check, dict { expand=false; fill=false; align="end"; padding=6; })
    ui.font(note, "Sans Bold 13")
    ui.text_style(note, "BU")
    ui.wrap(note, true)
    panel.show()
}

event ui.click {
    if (event.id == "check") {
        log.info("Connection check requested")
    }
}

event script.fini {
    ui.destroy("tools")
}
```

The `panel`, `items` and `check` variables above are **local to
`script.init`**. Other handlers use stable widget IDs such as `"check"`,
or `ui.widget.get("check")`, rather than assuming they share those local
variables. One script can create multiple panels and dialogs.

`row` and `column` containers can hold `button`, `momentary`,
`label`, `labeler`, `entry`, `spin`, `slider`, `knob` and
other [UI controls](RUSTYSCRIPT-UI.md). `ui.set(id,value)` and
`ui.val(id)` remain available, as do handle methods `.set()` and
`.val()`. For the shared **declarative** `rrscripts/ui/*.rrs` files,
factories instead take a **widget descriptor dictionary**: consult the
[declarative model section](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md#declarative-rustyui-layout-files-different-api)
before editing those files.

**Text formatting:** `ui.font(id,"Sans Bold 13")` accepts a Pango font face/style/size; `ui.text_style(id,"BIU")` independently selects **B**old, *I*talic and <u>U</u>nderline (empty text clears these modifiers); `ui.wrap(id,"true")` wraps labels. Pango supplies Unicode fallback and emoji rendering. The script can use these with `labeler` controls without injecting raw GTK/CSS or Pango markup.

Use `momentary` for piano keys or buttons where a release matters: subscribe to `ui.press` and `ui.release`, not merely `ui.click`. A `key-input` control emits `ui.key` with `key`, `down`, and `hardware_keycode`, then `ui.blur` on focus loss. **Release held notes/gates on blur, close, unload and disconnect.**

## 6. Position and resize panels

```c
event script.init {
    ui.panel("meter_panel", "Meters")
    ui.root("meter_panel", "patchbay")
    ui.size("meter_panel", 300, 160)
    ui.show("meter_panel")
}
```

`ui.place(id, location, x, y)`, `ui.zoom(id, percent)`, `ui.opacity(id, percent)` and `ui.shrinkwrap(id)` are available for floating panels. Use the existing window manager's saved placement instead of rewriting coordinates every time the script loads. Separate `window.*` / `panel.*` calls find and manipulate *existing* native panels.

```mermaid
flowchart TB
  A["event script.init"] --> B["ui.panel / ui.add"]
  B --> C["ui.root / size / place"]
  C --> D["ui.show"]
  D --> E["User edits controls"]
  E --> F["event ui.click / ui.change"]
  F --> G["Call host API"]
  G --> H["UI refresh / graph request"]
```

## 7. Audio, numeric controls and routing

RustyRig's patchbay is not a set of GUI-only wires. **Every cable connects a real named source port to a real named destination port.** Moving or rearranging a panel must not change those identities.

The routing API is distinct from the UI namespace:

| Purpose | Canonical namespace | Example |
|---|---|---|
| Discover patching | `routing.graph.*` | `routing.graph.nodes()`, `routing.graph.links()` |
| Walk provenance | `routing.graph.*` | `routing.graph.upstream(...)`, `routing.graph.origins(...)` |
| Control numeric sources | `routing.control.*` | `routing.control.set("control.NAME", 5.0)` |
| Request live connections | `routing.*` | `routing.connect(source, destination)` |
| Describe RackBay faceplates | `rackbay.*` | `rackbay.module(selector, title, finish)` |
| Describe face controls | `rackbay.*` | `rackbay.control(selector, property, kind, label, min, max)` |

```mermaid
flowchart LR
  A["PCM AUDIO source"] -- "sample stream" --> B["Mixer / DSP"]
  B -- "sample stream" --> C["Audio sink"]
  D["Numeric control"] -- "typed numeric link" --> B
  E["MIDI note event"] -. "MIDI-to-CV bridge: future routing" .-> F["1 V/oct and gate"]
  F -. "typed voltage link: future routing" .-> B
```

Use named pins, not proximity, to connect a patch. A source can explicitly fan out to multiple sinks. A future visual cable "piggyback" should be another representation of that explicit fan-out, **never automatic rewiring**.

RackBay `rackbay.module` and `rackbay.control` define visual faceplates and allowed property descriptors; they do not grant control of nonexistent DSP parameters. See [RackBay](RACKBAY.md) for actual implemented property adapters and limitations.

## 8. CV, the virtual keyboard and voltmeters

### Live patchbay voltmeter (experimental)

In PatchBay or RackBay, use **Add → Controls → Voltmeter (0–10 V)**.
A persistent `meter.voltage.N` block appears with a single green voltage
input. Wire a numeric `control.*` VALUE output to it; the bundled
`voltmeter.rrs` script builds a separate customizable face for slot 1.
This script uses `routing.voltmeter.get(1)` and `ui.set` every 250 ms,
not a GTK-specific hardcoded panel. No reading shows `-- V`; an
out-of-range reading is labeled LOW/HIGH.

Other scripts may create up to 16 probes with
`routing.voltmeter.create(slot)`, connect by
`routing.voltmeter.bind(slot,"control.example")`, and query the value
with `routing.voltmeter.get(slot)`. Empty source disconnects.
Numeric values must actually represent **volts**; PCM, frequencies,
Boolean/PTT signals, and uncalibrated numeric outputs require a
deliberate converter rather than an implicit cast.

The installed script `annotation-editor.rrs` likewise provides
`/annotations` and automatically edits existing saved canvas labels
by stable UUID on double-click. It uses `routing.annotation.*` CRUD,
and the original GTK editor remains available if the script unloads.



VCV-style signal conventions are useful **only for signals explicitly marked as volts**: typical audio ±5 V (10 Vpp), unipolar CV 0–10 V, bipolar CV ±5 V, MIDI C4 (note 60) at **0 V** for 1 V/oct, gates at 10 V and triggers at 10 V for ~1 ms. The modeled supply rails are near ±12 V. So **0–10 V is not a universal maximum**, and arbitrary CAT numbers or normalized PCM samples must not be silently treated as volts.

The script-controlled voltage *display* is:

```c
event script.init {
    ui.panel("cv_demo", "CV monitor")
    ui.add("cv_demo", "voltmeter", "cv", "Pitch CV")
    ui.set("cv", -1.25)
    ui.show("cv_demo")
}
```

This displays `Pitch CV −1.25 V`. `ui.set` accepts signed values and rejects nonfinite text for display. **It does not yet sample every physical pin**: the graph still needs a calibrated, typed per-pin voltage tap. A disconnected/unbound meter displays `-- V`, not an invented reading.

The complete virtual piano in `rrscripts/rack-keyboard.rrs` demonstrates script-owned QWERTY/ZXCVB mapping, press/release, panic, and `rackbay.midi.note(note,on,velocity,channel)`. These MIDI messages are presently **virtual events**, not an ALSA output or fully connected MIDI-to-CV graph module.

## 9. Label-maker tape and themes

PatchBay/RackBay's annotation tool creates draggable text labels. Double-click a label with the Select tool to edit pasted Unicode, multiline text, font face/size, bold/italic, underline, and wrap width. The renderer uses Pango for emoji and a tape-style backing. Individual style choices persist with the layout; newly created labels follow Theme defaults.

**Config → Theme** now contains separate PatchBay and RackBay tape font, tape color and ink color settings. Scripts can style *their own* labels with `ui.font`, `ui.text_style`, and `ui.wrap`; a generic native script API to edit saved routing annotations by UUID is a separate feature and should not bypass annotation ownership.

## 10. Naming conventions and a release checklist

Use the namespace that owns the operation, with lowercase dotted names for functions/events: `ui.*` for controls, `routing.*` for real links and controls, `rackbay.*` for view templates and virtual MIDI, `timer.*` for schedules, `log.*` for diagnostics, `state.*` for short-lived values, and `setting.*` for persistent client settings. Use stable lowercase IDs for widgets, timer names and block selectors. Reserve slash-leading names for commands with required descriptions.

Older `gui.*`, `control.val/set`, and `panel.*` aliases are retained for compatibility but **new scripts should prefer `ui.*` and `window.*` as documented**. A UI widget's `control.set` alias is **not** `routing.control.set`, which changes a graph numeric source. No implicit conversion exists between PCM, Hz, dB, MIDI, CV and gate.

Before shipping a script, check: every command has a description, events filter `event.id`, timers are cancelled on unload, held keys release on focus loss, a call that can affect RF has proper host authorization, and new APIs are listed in `api.capabilities()` if they are advertised for discovery. Prefer a small reproducible test for every new native function. `/script debug` and the built-in scripting log are your starting point for errors.

**Next references:** [complete language/API](RUSTYSCRIPT.md) · [UI and placement](RUSTYSCRIPT-UI.md) · [RackBay modules and voltage](RACKBAY.md) · [worked examples](../rrscripts/)
