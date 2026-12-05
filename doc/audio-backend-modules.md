# Optional audio host backends

The server can be built **without PulseAudio/PipeWire-Pulse or ALSA
development headers**, while retaining radio/SDR networking, USB discovery,
and its GStreamer/fwdsp audio transport:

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
`RR_AUDIO_HOST_ABI=1` device-enumeration provider when loaded, and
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

**Important remaining boundary:** fwdsp's existing GStreamer physical
capture/playback pipelines still open `pulsesrc`, `alsasrc`,
`pulsesink`, or `alsasink` directly. They have **not** been replaced
with the optional `rr_audio_host_open` PCM providers; DSP, mixing and
transport are unchanged. Runtime GStreamer host plugins remain necessary.
Audio host hotplug is currently reconciled by server udev signals
plus periodic nonblocking inventory requests; native provider push
subscriptions and streaming-device reconnection are still pending.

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

Remaining: connect physical fwdsp capture/playback workers to
`rr_audio_host_open` or an equivalent provider-owned stream, add
provider-side hotplug subscriptions, and automatically recover failed
microphone/speaker streams without modifying the routing graph.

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

The two independent packages and their device-discovery entry points
are implemented in `PripyatAutomations/librustyaxe`. Host PCM stream methods and card profiles exist; replacement of
GStreamer physical endpoints and native hotplug callbacks remains
follow-up work. Enumeration under a live PipeWire-Pulse daemon
and physical ALSA hardware still needs on-machine validation.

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
./build-debs.sh --with-server --headless-audio --audio-backends=pulse
# later; the already-installed Pulse package is retained and upgraded too
./build-debs.sh --with-server --headless-audio --audio-backends=alsa
```

The default `--audio-backends=keep` preserves whichever of these
optional packages are already installed. `both` requests both;
`none` installs no **new** backend packages and never removes existing
ones. A subsequent process start performs fresh discovery, so package
installation or removal does not permanently alter the RustyRig config.
An explicit `[modules]` entry ending in `=noload` still wins.
