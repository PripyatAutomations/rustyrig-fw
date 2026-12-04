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

This transitional build mode removes libpulse and ALSA **from rrserver's
direct compiler/linker flags**. It leaves the existing host audio-device
enumeration UI empty and makes Pulse card-profile restoration a no-op.
It does not disable GStreamer/fwdsp itself, and does not guarantee that
runtime GStreamer plugins or unrelated optional programs have no Pulse
dependencies.

## Shared module discovery

`librustyaxe` already supports loadable modules with
`rr_module_init`, `rr_module_shutdown` and `rr_module_can_unload`.
Both rrclient and rrserver now probe these optional module names at
startup, without failing if they are not installed:

- `librustyaxe-pulse` (PulseAudio and PipeWire-Pulse protocol)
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

These names are **discovery points only**, not functional PCM backends
yet. Installing a random library with one of these filenames does not
make it a usable audio driver. The current code still uses direct
Pulse/ALSA integrations when `RRSERVER_HOST_AUDIO=yes`.

## Next implementation boundary

Keep the common interface in `librustyaxe` free of libpulse and ALSA
headers. Define a versioned audio-host provider ABI with enumerating
cards, sources and sinks; selecting/setting card profiles; opening
bounded capture and playback streams with explicit PCM format/rate;
and subscribing to hotplug updates. Each module registers one provider
in `rr_module_init` and must refuse unload while it owns live streams.

Move `rrserver/hardware.watch.c`'s ALSA/Pulse inventory and the Pulse
admin-card enumeration out of rrserver into providers. Replace the direct
`rr_audio_pulse_restore_profiles` call with a provider method. Then
replace the client-side `vrig.audio.c` Pulse callbacks and GTK file
editor's Pulse device handling with that same host-independent API.

**Do not mix PCM routing with backend selection.** The existing audio
engine and graph own fanout, mixers, resampling and routes. The backend
plugins own host devices and PCM I/O only. Fwdsp/GStreamer remains an
independent codec/transport path.

Target Debian packages:

- `librustyaxe-pulse`: installs `librustyaxe-pulse.so` and depends on
  libpulse runtime; no libpulse-dev dependency for consumers
- `librustyaxe-alsa`: installs `librustyaxe-alsa.so` and depends on
  libasound runtime; no libasound2-dev dependency for consumers
- `librustyaxe-dev`: owns the versioned provider ABI, *not* private
  Pulse/ALSA headers

These packages still need to be implemented. Their interfaces must be
tested under a real PipeWire-Pulse daemon and under ALSA-only operation;
the basic headless-server compile test does not exercise them.
