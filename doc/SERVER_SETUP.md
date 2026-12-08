> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# RustyRig Server Setup (rrserver)

A practical first-run guide for a Debian/Ubuntu RustyRig server and GTK client. This is intended for a LAN or VPN beta deployment; keep server and client packages at matching revisions. For detailed options see [the current quickstart](../QUICKSTART.txt), [installation](INSTALLING), [server audio routing](server-audio-routing.md), and [audio backend modules](audio-backend-modules.md). For the script-driven first-run configuration workflow, see [Server Configuration Wizard quickstart](server-setup-quickstart.md).

## 1. Install server and audio backends

The easiest source/package workflow is the [rrpk packaging toolkit](https://github.com/PripyatAutomations/rrpk). **On a machine running both rrclient and rrserver, build/install both together** from your `rrpk` checkout:

```sh
./reinstall.sh --all
```

**Important:** Use the `rrpk` repository's maintained **`master`** branch. Its root `reinstall.sh` frontend handles installation, while the lower-level Debian builder lives in `packaging/build-debs.sh`. The `--all` scope includes client, server and shared libraries; on a single-role machine use `./reinstall.sh --with-server` or `--with-client`. The historic warning about selected scopes removing the other role is retained only as a troubleshooting concern; verify current behavior rather than assuming the old bug persists. See [rrpk package scopes](https://github.com/PripyatAutomations/rrpk/blob/master/doc/PACKAGE-SCOPES.md).

Native host sound devices require the independently installable RustyAxe audio modules. On the **server**:

```sh
sudo apt install librustyaxe-alsa librustyaxe-pulseaudio
dpkg-query -W librustyaxe-alsa librustyaxe-pulseaudio
```

Install either or both depending on which backend you use. A headless server may have ALSA hardware available while its service account has no access to the desktop user's Pulse/PipeWire session. The `rrserver` process must be able to access the relevant sound devices/service. A backend explicitly disabled by an advanced `noload` setting will not enumerate; for ordinary installations, manage devices through the client.

## 2. Choose how rrserver runs (Devuan, SysVinit or systemd)

When installing or running `sudo dpkg-reconfigure rustyrig-server`, the installer asks **How should rrserver run?** Choose what you want; you do **not** need to know your init system:

- **Dedicated system service** (default): best for unattended/headless nodes. Uses the restricted `rustyrig` account and starts at boot.
- **Logged-in desktop user's audio session**: best for a localhost station using a sound device in PipeWire/PulseAudio. Enter the normal Linux login username. The server then runs **inside that user's desktop session**, with the right D-Bus and audio-session variables. On **Devuan/SysVinit** this uses XDG desktop autostart. On **systemd** systems it uses a user service.

The installer stops and disables the competing boot service before enabling desktop mode. Only one server process should own port 4420 and the server database. It preserves the server's existing SQLite state and private TLS/node identity rather than regenerating them. Return to the other mode using `sudo dpkg-reconfigure rustyrig-server` and selecting it.

**Devuan / SysVinit:**

- In desktop mode, log out and log back in to start the server with the correct audio session. Check `~/.local/state/rustyrig/rrserver-session.log` for messages. The autostart file is `~/.config/autostart/rrserver-session.desktop`.
- In dedicated mode, check `sudo service rrserver status` and use `sudo service rrserver restart` as needed.

**systemd distributions:** In desktop mode use `systemctl --user status rrserver-session.service` and `journalctl --user -u rrserver-session.service`. In dedicated mode use `sudo systemctl status rustyrig-server`.

The desktop user's private Pulse/PipeWire session must be active, and they must have access to CAT/USB/audio hardware. The installer offers explicit dialout/audio/video/plugdev group selections. Log out and back in after group membership changes.

The default secure endpoint is `wss://SERVER:4420/ws/` (replace `SERVER` with the hostname/address). Keep TX/PTT disabled until the radio and routing are confirmed working. Rig and audio configuration is managed using the connected GTK client.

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

Normally use **Manage Sound Devices…** and its refresh control in the client. These commands are only for debugging and should be run **on the server** in the relevant audio-session environment. If using desktop service mode, run these commands as the selected desktop user. The dedicated system service normally cannot use a desktop user's Pulse/PipeWire session. The SrvRouting inventory similarly reflects the server, not devices on the remote rrclient host.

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
- **Pulse cards visible in your desktop but not rrserver:** select the desktop session service during installation or with `dpkg-reconfigure rustyrig-server`, and verify `pactl` and `systemctl --user status rrserver-session.service` as that user. Headless servers may prefer ALSA.
- **Wildcard refuses to open:** check case, pattern and direction; narrow it so exactly one sink or source matches. Try an exact `pulse://NAME` from `pactl list short sinks/sources`.
- **Block added but silence:** verify both PCM cables, graph **Apply Routing**, channel count/sample-rate compatibility, rig RX/subscription, server-side device access, and the **client's own** speaker setup. Merely enumerating hardware never starts recording or transmitting.
- **Changes disappear:** review `core.dynamic-config` and `audio.routing.file` in [server-audio-routing.md](server-audio-routing.md).
- **Connection fails:** inspect server `journalctl`, matching client/server versions, WSS URL, TLS trust and login/permissions. Do not expose the beta server directly to the public Internet.

For bug reports, include package versions, selected backend/device URI, server logs (with secrets redacted), and a screenshot/export of the SrvRouting graph.
