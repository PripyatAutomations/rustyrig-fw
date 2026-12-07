# Script-defined patchbay blocks

The reusable control-signal runtime is implemented in
`librustyaxe/rustyscript/script.block.[ch]`, with the typed C graph adapter in
`script.block.patch.c`. This is shared infrastructure for both client
Routing and server SrvRouting, not yet a selectable block in either UI.

## Script contract

```rustyscript
event script.init {
    block.input("cos", "bool")
    block.output("trigger", "bool")
}
event block.pin {
    if (event.pin == "cos") {
        block.set("trigger", event.value)
    }
}
```

Each graph block instance creates its **own RustyScript VM**. `event block.pin`
fires only in the VM bound to the destination block; it carries
`event.instance`, `event.pin`, `event.value`, and `event.previous`.
The script may use `block.get(pin)` to read its own current state and
`block.set(pin, value)` to set a declared output. Repeated unchanged
input values are coalesced. Supported control pin types: `bool`, `int`,
`float`, up to 32 pins per block instance. **No PCM, IQ, sample buffers, or
other audio-stream pin types are accepted.** Script blocks target custom
logic and control workflows that do not justify a dedicated C processor.

An example block script lives at `rrscripts/block-examples/cos-follow.rrs`.
It is a template and is not autoloaded or connected to audio.

The global event bus should report configuration/lifecycle/diagnostics only.
Pin delivery belongs to a **block-local queue** routed by stable instance ID.
Neither VM execution nor per-sample PCM should run on a real-time audio thread.

## Remaining live-graph integration

1. Add persistent script definition path and unique instance ID to the
   client/server audio route models; emit block inventory and pins on
   UI snapshots using the normal shared patchbay renderer
2. Discover trusted scripts from the packaged/user script directories and
   expose **Add → Script Block** in Routing and SrvRouting
3. Create/destroy the instance VM on the owner worker and route BOOL/NUMBER
   pin changes from graph edges to that exact instance through a bounded
   coalescing queue; output callbacks re-enter the graph on its owner context
4. Persist source reference, pin schema, instance parameters and connections,
   keeping undo/redo and live-edit semantics; validate schemas on reload
5. Separate any future PCM/IQ processing into an explicitly bounded
   real-time-safe buffer API (not arbitrary RustyScript callbacks)

This checklist is important: the current C graph adapter is **not yet wired**
into the runtime audio graphs or UI. A visual-only menu entry would give users
a block that cannot process pin events, so do not add it before steps 1–3.
