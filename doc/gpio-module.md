# rustyrig-server-gpiod: optional server GPIO and external devices

GPIO is **server-owned**, not CAT and not a generic display-brightness
control. The GTK client never opens /dev/gpiochip* or loads libgpiod.
The selected server owns all device discovery, leases, output writes and
observed state. Brightness can separately be CAT, sysfs, DDC, PWM, etc.
and must be advertised by its actual device driver.

## Runtime and packaging

- Optional Debian package **rustyrig-server-gpiod** installs
  `rustyrig-server-gpiod.so` in the rrserver module directory.
  No libgpiod SDK is required to compile the rrclient or the server core.
- rrserver probes and loads the module on startup when installed. It
  registers `RRGPIO_PROVIDER_ABI` and exposes libgpiod-v2 chip/line
  enumeration, claims, logical read/write and safe release via a versioned
  function-pointer table.
- Existing `[gpio:alias]` configuration mappings and the
  `rr_hardware` registry continue to own their old workers' lines.
  Their libgpiod operations now use the module adapter, not a second
  duplicated lease registry. Existing mappings appear **read-only** in
  SrvRouting; they cannot be commandeered through the new admin API.
- Fresh remote devices use `server_gpio_blocks` SQLite records (name,
  canonical chip path, chip-relative line offset, input/output, active-low,
  logical safe value, device class and graph position). The server owns
  an exclusive `srv-routing` lease for each available device.
- Output restore always begins at configured safe value; SQLite never
  restores previous ON states. A single bounded worker serializes GPIO
  reads and writes, including a periodic observation readback.

## SrvRouting

`Add > External` contains a disabled **Placeholders** heading, separator,
**GPIO Line**, **Relay**, **LED**, **Transistor**, **MOSFET** and **Buzzer**.
Each entry opens a Properties dialog listing the selected server's
available chips and unclaimed numbered lines with kernel-provided names
and consumers. Existing blocks show chip/line, polarity, direction and
safe value read-only. Remove/recreate a mapping to change its claimed
physical line. Changes require the server's owner/superadmin privilege;
listing requires admin or owner and respects remote-admin access.

Blocks show `SET` (Boolean input, only for configured outputs),
`VALUE` (observed Boolean output), and `FAULT` (Boolean output).
Relay blocks additionally expose inferred logical `NO` and `NC`
Boolean state ports. The drawn relay contact/coil and small pin LEDs
indicate **observed logical GPIO level**, not physical contact continuity:
a real contact-feedback wire needs a separate GPIO input and driver.
LED/transistor/MOSFET/buzzer glyphs are illustrative symbols; selecting
them does not grant extra GPIO current, PWM, SPI or I²C capabilities.
Use an appropriate relay driver/flyback protection, FET gate driver and
current-limiting resistor. A GPIO output must not drive an inductive
load or high-current display directly.

GPIO block positions are stored on the server rather than in rrclient's
local audio graph. The client receives a read-only state snapshot every
two seconds while SrvRouting is visible. A separate full inventory
query is made when opening/refreshing the editor, not on each state tick.

### GPIO Boolean links

`VALUE` or a relay `NO`/`NC` logical contact may be patched to
another configured GPIO output's `SET`. Links are stored separately
in `server_gpio_links` and executed on rrserver's GPIO worker,
with one incoming link per sink and cycle rejection. If a source is
unknown/faulted the destination is sent its configured safe value.
Disconnect also requests the safe value. Saved cables cannot claim
a new line or bypass backend PTT authorization.

This initial executor carries **Boolean GPIO-to-GPIO signals only**.
The display/relay glyphs cannot yet switch arbitrary audio, serial,
numeric or text payloads. The existing audio A/B processor is separately
labelled **Switch, A/B, Audio**. Generic typed A/B switching already has
host-independent primitives in librustyscript
(`rr_signal_ab_select`, `rrs_patch_ab_switch_add`), but connecting
those into SrvRouting's executable server-owned non-PCM signal fabric
remains work; don't present a fake working generic switch.

## RustyScript (rrserver only)

```c
gpio.list()                // array of names for configured server GPIO blocks
gpio.get("status_led")     // observed bool or null if unknown/faulted
gpio.set("status_led",true) // request accepted into worker queue, not HW ACK
```

A script cannot specify a raw `/dev` path, claim new GPIO hardware, or
address rig-owned legacy mappings. Names are script-safe and stable.
`gpio.watch`, per-block runtime script authorization and hardware
completion callbacks are **not yet implemented**.

## Protocol and safety

Read-only `gpio-list` and `gpio-status` use the existing authenticated
admin transport. Owner/superadmin-only `gpio-configure`, `gpio-remove`,
`gpio-set`, `gpio-move`, `gpio-connect` and `gpio-disconnect`
are server-owned operations. An acknowledged command means it was queued,
**not** that the hardware changed state. The worker readback supplies
observed values, faults and availability. The physical line's owner
remains solely the server.

Do not use a normal generic GPIO output for safety-critical SCRAM, PA
inhibit or interlock controls without an independent fail-safe hardware
path. Safe release is attempted, but a power failure or disconnected
controller cannot be guaranteed to de-energize externally.

## Validation status and remaining work

- A mock GPIO host ABI/lease test exists in `rrgpio/tests/host_mock.c`
  (`make test-gpio-host`) with GitHub Actions smoke workflow.
- `make test-gpio-provider` exercises provider discovery when the
  libgpiod-v2 SDK is installed; it never intentionally drives GPIO.
- **Not yet compiled or physically verified** as part of this change
  set. Test on a GPIO simulator before driving a relay.
- Need end-to-end tests for server admin privileges, stale readback,
  reconnects, force release, hotplug and persistence under error.
- Need the general non-PCM typed control/switch executor and adapter
  blocks for I²C/SPI/PWM displays and other non-Boolean devices, plus
  genuine device-feedback sensors to verify relay contacts.
