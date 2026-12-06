# RustyRig Server Setup (rrserver)

A practical first-run guide for a Debian/Ubuntu RustyRig server and GTK client. This is intended for a LAN or VPN beta deployment; keep server and client packages at matching revisions. For detailed options see [QUICKSTART.txt](QUICKSTART.txt), [INSTALLING](INSTALLING), [server-audio-routing.md](server-audio-routing.md), and [audio-backend-modules.md](audio-backend-modules.md).

## 1. Install server and audio backends

The easiest source/package workflow is the [rrpk packaging toolkit](https://github.com/PripyatAutomations/rrpk). **On a machine running both rrclient and rrserver, build/install both together** from your `rrpk` checkout:

```sh
./build-debs.sh --all
```

**Important:** Until the single-role packaging behavior is confirmed fixed, avoid `--with-server` or `--with-client` on a machine where you want to keep **both** installed: a partial build/reinstall has previously removed the other role's packages. Use `--all` to preserve both roles. On dedicated machines that run only the server or only the client, use the corresponding single-role build option. Check `./build-debs.sh --help` for options supported by your checkout.

Native host sound devices require the independently installable RustyAxe audio modules. On the **server**:

```sh
sudo apt install librustyaxe-alsa librustyaxe-pulseaudio
dpkg-query -W librustyaxe-alsa librustyaxe-pulseaudio
```

Install either or both depending on which backend you use. A headless server may have ALSA hardware available while its service account has no access to the desktop user's Pulse/PipeWire session. The `rrserver` process must be able to access the relevant sound devices/service. A backend explicitly disabled by an advanced `noload` setting will not enumerate; for ordinary installations, manage devices through the client.

## 2. Bring up rrserver

Install the server packages and use the package's first-run setup prompts to configure station identity and the initial administrator account. For an existing installation, `sudo dpkg-reconfigure rustyrig-server` is available when package-level settings need changing. Normal rig and audio configuration can be managed from the connected GTK client; there is no need to hand-edit `rrserver.cfg` for a basic setup.

```sh
sudo systemctl enable --now rustyrig-server
sudo systemctl status rustyrig-server
```

If you install new audio backend modules or change service-level settings, restart with `sudo systemctl restart rustyrig-server`. For startup problems, inspect `sudo journalctl -u rustyrig-server -f`.

The default native secure endpoint is `wss://SERVER:4420/ws/` (replace `SERVER` with your hostname/address). Use a LAN or VPN for this beta deployment. Keep TX/PTT disabled until radio and audio routes have been verified.

After connecting as an administrator, use the client's server administration/routing controls to add or edit rigs and their backend settings. See [rig-rooms.md](rig-rooms.md) for additional rig and room details.

## 3. First administrator login

A fresh Debian package installation prompts for the initial administrator password; use it to log in from the client. There is no built-in `admin/admin` password.

A manually initialized database may provide a temporary password in `/var/lib/rustyrig/temp-admin-passwd` (mode 0600). Retrieve it as the server account and change it using the client's account-management controls after logging in; securely remove the temporary file afterward. Do not delete the database to reset credentials.

## 4. Connect rrclient using the GUI

Install a matching `rustyrig-client-gtk` build on the workstation and launch `rrclient`.

1. Open the **Servers** picker/editor in the GTK client and add or edit the server entry.
2. Enter the server's secure WebSocket address, for example `wss://SERVER:4420/ws/`, and your administrator credentials. Save the entry in the GUI.
3. Select that server and **Connect**. If TLS trust/certificate verification fails, fix the certificate or verify the expected server identity rather than disabling security.
4. Use the client to join/select the desired radio room, verify that rig state appears, and confirm RX audio is working. Configure the client-side sound output with its own audio device controls if necessary.

You do **not** need to write a `[server:...]` block in `rrclient.cfg` or enter login credentials in a text file. RustyRig radio/audio requires WSS rather than chat-only IRC. See [media-codecs.md](media-codecs.md) for codec options.

## 5. Add the server's physical sound card in SrvRouting

In **rrclient**, open **SrvRouting / Srv Routing** while connected as an administrator with routing permissions. This tab edits the **selected server's** audio graph, not the client's local audio cards.

1. Open **Add → Audio → Sound Device…** (or right-click empty graph space → **Add → Audio → Sound Device…**). **Manage Sound Devices…** shows the server inventory, status, profiles and refresh controls.
2. Pick a **server-discovered** capture/microphone source and/or playback/speaker sink. A single sound-card block can expose both directions; select the needed channel counts. If discovery is still scanning, refresh and check the backend status rather than assuming the defaults are physical hardware.
3. You can also enter an ALSA or Pulse/PipeWire device URL manually (examples below).
4. Add the block. Its **microphone PCM outputs** appear on the right and its **speaker PCM inputs** on the left. Connect these pins to the desired rig/SDR HQ audio path with patchbay cables, including necessary mixers/rate conversion. Devices do **not** attach to rigs automatically.
5. Press **Apply Routing** to commit the graph and **attach/reopen the selected physical audio endpoints live**. You do **not** need to restart `rrserver` to add or rewire a sound card. Audio-device changes are refused while PTT is active, so release TX first. Confirm the connection and listen to RX before configuring any TX microphone/PTT chain. A capture connection alone does not authorize or key TX.

Sound-card blocks are graph-owned: one card can serve multiple rigs with suitable mixers and wiring. Do not accidentally mix RX audio into a TX path. Existing explicit custom fwdsp recipes are a separate path. Dynamic configuration normally persists applied graph revisions in server SQLite; if the server uses a file-managed `audio.routing.file`, review [server-audio-routing.md](server-audio-routing.md) for persistence rules. For advanced file-managed or non-default audio-engine deployments, see [server-audio-routing.md](server-audio-routing.md).

### Optional: inspect sound devices on the **server**

```sh
pactl list short sinks     # Pulse/PipeWire playback outputs
pactl list short sources   # Pulse/PipeWire recording inputs
aplay -l                   # ALSA playback hardware
arecord -l                 # ALSA capture hardware
```

Normally use **Manage Sound Devices…** and its refresh control in the client. These commands are only for debugging and should be run **on the server** in the relevant audio-session environment. The Pulse/PipeWire session of a desktop user may not be accessible to a system `rrserver` service. The SrvRouting inventory similarly reflects the server, not devices on the remote rrclient host.

| Device URL | Meaning |
| --- | --- |
| `pulse://default` | Default Pulse/PipeWire sink or source |
| `pulse://0` | Pulse sink index 0 for playback, source index 0 for capture |
| `pulse://alsa_output.pci-...` | Exact Pulse sink/source **name** |
| `pulse://dev=*Pro*` | Case-insensitive wildcard against Pulse endpoint name **or description** |
| `alsa://default` | Default ALSA PCM |
| `alsa://hw:0,0` | ALSA card 0, device 0 |
| `alsa://plughw:1,0` | ALSA card 1, device 0 with plug conversion |
| `alsa://hw:CARD=USB,DEV=0` | ALSA device selected by card ID |

The `dev=` form supports case-insensitive shell-like `*` and `?` glob patterns **without literal slash delimiters**. In the Sound Device dialog, enter it once in **Device URI (auto)** to detect capture and/or playback using the server inventory; advanced users can instead enter separate capture and playback URIs. Example: `pulse://dev=*Pro*`. It resolves the selected direction (capture sources vs playback sinks) and must match **exactly one** endpoint; zero or multiple matches fail safely. The glob is resolved when the device stream opens. For durable setups prefer stable card/endpoint names: numeric indexes can change after hotplug or reboot. `dev=` is specific to the Pulse backend, not ALSA.

## 6. Troubleshooting

- **No cards in the picker:** check `dpkg-query -W librustyaxe-alsa librustyaxe-pulseaudio`, module `noload` settings, permissions, server startup logs and whether the asynchronous discovery scan completed. `pulse://default` is a fallback, **not** proof that a Pulse device was enumerated.
- **Pulse cards visible in your desktop but not rrserver:** verify `pactl` from the service account/session. For a headless system, consider ALSA or properly configuring a Pulse/PipeWire service accessible to rrserver.
- **Wildcard refuses to open:** check case, pattern and direction; narrow it so exactly one sink or source matches. Try an exact `pulse://NAME` from `pactl list short sinks/sources`.
- **Block added but silence:** verify both PCM cables, graph **Apply Routing**, channel count/sample-rate compatibility, rig RX/subscription, server-side device access, and the **client's own** speaker setup. Merely enumerating hardware never starts recording or transmitting.
- **Changes disappear:** review `core.dynamic-config` and `audio.routing.file` in [server-audio-routing.md](server-audio-routing.md).
- **Connection fails:** inspect server `journalctl`, matching client/server versions, WSS URL, TLS trust and login/permissions. Do not expose the beta server directly to the public Internet.

For bug reports, include package versions, selected backend/device URI, server logs (with secrets redacted), and a screenshot/export of the SrvRouting graph.
