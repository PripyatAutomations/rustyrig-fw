# Control-signal timing blocks and repeater sequencing

Status: native monotonic EDGE, DELAY-STRETCH, ONESHOT, WATCHDOG,
LATCH and PULSE operators are implemented in `librustyaxe`. Both
RustyScript hosts expose an isolated per-script `routing.sequence.*`
graph with INPUT, EVENT and PLAYBACK nodes, event/Boolean wiring, trigger,
cancel, configuration and playback DONE/ERROR. The script-level graph is
executable, but its blocks are **not yet visible as independent
global patchbay nodes**. Host requested-PTT and authorized courtesy-hold
wiring are also outstanding. The client logic model's original scheduled
TIMER sources remain separate from these per-script operators.

## Solar Timer (client control patchbay)

The **Add → Timers → Solar Timer** block exposes three independent Boolean
sources:

- **OUT**: maintained HIGH between DUSK and the following DAWN, otherwise LOW.
- **DUSK**: one-shot HIGH pulse on the configured sunset/twilight transition.
- **DAWN**: one-shot HIGH pulse on the corresponding morning transition.

The two one-shot pins are sampled by the core's 1-second scheduler and return
LOW on the next tick. They are **not** maintained day/night indicators.
Neither pulse is replayed during startup, graph restore or reconfiguration.
The normal OUT state is re-established immediately from computed solar times.
Pins are named `timer.N`, `timer.N.dusk`, `timer.N.dawn` in the control
graph; they are real sources, not purely decorative GTK ports.

The properties editor opens when a new Solar Timer is added. It sets **DUSK offset** and **DAWN offset** independently
(positive or negative minutes), and offers a **Civil twilight (-6° sun altitude)**
or approximate **RF greyline (-3°)** threshold for both events. Coordinates
must be supplied and enabled. Missing solar events at polar latitudes produce
invalid state rather than a fabricated transition. This is astronomical
timing, **not an HF propagation prediction or a geographic greyline path
following an RF signal**.

The old separate Dawn and Dusk Add entries are replaced by this unified
block. There were no existing wires to migrate.

## Common signal model

All control pins are typed BOOL or EVENT, never PCM. A BOOL has explicit
(valid,level) state, and an EVENT is one discrete, timestamped trigger with an
origin ID. Avoid representing a zero-width trigger by toggling a boolean
twice inside one graph evaluation. Event handling is queued in the core event
domain, ordered, bounded and does not run code on the audio callback.
Invalid/disconnected sources are neither false nor edges. An attach/restore
must establish baseline state without generating a surprise RISE/FALL.
Cycle detection prevents loops through combinatorial edges, while a
scheduled timer edge is a permitted causal boundary. Every timer and hold
uses a monotonic clock.

## Reusable blocks

- EDGE: BOOL IN; EVENT RISE/FALL/CHANGE. Optional debounce.
- DELAY-STRETCH: BOOL IN and RESET, BOOL OUT, EVENT TRIGGER. Configure
  independent on-delay and off-delay, minimum active duration, trigger edge,
  pulse/event policy and whether new transitions restart or coalesce delay.
  A pending delayed rise is canceled if the input falls before it matures;
  an off-delay extends the high state after the source falls.
- ONESHOT: EVENT TRIGGER/CANCEL, BOOL ACTIVE and EVENT DONE. Configurable
  duration, retrigger policy (ignore/restart/extend/queue) and optional
  stop when triggered. Trigger input is imperative: creating the block
  must not start it.
- PLAYBACK: EVENT PLAY/STOP, BOOL BUSY, EVENT DONE/ERROR with operation ID;
  never emit DONE on failure (emit ERROR). A STOP emits a canceled completion
  event distinct from normal success.
- WATCHDOG: EVENT ARM/KICK/CANCEL; BOOL ACTIVE and EVENT EXPIRED.
  Timeout is a fail-safe; no automatic PTT permission is granted.
- LATCH: EVENT SET/RESET; BOOL Q, NOT-Q.
- COUNTER/DIVIDER: EVENT IN/RESET, EVENT OUT, integer COUNT; useful for
  periodic station-ID and every-N-call courtesy behavior.
- COMPARATOR/THRESHOLD: numerical IN and numeric setting; BOOL OUT,
  optional hysteresis, for signal strength/level-triggered sequences.

Add pulse width and debouncing as attributes on EDGE/DELAY-STRETCH instead of
requiring each small feature to become another block. Keep named ports and
positions persistent across client/server and script reloads.

## Repeater example: fall edge -> courtesy tone

Use **requested RX talker PTT** (the user's intended transmission), not
hardware PTT readback, as the edge source. The hardware may remain keyed
through a safe courtesy phase, and must never re-trigger its own courtesy
logic.

1. RX talker requested-PTT FALL -> EDGE.FALL.
2. EDGE.FALL -> optional DELAY-STRETCH.TRIGGER (quiet time / debounce).
3. Trigger -> playback PLAY on the script's `rrs.repeater` courtesy output,
   and arm a bounded WATCHDOG.
4. Playback BUSY -> explicit courtesy-hold request; completion DONE
   clears the hold. ERROR and watchdog EXPIRED force release.
5. The authorized TX arbiter derives final hardware PTT from requested PTT,
   the bounded authorized courtesy hold, and TX policy/inhibits. The
   arbiter cannot be bypassed by graph wiring. On a new RX talker,
   preempt/suppress the pending courtesy tone according to configured policy.
6. Audio is wired independently to the named PCM output and selected TX/local
   mixers; PLAY does not select a sound device, auto-wire, or key a radio.

A script should be able to expose `rrs.repeater` pins (PLAY, STOP, BUSY,
DONE, ERROR plus `courtesy` PCM output) and select which output a melody
uses. This needs the still-outstanding script-owned audio port registry.

## CW ID

A periodic interval timer or elapsed-since-last-ID timer triggers a CW ID
playback through a dedicated audio port; use a bounded TX arbiter request
if an ID is to be transmitted. A CW keyer can be a separate sink from the
audio tone generator. Configurable defer-until-idle, max defer, cancel on new
talker, and explicit legal station-ID policy are preferable to hard-coded
behavior. Timer source and courtesy scheduler must not independently toggle
hardware PTT.

## Persistence and recovery

Serialize block configuration, stable pins and wire IDs; do not serialize
active operations, outstanding delay timers or live PTT state. On restart,
all timers and holds are disarmed until the host has re-established current
source levels and authorization. A disabled/unloaded script sends invalid
status and cancels pending plays/timers; it cannot leave an active hold.

## Implementation order

- Extend shared control graph's typed pin/event transport and unit tests.
- Add edge and delay/stretch core primitives, timer trigger input and watchdog.
- Extend server control model with equivalent validation and serialization.
- Add GTK/TUI block descriptors, configuration widgets, saved layouts.
- Wire script playback DONE/ERROR/BUSY and safe TX hold arbiter after
  script-owned PCM audio ports are operational.
- End-to-end tests: false edge on restore, noisy PTT transitions,
  retrigger, timer cancellation, bad scripts, playback errors, watchdog
  timeout, server restart and loss of TX authorization.
