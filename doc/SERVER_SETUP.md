# RustyRig Server Setup (rrserver)

A practical first-run guide for a Debian/Ubuntu RustyRig server and GTK client. This is intended for a LAN or VPN beta deployment; keep server and client packages at matching revisions. For detailed options see [QUICKSTART.txt](QUICKSTART.txt), [INSTALLING](INSTALLING), [server-audio-routing.md](server-audio-routing.md), and [audio-backend-modules.md](audio-backend-modules.md).

## 1. Install server and audio backends

The easiest source/package workflow is the [rrpk packaging toolkit](https://github.com/PripyatAutomations/rrpk). From an existing `rrpk` checkout, rebuild and install server packages using your normal `build-debs.sh --with-server` workflow. On the client machine, install matching `rustyrig-client-gtk` packages (the `--with-client` rrpk build profile). Check `./build-debs.sh --help` for options on your checkout.

Native host sound devices require the independently installable RustyAxe audio modules. On the **server**:

```sh
sudo apt install librustyaxe-alsa librustyaxe-pulseaudio
dpkg-query -W librustyaxe-alsa librustyaxe-pulseaudio
```

Install either or both depending on which backend you use. A headless server may have ALSA hardware available while its service account has no access to the desktop user's Pulse/PipeWire session. The `rrserver` process must be able to access the relevant sound devices/service. To explicitly disable a module, the `[modules]` section of the configuration supports `librustyaxe-alsa=noload` or `librustyaxe-pulse=noload`; remove these entries if you want enumeration.

## 2. Configure and start rrserver

The packaged server uses `/etc/rustyrig/rrserver.cfg`. Configure the station/site identity, rig model and serial device as appropriate for your hardware. The package's setup prompts and `sudo dpkg-reconfigure rustyrig-server` can help update installation settings. Edit existing config sections instead of duplicating them.

A minimal **example** for a Hamlib dummy rig, not a real transmitter:

```ini
[general]
station.name=beta
rig.instances=rig0
rig.default=rig0
audio.test-mode=false

[rig:rig0]
backend=hamlib
vfos=A B
room=#beta-rig0
hamlib.model=2
hamlib.device=127.0.0.1:4532
```

For that example only, run `rigctld -o -m 1` separately. Replace the model and device for a real rig (`rigctld -l` lists models). Do not enable PTT until receive audio, permissions and cabling have been checked. See [rig-rooms.md](rig-rooms.md) for multiple rigs.

```sh
sudo systemctl enable --now rustyrig-server
sudo systemctl restart rustyrig-server   # after changing config/modules
sudo systemctl status rustyrig-server
sudo journalctl -u rustyrig-server -f
```

Check that the server is listening and look for TLS, backend-loading, device-inventory and audio-routing errors. The default native secure WebSocket endpoint is `wss://SERVER:4420/ws/`; use a resolvable hostname/address and valid TLS settings. Keep this beta endpoint behind your LAN/VPN.

## 3. Set the first administrator password

A fresh Debian package installation prompts for an administrator password. Use that login; there is **no** built-in `admin/admin`. A manually initialized database may instead write an initial random password to `/var/lib/rustyrig/temp-admin-passwd` (mode 0600); read it as the server's account, then change it after login:

```text
/user pass admin <new-password>
```

Remove the temporary-password file once the password has been changed. Do not delete the database to reset credentials. Use `/user list` and `/help user` for account management.

## 4. Connect rrclient

Install the matching native GTK client on the workstation, then configure its server entry in `/etc/rustyrig/rrclient.cfg` or the user's client configuration:

```ini
[server:localhost]
server.enabled=true
server.url=wss://SERVER:4420/ws/
server.user=admin
server.pass=<your-admin-password>
```

Replace `SERVER` with the actual host (or `localhost` when appropriate). Protect configuration files containing passwords. Start `rrclient`, choose the server profile and connect. Resolve TLS certificate/trust errors rather than bypassing verification. Native IRC is chat-only; use **WSS** for radio/audio.

For the example station above, join `#beta-rig0` (e.g. `/join #beta-rig0`) to receive its rig/audio stream. An initial receive codec choice is `/rxcodec opus`. Check that you see rig state and that the client RX output/mixer is configured. See [media-codecs.md](media-codecs.md).

## 5. Add the server's physical sound card in SrvRouting

In **rrclient**, open **SrvRouting / Srv Routing** while connected as an administrator with routing permissions. This tab edits the **selected server's** audio graph, not the client's local audio cards.

1. Open **Add → Audio → Sound Device…** (or right-click empty graph space → **Add → Audio → Sound Device…**). **Manage Sound Devices…** shows the server inventory, status, profiles and refresh controls.
2. Pick a **server-discovered** capture/microphone source and/or playback/speaker sink. A single sound-card block can expose both directions; select the needed channel counts. If discovery is still scanning, refresh and check the backend status rather than assuming the defaults are physical hardware.
3. You can also enter an ALSA or Pulse/PipeWire device URL manually (examples below).
4. Add the block. Its **microphone PCM outputs** appear on the right and its **speaker PCM inputs** on the left. Connect these pins to the desired rig/SDR HQ audio path with patchbay cables, including necessary mixers/rate conversion. Devices do **not** attach to rigs automatically.
5. Press **Apply Routing** to commit the graph. Confirm the connection and listen to RX before configuring any TX microphone/PTT chain. A capture connection alone does not authorize or key TX.

Sound-card blocks are graph-owned: one card can serve multiple rigs with suitable mixers and wiring. Do not accidentally mix RX audio into a TX path. Existing explicit custom fwdsp recipes are a separate path. Dynamic configuration normally persists applied graph revisions in server SQLite; if the server uses a file-managed `audio.routing.file`, review [server-audio-routing.md](server-audio-routing.md) for persistence rules. Generated physical routing requires `audio.routing.use-engine=true`.

### Find devices on the **server**

```sh
pactl list short sinks     # Pulse/PipeWire playback outputs
pactl list short sources   # Pulse/PipeWire recording inputs
aplay -l                   # ALSA playback hardware
arecord -l                 # ALSA capture hardware
```

These commands should be run **on the server** in the same relevant audio-session environment. The Pulse/PipeWire session of a desktop user may not be accessible to a system `rrserver` service. The SrvRouting inventory similarly reflects the server, not devices on the remote rrclient host.

| Device URL | Meaning |
| --- | --- |
| `pulse://default` | Default Pulse/PipeWire sink or source |
| `pulse://0` | Pulse sink index 0 for playback, source index 0 for capture |
| `pulse://alsa_output.pci-...` | Exact Pulse sink/source **name** |
| `pulse://dev=*Pro*` | Case-sensitive wildcard against Pulse endpoint name **or description** |
| `alsa://default` | Default ALSA PCM |
| `alsa://hw:0,0` | ALSA card 0, device 0 |
| `alsa://plughw:1,0` | ALSA card 1, device 0 with plug conversion |
| `alsa://hw:CARD=USB,DEV=0` | ALSA device selected by card ID |

The `dev=` form supports shell-like `*` and `?` glob patterns **without literal slash delimiters**. Example: `pulse://dev=*Pro*`. It resolves the selected direction (capture sources vs playback sinks) and must match **exactly one** endpoint; zero or multiple matches fail safely. The glob is resolved when the device stream opens. For durable setups prefer stable card/endpoint names: numeric indexes can change after hotplug or reboot. `dev=` is specific to the Pulse backend, not ALSA.

## 6. Troubleshooting

- **No cards in the picker:** check `dpkg-query -W librustyaxe-alsa librustyaxe-pulseaudio`, module `noload` settings, permissions, server startup logs and whether the asynchronous discovery scan completed. `pulse://default` is a fallback, **not** proof that a Pulse device was enumerated.
- **Pulse cards visible in your desktop but not rrserver:** verify `pactl` from the service account/session. For a headless system, consider ALSA or properly configuring a Pulse/PipeWire service accessible to rrserver.
- **Wildcard refuses to open:** check case, pattern and direction; narrow it so exactly one sink or source matches. Try an exact `pulse://NAME` from `pactl list short sinks/sources`.
- **Block added but silence:** verify both PCM cables, graph **Apply Routing**, channel count/sample-rate compatibility, rig RX/subscription, server-side device access, and the **client's own** speaker setup. Merely enumerating hardware never starts recording or transmitting.
- **Changes disappear:** review `core.dynamic-config` and `audio.routing.file` in [server-audio-routing.md](server-audio-routing.md).
- **Connection fails:** inspect server `journalctl`, matching client/server versions, WSS URL, TLS trust and login/permissions. Do not expose the beta server directly to the public Internet.

For bug reports, include package versions, selected backend/device URI, server logs (with secrets redacted), and a screenshot/export of the SrvRouting graph.
