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
