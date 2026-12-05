# Local SDR subsystem (rrsdr)

![Physical acquisition and slices](images/rrsdr-architecture.svg)

rrsdr is the local hardware owner, distinct from rrbridge (external receiver
protocols) and fwdsp (audio pipelines). One process owns one physical RTL-SDR;
rrclient and rrserver will attach through a local manager. Full-rate IQ stays
on the host. The diagram includes planned spectrum and rig integration.

![Independent digital tuning](images/rrsdr-slices.svg)

## USB discovery policy and connected-server priority

The GTK client does **not** enumerate RTL-SDRs during startup, passive
Receiver Directory refreshes, or public SDR browsing. `rrsdr --list` runs
on the client only after the user opens **Local RTL-SDR**. That action
first checks for an **authenticated rrprotocol WS/WSS connection to an
rrserver on this computer**. When such a connection exists, the button
redirects to **Cluster SDRs** instead of probing USB or starting a competing
client worker. Connections to KiwiSDR, OpenWebRX, SpyServer, IRC/IRCS or
any other non-rrprotocol receiver **do not** disable standalone local USB.

The Directory's Local SDRs category represents a running client-owned
receiver, not an automatically maintained local USB catalog. The server
still performs USB hotplug monitoring independently, and is the
authoritative source for Cluster SDRs. Server hotplug notifications
invalidate cached cluster devices and request an updated signed inventory,
so physically removed hardware is no longer presented as available.
Existing server slices are offered for reuse at their real tuning
frequency instead of the unrelated 100 MHz dialog default.

## Client access to RTL-SDRs

The main GTK toolbar now has two distinct SDR entry points:

- **Local RTL-SDR** discovers USB receivers attached to the client's computer
  using `rrsdr --list`. Choose the serial, hardware center MHz, tune MHz and
  AM/NFM mode, then **Connect**. The client starts its own independent slice
  `local.sdr.0`. It appears immediately as its own source block in
  **Routing**, with an editable stereo route and per-channel input gain
  controls. When auto-plumb is enabled it connects to the RX mixer by
  default; otherwise connect it manually. The local connection dialog also
  offers a linked -60 to +12 dB RX gain slider. Source gain/route settings
  persist across restarts. **Disconnect** stops the local hardware worker.
- **Remote SDRs** opens the Receiver Directory. Expand **Cluster SDRs**,
  select an RTL-SDR advertised by a connected rrserver, then use
  **Request Slice…**. This path is server-owned and requires permission;
  do not expect a remote USB device to appear in the local USB selector.

An empty local device list means that `rrsdr` cannot enumerate a usable
device: check installation, `rtl_test -t`, permissions, and driver binding.
Local hardware capture does not require an rrserver.

### Cross-process USB ownership and server priority

The `rrsdr` worker now acquires a **machine-wide, serial-specific USB owner
lease** before opening the dongle. This is a Linux abstract Unix-domain
socket lock, so it works across different Unix accounts without a
world-writable lock directory and is automatically released by the kernel
on worker termination, including crashes. `rrsdr --list` still only
enumerates devices; listing the same serial from the client and server
does not compete for the lease.

Server-created workers receive `RRSDR_OWNER_ROLE=server` from rrserver
and bind a separate **server priority lease** *before* attempting the USB
owner lease. When a standalone client worker sees this lease, it
voluntarily stops capture, closes the RTL-SDR handle and releases the
owner lease. The server waits up to five seconds to take ownership. If
a server already owns a dongle, a client worker will not start capture.
If there is no server-owned/claiming worker, standalone client capture
remains possible without connecting to an rrserver.

These leases are held by the **worker**, not merely by the UI or device
inventory. A server does not seize every detected dongle: it takes
priority when a server SDR worker is actually configured/started.
There is no forced USB handle sharing, and transition interrupts the
standalone client's PCM stream; the user must request a new server
slice through **Cluster SDRs**. If the server worker stops, the client
does not silently take the device back or restart transmission. A second
server instance attempting the same serial is rejected rather than
opening the USB device twice.

The kernel namespace is host-local (Linux abstract AF_UNIX), not shared
across containers with isolated network namespaces. Isolation must be
considered if running rrserver and rrclient in separate containers.
This is cooperative owner arbitration, not a security boundary against
an untrusted process that deliberately bypasses rrsdr.

**Server-first USB ownership:** If the client is authenticated to an rrserver
running on the same host (loopback, machine hostname, or a local interface
address), the **Local RTL-SDR** button opens the Remote SDR directory instead
of launching a second USB owner. Choose **Cluster SDRs → Request Slice…**
to receive the server's independent stream. The same guard rejects direct
`/sdr start` and `/sdr open` attempts, and a client-owned USB worker
releases the dongle if such a local rrserver connection becomes available.
No server connection means the original client-only path remains available.
This precedence check requires an authenticated local server connection;
a server process that has not been connected in the client is not detected
by this mechanism.

## Cluster SDRs: client-requested slices

The GTK SDR Directory projects discovered `sdr-device` rows from the already
cached resource catalog. Select a directly connected owning rrserver's RTL-SDR
and choose **Request Slice…** to allocate a separate `sdrN.sliceN` with its own
16 kHz mix/codec/transport path, or **Listen to an existing slice** to share
a specific slice selected from the owning server's inventory. This is a privileged
`msg.type=sdr`, `sdr.cmd=request-slice` operation: the server checks
`websdr.connect` / `websdr.admin` or owner/admin, verifies the USB serial,
and cannot move a shared receiver's hardware center or change an active slice.

The successful response includes the canonical slice and its
`#sdr-XXXXXXXX` room, which the client joins through its normal RX media
transport. The directory offers **Disconnect** (server PART) and
**Tune Slice…** (the existing `sdr-tune` control), with tuning limited to
the owner's ±1 MHz baseband and first-listener room authority. Transient
client-created slices are released when no listener remains, while shared
preconfigured slices are preserved. When a physical USB worker is serving
multiple slices, removing an unused owner is deferred instead of killing the
remaining streams. Client-requested slices are transient and are not restored from the configuration
DB after a hard server crash; explicitly configured receivers remain persistent.

Cluster SDRs advertised through another linked rrserver now carry the
verified USB-owning node UUID in their signed catalog parent. Requests for
`slices-list`, `request-slice` and `tune` are forwarded to that node over
the signed mesh control plane. Only the owner allocates USB/slice resources;
the client joins the advertised `#sdr-XXXXXXXX` room through the existing
linked-room and media relay. The ordinary VFO widget routes tuning using the
authoritative room owner, even when the GTK directory is closed.

**Cross-server permissions:** the account needs a local
`websdr.connect` or `websdr.admin` (or local admin/owner) privilege on its
connected server. The USB-owning node must also grant that same remote
`user@origin-site` principal `websdr.connect` or `websdr.admin` on the
destination site resource. Signed peering does *not* import administrator
privileges and `remote-admin` is not required for RX slices. Actual tuning
still requires first-listener control of the joined slice room, or the
appropriate explicitly granted destination control privilege.

Client-created slice rooms are advertised as signed transient room descriptors
and withdrawn as workers disappear. Remote listener sessions prevent
temporary-slice cleanup while they remain joined. Link loss and PART trigger
the ordinary room and media cleanup paths. Browsing never fetches public SDR
directory HTTP data.

Live multi-node hardware and audio testing is still required before treating
the workflow as verified on deployed clusters.


## Initial worker

Build with the default USE_RTLSDR=true. For a manual test:

```sh
mkdir -m 700 -p "$HOME/.cache/rrsdr"
bin/rrsdr "$HOME/.cache/rrsdr/rtl0.sock" 0000NES1 145700000
```

Use the actual USB serial (the example is one observed RTL2838UHIDIR); optional positional arguments are PPM and tuner gain
in tenths of a dB (default -1, automatic). The local USB device is owned exclusively by `rrsdr` for both client and
server. `rrbridge` is reserved for remote receiver connections; the old
`rrbridge-rtlsdr.so` target is no longer built.

Socket is Unix SOCK_SEQPACKET, owner-only by default; use a private directory.
The worker never removes an existing socket on startup. After an abnormal
exit, verify the worker is gone before removing its stale socket.

Each connection receives R READY or R BUSY. Send one record containing
TUNE <frequency-hz> <AM|NFM> to allocate or retune its slice. R OK or R INVALID
reports the result. PCM records begin with P and contain signed little-endian
16-bit mono samples at 16 kHz. STATS returns R drops=... iq-drops=...
Control responses and PCM currently share the socket; this is experimental
IPC, not a stable rrprotocol wire format. A slow reader may lose records.
The fixed hardware center and 2.4 MS/s sample clock are not changed by TUNE.
The usable window is center +/- 1 MHz. Maximum eight connections.

## Device permissions (Devuan/Debian)

If `rrsdr --list` succeeds under root but reports a USB serial error as
an ordinary user, fix device access rather than launching the radio worker as
root. Package builds install
`/usr/lib/udev/rules.d/60-rustyrig-rtl-sdr.rules` for the Realtek
`0bda:2838` device (mode 0660, group `plugdev`, optional seat ACL).

On machines without seat-based device access, add the appropriate local
desktop or service account to `plugdev`:

```sh
sudo usermod -aG plugdev "$USER"
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=usb
```

Replug the RTL-SDR and start a new login session to activate new group
membership. Verify the device identity with `lsusb`, then run
`bin/rrsdr --list` and `rtl_test -t` without sudo. The `plugdev` group
must already exist and any headless `rrserver` account also needs
access to the USB device. Other SDR USB IDs may need separate, narrowly
matched rules.

The packaged worker is `/usr/libexec/rustyrig/rrsdr`; client and server
use this path automatically outside the source tree.

## Kernel DVB driver ownership

The `rustyrig-rrbridge` Debian package (which currently ships `rrsdr`)
installs `/usr/lib/modprobe.d/rustyrig-rtl-sdr.conf` when RTL-SDR is enabled.
It blacklists only `dvb_usb_rtl28xxu` and `rtl2832_sdr` to leave the USB
interface available to libusb/librtlsdr; it does **not** blacklist shared DVB
core modules such as `dvb_usb_v2`. This intentionally disables using
RTL2832U receivers for kernel DVB-TV capture; remove the file to restore
DVB operation.

Blacklisting prevents future automatic module loading, but does not unbind a
device already in use. On the SDR host, after stopping any DVB applications:

```sh
sudo modprobe -r dvb_usb_rtl28xxu rtl2832_sdr
# Replug the USB receiver if either driver is still bound.
sudo -u rustyrig /usr/libexec/rustyrig/rrsdr --list
```

Verify the `rustyrig` service account can access USB; the blacklist does
not fix permissions. On headless hosts grant that account access through
`plugdev` as described above and restart the service for group changes.
A discovery log saying `completed` only means enumeration succeeded:
check `rrsdr --list` for the actual hardware count.

## First network receive test

This is a **server PCM streaming** test, not a raw network I/Q listener.
The RTL-SDR stays on the server's USB bus; `rrsdr` is spawned locally
and only 16 kHz RX PCM enters RustyRig's existing authenticated, negotiated
codec transport. Do not open the private Unix `rrsdr` socket to TCP.

## Hardware hotplug and discovery

`rrserver` scans local RTL-SDR USB devices once at startup. A Linux kernel
uevent socket listens for USB add/remove/change/bind/unbind and triggers a
debounced rescan; without uevents the service periodically rescans as a
fallback. The same server-owned inventory drives both the signed node
catalog (**Resource Explorer → SDR Devices**) and the Srv Routing Add
chooser. The **Scan RTL-SDRs** button performs an explicit fresh scan.
Discovering a USB stick never opens a receiver for IQ capture, creates a
slice, or grants access to transmit.

The supervisor checks the configured USB serial against that inventory before
spawning `rrsdr`. If a running worker exits, it refreshes inventory once:
when the serial is missing, it marks the slice offline and skips further
respawns until the corresponding device is rediscovered through hotplug,
fallback reconciliation, or a manual scan. The slice configuration and
independent RX channel remain intact for reconnection. A worker failure
with hardware still present retains the bounded retry policy.

The same watcher subscribes to PulseAudio/PipeWire-Pulse card, source and
sink changes and republishes **Audio Devices** in the global catalog.
The GTK server audio-device chooser refreshes when its dialog is open.
Hardware hotplug does not automatically change saved routing or PTT.

1. Confirm `./bin/rrsdr --list` works **as the rrserver service user**.
   The interactive login account and service account may have different
   supplementary USB groups.
2. The server invokes `rrsdr --list` at startup and publishes discovered
   USB receivers to the signed, node-owned global catalog. It watches USB
   add/remove events and refreshes the inventory automatically. **Scan
   RTL-SDRs** in the Srv Routing toolbar forces discovery on demand.
3. Connect as an owner/superadmin client, open **Srv Routing**, choose the
   connected server and **Refresh**. Under **Add → Devices → Remote RTL-SDR…**,
   select the USB device discovered by the global server hardware catalog.
   There is no manually typed USB serial.
4. Configure slice `sdr0` (its stream identity is `sdr0.slice0`) and choose
   center, tune frequency, mode, PPM and gain. To add a second independently
   tuned slice on the **same** USB stick, configure `sdr0.slice1` with that
   device selected. All slices sharing a physical stick must use the same
   center frequency, PPM correction and gain; slice tuning may differ within
   +/- 1 MHz. The server starts **one** `rrsdr` process for the device and
   opens a separate Unix seqpacket connection for each slice.
5. Saving a slice provisions an **independent** 16 kHz audio mixer, unique
   RX media UUID, subscriber-aware fwdsp codec instance and network transport:
   `sdr0.slice0 → sdr0.slice0.rx.mix → sdr0.slice0.rx.codec → sdr0.slice0.transport.rx`.
   No existing rig is required. Unlike the earlier implementation, the
   RTL-SDR's audio never enters a rig's `transport_mix` or another SDR
   slice's mixer. Srv Routing shows the per-slice chain; the current SDR
   internal RX connections default to an enabled chain when the
   slice is introduced, and may subsequently be disconnected or reconnected
   in Srv Routing. Saved overrides are authoritative; new slices receive
   independent default links rather than altering existing slices.
6. The server logs the media UUID and the dedicated `#sdr-XXXXXXXX` room
   under `sdr.media`. The successful slice-save reply returns this room
   to the configuring GTK client. That client automatically requests JOIN
   on the owning server; on JOIN confirmation, normal RX autosubscription
   starts. Other clients can join/listen independently. No PTT or TX stream
   is created, and no receiver is automatically mixed into another stream.
7. **Managed RTL-SDR receivers** shows the hardware worker and each slice's
   tuning status. If a slice is offline, check the shared physical worker
   and service account's USB access. If it is receiving but silent, check
   the stream's media subscription and codec, the logged room, and whether
   there is activity on the tuned frequency.

The standalone `rrsdr` worker already supports up to eight slices on one
hardware device. Server-side slice configs can now share that same worker;
their PCM, mixers, encoder instances and media identities remain separate.
Changes to the common hardware center/PPM/gain require consistent settings
across all active slices. The GTK patchbay persists independent positions for all four blocks and
supports disconnecting/reconnecting the source→mixer, mixer→codec, and
codec→transport RX cables. These cable edits control the server PCM path.
Cross-slice and physical-rig audio connections are not automatically
created; explicit arbitrary mixer fan-in/fan-out remains future work.
Hardware and end-to-end subscription tests are still required.

## Live VFO tuning from the client

A configured and tuned slice publishes its own name, center frequency,
observed frequency and demodulation mode with its RX `media.available`
announcement. Select/join the slice's `#sdr-XXXXXXXX` room to expose the
**normal floating VFO widget** in rrclient. Its frequency digits (including
wheel/arrow stepping and direct entry) and Mode selector target only that
slice, not whichever physical rig happens to be in another room.

`AM` and `NFM` are currently the supported demodulators; the normal
FM selector maps to NFM for RTL-SDR. The shared USB hardware center stays
fixed and each slice may tune independently within ±1 MHz of that center.
The server accepts tuning from owners/elmer operators, or from an RX-privileged
user who has joined that particular slice's room. There is **no TX/PTT**.

For configuration work, right-click the slice source or its mixer/codec/
transport blocks in **Srv Routing → Tune VFO…** to open a standalone instance
of the same GTK digit VFO bound to that slice. Normal listening requires
no Srv Routing/admin panel.

Srv Routing also supports explicit **typed control cables**: a physical rig
backend's `VFO_OUT` may drive `sdr0.sliceN.FREQ_IN`, and its
`MODE_OUT` may drive `sdr0.sliceN.MODE_IN`. These connections are saved
with the server's versioned routing graph, and the server evaluates the
observed VFO-A frequency/mode while the SDR worker is running. Frequency
is clamped by the slice's shared hardware center; only AM/NFM modes
are supported. These are read-only observations of the source radio,
so no tuning command, TX, or PTT is ever sent back to that rig.
Disconnect the cable to return the slice to independent widget control.

The worker protocol's unsequenced `R OK` response is authoritative. The
server serializes/coalesces rapid digit changes per socket and republishes
the acknowledged frequency/mode; rejected changes do not become the
published VFO state. Multiple slices retain separate streams and tune state.

## Planned routing

![Local SDR patchbay](images/rrsdr-patchbay.svg)

Expose hardware and slice resources through a common manager; implement
separate reliable control and bounded media channels, FFT demand, device
enumeration, and additional demodulators. Then remove the temporary direct
RTL-SDR bridge adapter and split the Debian worker package from rrbridge.
The standalone worker is currently staged in rustyrig-rrbridge for transitional
packaging. Both applications launch it locally; live multi-slice patchbay
management and cluster resource publishing still need further integration.

The diagrams are architectural illustrations, not screenshots or measured RF
data. Compilation and hardware tests are required before production use.


## Physical-device waterfall (in progress)

A physical receiver exposes one `sdr#.waterfall` source, **not** a separate
spectrum stream for every `sdr#.sliceN`. The existing Kiwi/rrbridge generic
spectrum row and `rf01` network codec are authoritative; RTL-SDR is a
different provider for the same waterfall transport, subscription system, and
RF spectrum widget.

The `rrsdr` owner computes one 1024-bin FFT over the full hardware 2.4MS/s
capture and normalizes it to `rr_bridge_spectrum_row`, with actual physical
RF low/high bounds. Its local `W` seqpacket record contains that established
host-local row structure. `WATERFALL ON` assigns a single dedicated waterfall
subscriber socket slot for the hardware owner; a second request returns
`R BUSY` instead of duplicating rows across virtual slice sockets.
`WATERFALL OFF` releases that subscription. PCM and tuning continue on each
slice's independent socket.

Server-side integration must hold **one** waterfall subscription per physical
USB owner, and publish that once through its room-authorized WATERFALL media
channel. Multiple client views of that physical SDR share the same upstream
source. The server should use existing `rr_rf_wire_pack()` and
`ws_media_broadcast_subscribed()` and the client should reuse the generic
remote RF decoder/renderer, not introduce an RTL-specific rendering protocol.
Use a single device-oriented subscription even when the same user holds two
or more virtual audio slices.

Viewport pan/zoom crops the received hardware spectrum and never retunes the
physical receiver. A separate privileged **Move hardware center** operation
may be added later with coordination among all active slices. Virtual
slice tuning remains independent within captured hardware bandwidth.

**Status:** worker FFT and one-subscriber IPC are committed. Server-side
waterfall media provisioning/fanout, subscription demand, client/GUI integration,
and live hardware validation are unfinished. Run
`sh rrsdr/tests/test_waterfall.sh` for the synthetic bin-alignment test.
