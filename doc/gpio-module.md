# rustyrig-server-gpiod: optional GPIO provider and graph integration

GPIO is a **host hardware provider**, not CAT and not a way to change a
server's or client's display brightness by default. Display backlights might
use sysfs, DDC, a mixer, GPIO/PWM or radio CAT. The actual backend advertises
its capabilities; no provider should impersonate another one.

## Implemented foundation

- An independently buildable `rustyrig-server-gpiod.so` using **libgpiod v2**.
  The package `rustyrig-server-gpiod` installs the module in rrserver's module
  search directory only; rrclient never loads or claims GPIO. A missing module must be ordinary.
- `inc/rrgpio/provider.h` is a versioned, process-local API for enumerating
  chips and lines (chip path/name/label, line offset/name, owner/used state,
  active-low status). It never opens or claims a line for discovery.
- `rrgpio_provider_claim()` revalidates the line, rejects already-claimed
  lines and delegates to the existing `rrgpio/line.c` exclusive lease,
  active-low, safe startup and safe release implementation.
- Only canonical `/dev/gpiochipN` paths and chip-relative line offsets are
  accepted by this provider.
- The module is now loaded and registered by rrserver when installed. It
  does **not** register network commands or script natives and claims no pins
  merely because it was loaded.

The existing server `features.gpio` implementation has *not* yet migrated
to this module: `rrserver/gpio.c` and the existing named hardware mappings
still use the statically linked adapter when that feature is enabled.
Do not remove that implementation until the new provider is tested and its
hardware-registry ownership has been transferred without regressions.

## Intended shared patchbay behavior (not yet implemented)

`SrvRouting > Add > Devices > GPIO` binds to the **selected server**,
with inventory returned from that server rather than scanning the client's
machine. `Routing` has no GPIO device block. No hard-coded chip names or
implicit mapping of /dev/gpiochip0 between hosts.

Double-click / right-click > Properties should present:
- Host/server, named block ID and descriptive label
- Discovered chip list (path + kernel label) and the selected chip's
  enumerated numbered lines with name/consumer/busy flags
- Input/output direction, active-low, output safe value and read-only state
- Current observed value and a clear hardware error/unavailable indicator

Pins should be typed: **VALUE** (boolean output, observed input state),
**SET** (boolean input for configured outputs only) and **FAULT** (boolean
output). Optional edge notifications need a bounded event queue, not a busy
poll in the GTK render thread. GPIO values are discrete, not 0–100 sliders.
Block configuration persists, but a reopen must *never* implicitly assert
a previous output value. A lost device, failure, unload, disconnect or graph
change must de-energize to the configured safe state when physically possible.

## Authorized script API contract (not yet implemented)

Expose the same stable, host-qualified block identifiers to RustyScript:

- `gpio.list(host)` — enumerated configured blocks, not arbitrary chips
- `gpio.get(host, id)` — returns observed VALUE/FAULT or unavailable
- `gpio.set(host, id, value)` — boolean output write (authorized and
  acknowledged); never opens a raw path
- `gpio.watch(host, id, callback)` — rate-limited change/fault events

GPIO calls execute only on rrserver's hardware executor. Client-originated
requests traverse the authenticated rrprotocol permission path; server-local
scripts must still be constrained to explicitly configured blocks. Untrusted scripts cannot select arbitrary `/dev` paths,
claim new lines, bypass a block's permissions or key PTT. GPIO graph edges
do not grant transmit permissions. Define the native API in the shared
RustyScript registration layer rather than inventing a GTK-only parser.

Hardware block grants should be independent of rig TX authority. Treat
`SCRAM`, PA inhibit and other critical outputs as restricted/safety-critical
with dedicated fail-safe enforcement, not generic script-writable GPIO.

## Remaining integration work

- Register the provider with rrserver and move server hardware mappings to
  it before removing existing statically linked libgpiod support.
- Add an authorized chip/line inventory and configured-block control protocol,
  tied to the owning host and an immutable block UUID.
- Add reusable GPIO block model, typed ports, persistence and Properties editor
  in librustyui, instantiated exclusively by the SrvRouting editor.
- Wire the RustyScript natives to authenticated block operations and supply
  mocked-device tests (including denial, busy, unplug and safe-release cases).
- Add CI packaging/build tests with libgpiod v2. Hardware tests need a GPIO
  simulator or loopback board and explicit opt-in.

A successful `rr_module_init()` is **not** evidence these features are live.
