# Local SDR subsystem (rrsdr)

![Physical acquisition and slices](images/rrsdr-architecture.svg)

rrsdr is the local hardware owner, distinct from rrbridge (external receiver
protocols) and fwdsp (audio pipelines). One process owns one physical RTL-SDR;
rrclient and rrserver will attach through a local manager. Full-rate IQ stays
on the host. The diagram includes planned spectrum and rig integration.

![Independent digital tuning](images/rrsdr-slices.svg)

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


## Hardware-wide waterfall (in progress)

The physical `rrsdr` owner generates a single FFT over the **entire 2.4 MS/s
hardware capture**, not over a virtual DDC slice. Every connected slice can
opt into the same FFT by sending `WATERFALL ON` on its seqpacket socket, or
stop receiving rows with `WATERFALL OFF`. This does not change hardware
tuning, audio demodulation, or another slice's VFO.

A waterfall record is `W` followed by the little-endian 32-bit **hardware
center frequency**, little-endian 32-bit **sample rate**, little-endian
16-bit **number of bins**, then that many 8-bit log-power bins in ascending
frequency order after FFT shift. Initial format: 1,024 bins at up to 10 Hz;
0–255 covers approximately -120 to 0 dBFS. The client must treat the center
as the *hardware* center, never as the subscribed virtual slice's tuning.

**Pan design:** viewport pan and zoom change only the display's frequency
window. They must not retune the receiver. When panning reaches the physical
capture edge, show the limit. A separate **Move hardware center** action
requires hardware-level permission and coordination with all active slices:
never silently move the shared tuner because one listener dragged a
waterfall. The slice's VFO may tune independently within the valid IQ band.

The worker-side FFT and opt-in local IPC record are implemented. rrprotocol
transport, room subscription gating, and RF spectrum rendering remain TODO;
a local `W` record must not be advertised as a working remote waterfall.
Run `sh rrsdr/tests/test_waterfall.sh` for the synthetic FFT/bin test when
FFTW3 development files are installed.
