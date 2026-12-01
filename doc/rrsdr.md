# Local SDR subsystem (rrsdr)

![Physical acquisition and slices](images/rrsdr-architecture.svg)

rrsdr is the local hardware owner, distinct from rrbridge (external receiver
protocols) and fwdsp (audio pipelines). One process owns one physical RTL-SDR;
rrclient and rrserver will attach through a local manager. Full-rate IQ stays
on the host. The diagram includes planned spectrum and rig integration.

![Independent digital tuning](images/rrsdr-slices.svg)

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
   owning server and **Refresh**. Under **Add → Devices → RTL-SDR +
   RX slice…**, select the discovered USB device (e.g. `0000NES1`) from
   the global hardware catalog. There is no manually typed USB serial;
   unavailable hardware is not presented as a selectable device.
   The form creates one RX-only slice per configured receiver; an independent
   multi-slice add-block operation is not implemented yet. Name it `rtl0`,
   select an existing **PCM destination rig**, and set the hardware center
   and receive slice frequency within +/- 1 MHz. For a preliminary
   VHF receive test, try `162550000` for both and `NFM` (only if an
   audible signal is present on that frequency in your region).
   Keep PPM at 0 and tuner gain at -1 initially.
4. Save receiver, then **Refresh** server routing. The
   `<rig>.sdr.rtl0` RX block exposes `PCM_OUT`. Connect it to that
   rig's network/transport RX mixer path, enable the relevant persisted
   auxiliary-to-transport cable, and **Save** routing. A configured
   receiver alone does *not* imply an active network cable.
5. Open the rig from a **different rrclient on another machine**, subscribe
   to its receive audio/codec, and listen. SDR injection is RX-only; it
   never requires or grants PTT.
6. Back in **Srv Routing → Managed RTL-SDR receivers**, look for
   *Receiving*. If it stays *Connecting* or *Offline*, inspect server
   logs and the service account's USB access. If it says *Receiving*
   but the remote client is silent, verify the `PCM_OUT` network cable,
   the selected rig's RX audio subscription and gain, and activity
   on the tuned frequency.

The current server provisioning model is **one worker per named receiver**,
with one configured slice each. The standalone `rrsdr` engine already
supports up to eight slices on one device, but shared worker management
for multiple named server slices is still pending. Do not create a second
server receiver using the same USB serial as a workaround.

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
