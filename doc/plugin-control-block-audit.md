# Generic controls and plug-in block audit

## Principle

A slider, knob, switch, button, LED, meter, text display or color control is
a **view of a typed endpoint**, not an audio block, GPIO block or CAT command.
The owner of the endpoint supplies its schema, observation and permission;
librustyui supplies reusable controls and cables, and RustyScript supplies
bounded typed signal routing. A client UI may display a server-owned endpoint
without locally opening the underlying device.

**Do not use the block's display title or string prefix to determine
compatibility or its executor.** Plug-ins must be able to register descriptors
and supply endpoints with the same types and capabilities as built-ins.

## Existing reusable pieces

- `librustyui/gtk.patchbay.render.h` already exposes reusable typed
  `rr_gtk_graph_port_t` descriptors and rack face controls:
  `KNOB, SLIDER, METER, SWITCH, LED, TEXT`.
  `rr_gtk_graph_ports_compatible()` is a shared strict compatibility
  preflight in the renderer; it checks enabled/direction/type and isolates
  PTT semantic roles. The actual application still authorizes/execut​es links.
- `rustyscript/signal.gate.h` supplies the canonical
  `rr_signal_pin_t`, generic typed value/pin resolution and a real
  non-audio-specific A/B selector accepting BOOL or NUMBER select.
  The audio-specific A/B switch should continue to say **Switch, A/B, Audio**;
  use the typed A/B implementation for a generic selector of *any*
  compatible concrete signal (no audio special case).
- `rustyscript/patchbay.h` already has a named typed C graph with
  `rrs_patch_port_metadata()` (role, unit, min/max), cable fanout and
  `rrs_patch_ab_switch_add()`. Do not create another patch format for
  generic control cables or make the GTK renderer a DSP executor.
- The client compact control publishes a stable `control.<uuid>` numeric
  output. It can feed oscillator parameters, LV2 properties, mixer gain and
  now utility NUMBER inputs including Beep Buster REDUCE dB; it is not yet
  a universal port-to-port connection API.
- `rrserver/gpio.blocks.c` is an independent server-owned GPIO executor
  and configuration protocol; `gtk.server-gpio.inc` draws its SrvRouting
  blocks. Remote writes must remain authenticated and owner-authorized.

## Hard-coded paths found in the current block audit

| Current area | Special case to migrate | Destination |
| --- | --- | --- |
| Client compact control drag (`gtk.audio-routing.c`) | Chooses targets by `osc.*`, `proc.utility.*`, LV2 worker and gain IDs, with bespoke request verbs | Resolve target by typed port descriptor; call owning adapter's bind operation |
| Client audio utilities (`audio.blocks.c`) | `kind=='F'` to expose Beep Buster dB and `kind=='V'` for speech COS; control source validator accepts a fixed set | Export dynamic port schemas, units, conversions and bindings from utility provider |
| Client oscillator and LV2 | Numeric bindings use different ad hoc request structures | Same NUMBER source contract, distinct backend property adapters |
| Server GPIO (`gpio.blocks.c`) | Accepted classes are hardcoded `gpio,relay,led,transistor,mosfet,buzzer`, with custom control links and rendering | Plug-in provided device class descriptors and typed Boolean/Number ports; bind to hardware on rrserver |
| Server rig backend (`gtk.server-routing.c`) | Rig pins, backend properties and permission checks built with fixed rig field rules | Server sends published properties and capabilities; UI remains generic |
| Audio A/B blocks | DSP-specific W/D switch applies only to PCM streams | Keep explicit audio name; provide generic `rr_signal_ab_select()` for other signal types |
| Script-authored blocks | `rrs_script_block_t` pins are currently BOOL/INT/FLOAT only | Extend via versioned plug-in port descriptors, without running real-time audio through VM |
| Patchbay rendering | Fixed `RR_GTK_GRAPH_SIGNAL_*` codes, but generic named ports already available | Keep stable physical signal IDs; add versioned user-defined payload schemas without changing existing wire enum values |

This is an architectural audit, **not** a claim that all items are
already migrated. More call-site testing and both routing editors' live
connection paths are required.

## Proposed host-neutral endpoint ABI

A provider/plugin registers a stable block class and instance name, e.g.
`gpio:relay`, `rig:ft991a`, `lv2:plugin`, `script:timer`.

- `list_classes()` and `describe_instance()` return typed, directioned
  ports with stable names, units, optional min/max/step, read/write flags,
  roles and capabilities. Optional providers appear/disappear at runtime.
- `read(instance,port)` returns a typed observed value plus validity,
  timestamp, status and source. Cached requested values are **not**
  equivalent to hardware confirmation.
- `request(instance,port,value)` validates ranges, permissions, type and
  capability on the **owning host**; an accepted request is not reported as
  a confirmed new state.
- `subscribe(instance,port)` delivers bounded, coalesced observations;
  `stop`/unload invalidates outputs and deasserts physical actuators
  to configured safe states. Do not reassert persisted relay outputs.
- `bind(source,output,dest,input)` uses typed ports and explicit
  conversions. NUMBER→BOOL needs a threshold/hysteresis adapter; TEXT and
  SERIAL need matching ports; PTT requires separate TX authority. No
  implicit coercion of PCM/IQ/serial/string to numeric.
- Version and capability checks apply to plugin registration and remote
  protocol. Unknown classes remain saved as offline placeholders; never
  discard their layout, wires or properties.

## Concrete migration sequence

1. Lift `control.<uuid>` widgets into a shared model with stable
   instance ID, widget kind, native range/step, units and value observation.
   A widget's geometry is independent of its target binding.
2. Bridge both editors to the same typed pin resolver: physical/control
   sources provided by plugins are treated just like built-in sources.
   Each editor still authenticates its own mutations.
3. Migrate Beep Buster, oscillators, LV2 controls and client gain to
   per-property adapters, preserving existing saved connections.
4. Add server GPIO as a provider rather than special-cased graphics;
   relay NO/NC and status LEDs must reflect observed coil state only,
   not claim verified mechanical contact continuity.
5. Expose the shared generic A/B selector and Boolean/numeric converters in
   Add > Control. Add regression tests with two fake plugins, an absent
   provider, permission denial, mixed types, role-restricted PTT and
   persisted layout.

## Map accessibility

`gtk.map.c` now offers a persistent **75–250% label-size slider** under
Map > Layers & Filters. It scales country/city labels, gridsquares,
decodes and user markers without changing geographic zoom. The compact\nlegend keeps its fixed UI layout; collision
metrics respond to the larger text. It remains a per-client display setting.
