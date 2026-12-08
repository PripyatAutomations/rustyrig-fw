# Optional audio host backends

> **Packaging note (December 2026):** These rrpk commands are run from the
> `rrpk` repository root, using its `master` branch. Its low-level Debian
> builder is located at `packaging/build-debs.sh`; the preferred user
> installation frontend remains `./reinstall.sh`. Check the options
> accepted by your checkout and [rrpk's packaging documentation](https://github.com/PripyatAutomations/rrpk/blob/master/packaging/README.md).

Both client and server can be compiled **without directly linking against
PulseAudio/PipeWire-Pulse or ALSA**, while retaining host-device access via
optional RustyAxe backend modules and GStreamer/fwdsp. The server can also
be built without those development headers, retaining radio/SDR networking,
USB discovery, and its GStreamer/fwdsp audio transport:

```sh
make RRSERVER_HOST_AUDIO=no BUILD_RRCLIENT=false
```

For Debian, request a **server-only** package build:

```sh
DEB_BUILD_PROFILES='pkg.rustyrig.server-only pkg.rustyrig.headless-audio' \
  dpkg-buildpackage -b -us -uc
```

Both ordinary and headless rrserver builds now omit libpulse and ALSA
**from direct compiler/linker flags**. Audio device and card inventories
are supplied by optional RustyAxe modules; without either module the
catalog is simply empty. This does not disable GStreamer/fwdsp or their
independently installed runtime plugins. The old RRSERVER_HOST_AUDIO
switch remains accepted for compatibility.

## Shared module discovery

`librustyaxe` already supports loadable modules with
`rr_module_init`, `rr_module_shutdown` and `rr_module_can_unload`.
Both rrclient and rrserver now probe these optional module names at
startup, without failing if they are not installed:

- `librustyaxe-pulse` (PulseAudio and PipeWire-Pulse protocol; Debian package `librustyaxe-pulseaudio`)
- `librustyaxe-alsa` (ALSA native device enumeration/access)

They first search `path.audio-modules`, defaulting to
`/usr/lib/rustyrig/modules/audio`, then the application's configured
`path.modules` directory. Both are optional: a missing module is
normal. To disable an installed backend explicitly:

```ini
[modules]
librustyaxe-pulse=noload
librustyaxe-alsa=noload
```

The runtime modules (`librustyaxe-pulse.so` and `librustyaxe-alsa.so`) are now packaged separately by the `librustyaxe` source as
`librustyaxe-pulseaudio` and `librustyaxe-alsa`. Each registers an
`RR_AUDIO_HOST_ABI=4` device-enumeration provider when loaded, and
unregisters before it is unloaded. The server's **headless-audio**
profile consumes that provider interface for the admin audio-device
catalog. The core `librustyaxe1` library never links against libpulse
or libasound.

The optional modules implement device enumeration, bounded S16LE PCM
open/transfer/close, and Pulse card-profile selection and virtual-device
management. All inventories are **owned by RustyAxe** through
`rr_audio_host_inventory_request/poll/foreach` and the cached profile
enumerator. Refresh is asynchronous; client and server only display
snapshots or schedule refreshes, without calling device SDKs from a
UI/control callback.

**Native physical audio now bypasses fwdsp:** RustyAxe 0.2.5 adds
`rr_audio_host_endpoint_new/submit/drain/close`, each using a bounded
PCM queue and a dedicated host-device worker. A native capture source
is drained on the client/server core context; playback mixer callbacks
only enqueue interleaved S16LE. The device worker retries unavailable
or unplugged devices without breaking saved Patchbay cables.

The client supports independently selected primary and secondary
microphones/speakers (selected but unwired secondaries stay closed).
The server supports direct physical input and output on rig graphs,
shared stereo capture cards serving separate rig lanes, and independent
graph-owned speaker blocks. Virtual rig monitors/sinks also use native
Pulse streams. Generated physical endpoints no longer need GStreamer
device plugins; explicit custom GStreamer pipelines, synthetic signals,
modems and codecs continue using fwdsp.

Remaining validation: on-machine ALSA/PipeWire PCM, capture/playback
hotplug under load, backend module unloading, and failover diagnostics.
Provider-push hotplug subscriptions are not yet implemented; the server
uses udev plus cached inventory scans.

## Next implementation boundary

Keep the common interface in `librustyaxe` free of libpulse and ALSA
headers. Define a versioned audio-host provider ABI with enumerating
cards, sources and sinks; selecting/setting card profiles; opening
bounded capture and playback streams with explicit PCM format/rate;
and subscribing to hotplug updates. Each module registers one provider
in `rr_module_init` and must refuse unload while it owns live streams.

Completed: `rrserver/hardware.watch.c`, server admin audio inventory,
and the GTK Audio Device Setup now consume cached RustyAxe enumeration,
including card profiles. `rr_audio_pulse_restore_profiles` and
`vrig.audio.c` already use the shared provider interface.

Completed: ordinary native host-device capture/playback now flows
through provider-owned bounded workers, with reconnect attempts and
stable Patchbay node identities. Remaining: native provider-push
hotplug notifications, detailed health/UI diagnostics, and hardware
loopback validation; custom GStreamer pipelines still require fwdsp.

**Do not mix PCM routing with backend selection.** The existing audio
engine and graph own fanout, mixers, resampling and routes. The backend
plugins own host devices and PCM I/O only. Fwdsp/GStreamer remains an
independent codec/transport path.

Target Debian packages:

- `librustyaxe-pulseaudio`: installs `librustyaxe-pulse.so` and depends on
  libpulse runtime; no libpulse-dev dependency for consumers
- `librustyaxe-alsa`: installs `librustyaxe-alsa.so` and depends on
  libasound runtime; no libasound2-dev dependency for consumers
- `librustyaxe-dev`: owns the versioned provider ABI, *not* private
  Pulse/ALSA headers

The two independent packages, device discovery and native PCM
endpoint workers are implemented in `PripyatAutomations/librustyaxe`.
A client can check multiple devices in Audio Device Setup; each checked
device remains independently routable and is opened when a PCM route
demands it. In Srv Routing, **Add → Audio → Sound Device…** creates a
single graph-owned physical sound-card block with optional mic outputs,
speaker inputs, or both. It uses the server's RustyAxe inventory and
never assigns sound hardware to a rig. Legacy rig-owned generated device
settings are converted to card-owned blocks on eligible graphs without card blocks;
custom fwdsp recordings/playback, effects, codecs and explicitly configured
pipelines are not removed. Live PipeWire-Pulse and ALSA hardware validation
is still required.

## Install one now, add another later

The binary packages deliberately do **not** depend on each other and
are not automatically recommended by `librustyaxe1`. For example:

```sh
sudo apt install librustyaxe-pulseaudio
# ... later, without reinstalling RustyRig:
sudo apt install librustyaxe-alsa
sudo systemctl restart rustyrig-server  # if using this service
```

With the `rrpk` build/install workflow:

```sh
./packaging/build-debs.sh --with-server --headless-audio --audio-backends=pulse
# later; the already-installed Pulse package is retained and upgraded too
./packaging/build-debs.sh --with-server --headless-audio --audio-backends=alsa
```

For normal client/all or non-headless server builds, the default is now
`--audio-backends=both` so fresh installs receive working host audio.
For `--with-server --headless-audio`, the default remains `keep`.
Explicit `--audio-backends=keep` preserves whichever of these
optional packages are already installed. `both` requests both;
`none` installs no **new** backend packages and never removes existing
ones. A subsequent process start performs fresh discovery, so package
installation or removal does not permanently alter the RustyRig config.
An explicit `[modules]` entry ending in `=noload` still wins.

## macOS

macOS uses fwdsp/GStreamer `osxaudiosrc` and `osxaudiosink` as its initial
CoreAudio capture/playback backend. The shared pipeline recipe can generate
CoreAudio launch strings using the default output or a numeric device ID.
Linux Pulse/ALSA modules are not required for this path. Sound devices must
be added and connected by hand in the patchbay; no new device implicitly
joins a TX path or grants PTT. This is an unverified experimental macOS path,
not a claim of working hardware support.
