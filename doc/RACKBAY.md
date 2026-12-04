# Rackbay (experimental visual view)

Under **Routing → Settings**, enable **Rackbay faceplates**. The toggle
persists in the client database. Rackbay uses exactly the same graph,
wires, pin coordinates, drag targets, routing policy and PTT permissions
as the ordinary patchbay. Its slate-metal modules use compact rails,
small screw heads and a colored top accent; other finishes can be
declared by scripts. There is no separate audio engine.

### Script modules

Rackbay scripts reside in `rackbay/*.rrs` below the configured client
script root (usually `~/.config/rustyrig/scripts/rackbay/`). The
client loads them at startup and exposes them in the Scripts Manager,
including normal user-copy editing and reload. Administrator and
packaged defaults are looked up beneath
`/etc/rustyrig/scripts/client/rackbay/` and
`/usr/share/rustyrig/scripts/client/rackbay/`. User definitions win.

A packaged example is `standard.rrs` in that directory. A definition
uses RustyScript's ordinary `script.init` event:

```text
event script.init {
    rackbay.module("proc.utility.", "Signal Processor", "silver")
    rackbay.module("osc.", "Signal Generator", "copper")
}
```

`rackbay.module(selector, title, finish)` registers a view template
whose selector is an exact block ID or ID prefix. Longest matching
prefix wins. The built-in finishes are `slate`, `silver`,
`copper`, and `blue`. Templates change the **display subtitle and
faceplate finish**, not the stable ID, port definitions or backend.

For future typed-control layouts,
`rackbay.control(selector, property, kind, label, min, max)` stores
declarative property metadata. Supported kinds are
`knob`, `slider`, `meter`, `switch`, `led`, and `text`.
`rackbay.modules()` lists selectors, and `rackbay.get(selector)`
describes one. **These control definitions are not yet interactive**:
the standardized property registry, validation, animation and actual
binding to backend state must come first. The GUI does not fabricate
control widgets that would appear functional without a working binding.

### Planned typed property model

A property descriptor should have a stable ID, type, range or enum,
unit, direction, mutability, authorization scope, update cadence,
source/version and live value. Scripts, GTK, TUI and exported Rackbay
modules must use the same descriptor and validation. The inspector
should generate its editors from these descriptors instead of
repeating ad hoc dialogs.

All appearances are presentation only. A Rackbay cable is never an
independent authorization to transmit or access remote hardware.
