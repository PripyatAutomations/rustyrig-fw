> **Historical source repository:** Native RustyRig development has moved to [librustyrig](https://github.com/PripyatAutomations/librustyrig), [rustyrig-rrserver](https://github.com/PripyatAutomations/rustyrig-rrserver), [rustyrig-client](https://github.com/PripyatAutomations/rustyrig-client), [rustyrig-rrbridge](https://github.com/PripyatAutomations/rustyrig-rrbridge), and [rustyrig-modems](https://github.com/PripyatAutomations/rustyrig-modems). The old repository is retained to preserve project history and is no longer part of rrpk's source build list. It will be renamed before the `rustyrig-fw` name is assigned to ESP32/STM32 firmware sources. Do not treat this monorepo as the release source for v1.1.
>
> Desktop CI workflows are retired on this historical branch. Current build and release checks run in the split source repositories and [rrpk](https://github.com/PripyatAutomations/rrpk/actions). The original workflow definitions and tests remain available in Git history.

# RustyRig Remote

**Share radios, audio, and station resources over a network.**

RustyRig is a GPLv2-licensed, open-source, multi-user amateur-radio platform. Operate radios from another computer, listen with friends, or bring multiple stations together. Operators get live radio controls, audio, chat, and access to the resources they are allowed to use.

RustyRig is under active development. The current releases are for testing; features and configuration can change.

**Current protocol:** the wire schema declares `rustyrig.v2` and
negotiates mandatory baseline capabilities, with optional features separately
gated. This is the *wire protocol version*, not a promise about the next
application release number. Version-1 peers cannot connect to version-2
endpoints; mixed-version support and browser parity are still being tested.
See [protocol v2 and compatibility](https://github.com/PripyatAutomations/librrprotocol/blob/main/doc/wire-v2.md).

The GTK and terminal clients are actively developed on Linux. The separate
browser WebUI is not yet validated against the current protocol and should
not be treated as an equivalent supported client. Non-Linux native desktop
builds also remain experimental.

## What you can do

- **Operate together.** Join radio rooms, see who's online, chat, and coordinate transmitter access.
- **Control more than one radio.** Work with supported Hamlib radios and networked rig-control backends.
- **Listen and transmit remotely.** Route receive and transmit audio over the network, with codec selection and per-stream controls.
- **Choose your interface.** Use the Linux GTK desktop or terminal client. The separate browser WebUI is experimental and still needs protocol-v2 parity testing.
- **Connect stations.** Link servers to access authorized remote rooms and station resources.
- **Explore SDR receivers.** Browse and connect to supported remote receivers through the SDR Directory.

Additional tools include remote serial/GPS access, audio recording, administration, and station resource discovery.

## See it in action

| Desktop client | Terminal client |
| --- | --- |
| ![GTK client](doc/screenshot-gtk.png) | ![Terminal client](doc/screenshot-tui.png) |

| Settings | Browser client |
| --- | --- |
| ![GTK settings](doc/screenshot-gtk-cfgtab.png) | ![Browser client](doc/screenshot-webui.png) |

| SDR Browser | SDR Receiver |
| --- | --- |
| ![SDR Browser](doc/screenshot-sdr-directory.png) | ![SDR RX](doc/screenshot-gtk-rxsdr.png) |

| FT8 modem | TUI routing |
| --- | --- |
| ![GTK FT8 modem](doc/screenshot-gtk-ft8modem.png) | ![TUI routing graph](doc/screenshot-tui-routing.png) |

### Macros

![Macros](doc/screenshot-macros.png)

### Resource Explorer

![Resource Explorer](doc/screenshot-explorer.png)

### Routing
![Routing Graph](doc/screenshot-gtk-audiograph.png)

## Get started

RustyRig currently targets Debian-family Linux distributions for building and packaging.

The recommended multi-project build is [rrpk](https://github.com/PripyatAutomations/rrpk),
which clones, builds and installs `librustyaxe`, `librrprotocol`,
`callsign-lookup`, and finally `rustyrig-fw` as independent repositories
in dependency order. **These three projects are not bundled or submodules of
rustyrig-fw.** For a standalone RustyRig build, install their respective
development packages first.


```sh
git clone https://github.com/PripyatAutomations/rustyrig-fw.git
# Install librustyaxe-dev, librrprotocol-dev and librustyirc-dev separately before building.
cd rustyrig-fw
./install-deps.sh
```

The native OpenSSL/wslay build does not fetch Mongoose or generate an EEPROM image.
Run `make PROFILE=radio buildconf` to generate only the application
configuration header; the normal `make PROFILE=radio` does that automatically.
Embedded EEPROM builds can opt in with `make PROFILE=radio USE_EEPROM=true`.
Mongoose is disabled by default and only fetched with an explicit
`USE_MONGOOSE=true` build/update through `tools/update-optional-sources.sh`.

The dependency helper prints the installation command for your selected build profile. Follow the instructions it produces, then continue with the **[quickstart](QUICKSTART.txt)** to build, configure a station, and connect your first client.

**New to RustyRig?** Start with a single server and one radio—or Hamlib's dummy backend—before enabling additional stations or transmit functions.

## Documentation

**Canonical user handbook and reviewed API documentation:** [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc). The new repository contains only source-reviewed chapters and a [verification record](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md). The source-tree guides below are retained for technical context; not every detail has been revalidated. [Historical material](doc/old-v1docs/) stays here.

| Guide | When to read it |
| --- | --- |
| [Quickstart](QUICKSTART.txt) | First installation, login, and connection |
| [Operator guide](doc/operator-guide.md) | Tuning, audio, rooms, SDRs and troubleshooting |
| [First-run server setup wizard](doc/server-setup-quickstart.md) | First-time radio/audio/user configuration through RustyScript |
| [RustyScript language and UI API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md) | Widget handles, packing and script-owned windows |
| [Documentation inventory and handbook sources](doc/HANDBOOK-SOURCES.md) | Canonical chapters, verified references and future documentation migration |
| [Documentation currency audit (December 2026)](doc/DOCUMENTATION-AUDIT-2026-12-08.md) | Source/commit-history drift, corrected guidance, and rustyrig-doc migration priorities |
| [Troubleshooting & diagnostics](TROUBLESHOOTING.md) | Logging, profiling, diagnostic exports and actionable bug reports |
| [Installation and packaging](doc/INSTALLING) | Package and service installation |
| [Radio rooms](doc/rig-rooms.md) | Multiple rigs, room access, and VFO/audio behavior |
| [Client Channel Memories](doc/channel-presets.md) | Receiver-independent presets, server-compatible JSON, GTK manager and RustyScript |
| [Offline map and spot databases](doc/offline-map.md) | Optional dual-scale Natural Earth maps, Maidenhead grids, and decoded spots |
| [Audio codecs](doc/media-codecs.md) | Selecting codecs and setting up audio pipelines |
| [IRC client settings](doc/irc-client.md) | Multiple connections and proxies |
| [Serial devices, server exports and privileges](doc/serial-interfaces.md) | Map physical UART/USB devices, grant per-device access, attach from clients, and understand mesh limitations |
| [Known issues](doc/KNOWN-ISSUES.md) | Open RC problems and requested fixes |
| [Changelog](CHANGELOG) | Recent changes and known transitions |
| [RC release checklist](doc/release-checklist.md) | Build, package, smoke-test and tag a release |
| [Release packaging guide](doc/RELEASING.md) | Debian RC versions, reproducible builds and upgrades |
| [Debian archive readiness](doc/debian-archive-readiness.md) | Sponsor-facing blockers, license inventory and clean-build checks |
| [Debian source/package split](doc/debian-source-split.md) | External library source packages and retained rrserver/rrclient/rrbridge binary split |
| [Server maintenance](doc/server-maintenance.md) | Confirmed database, log, recording and identity resets |
| [Remote SDR architecture](doc/remote-sdr-architecture.md) | Design proposal, **not implemented functionality** |

Configuration examples live in [`config/`](config/). Use `/help` in the client for commands.

## NOTES

This is an early version, especially backend.yaesu -- please don't use it
unattended until you test it thoroughly in your setup.

CAT emulator currently has very limited 991a support and you probably should
select ft891 in your program for now if trying to use it.

Yaesu backend has experimental support for ft991(a) support. If it doesnt
work well, let me know and in the meanwhile try hamlib backend.

## For developers

The main pieces are `rrserver` (server), `rrclient` (GTK/TUI), `rrbridge` (SDR bridges), `librrprotocol` (shared protocol), `librustyaxe` (application support), and `fwdsp` / `libfwdspmgr` (audio). The browser UI is developed in [rustyrig-www](https://github.com/PripyatAutomations/rustyrig-www).

Contributions, hardware compatibility reports, documentation improvements, and reproducible bug reports are welcome. See the [issue tracker](https://github.com/PripyatAutomations/rustyrig-fw/issues).

## License

RustyRig-owned code is licensed under the **GNU General Public License,
version 2 only** (`GPL-2.0-only`); see [doc/LICENSE](doc/LICENSE).
The independently installed `librrprotocol` library is GPLv2. The `librustyaxe` library retains
its MIT license. Other bundled components, dependencies and Windows themes
retain their respective upstream licenses.


For a complete mesh bootstrap or post-compromise credential rotation, see the
[cluster rebuild and breach-recovery runbook](doc/cluster-rebuild-recovery.md).
