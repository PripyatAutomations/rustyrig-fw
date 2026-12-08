> **Documentation status (2026-12-08):** Retained upstream working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# First QSO: native rrserver audio engine preflight

The server's PCM graph and the radio's PTT are separate safety domains.
**Never use a remote SDR receive test to infer that the RF transmitter is safe to key.**

## 1. Build and check the server

Use current `main` builds of both `librustyaxe` and `rustyrig-fw`.
The server requires the installed ALSA or Pulse host-audio module matching
the shared RustyAxe ABI. A headless Devuan server should normally choose
ALSA unless an actual user-session Pulse/PipeWire server is available.
Check that `audio.routing.use-engine=true` is set on rrserver.

In SrvRouting, confirm the selected sound-card blocks have real edges:
- **Rig RX**: physical capture L/R -> rig RX input -> transport RX encoder
  -> server listening room -> client playback. A configured but unwired
  capture card is intentionally inactive.
- **Remote talker TX**: authenticated client microphone -> room's
  talker decoder -> rig TX PCM -> physical playback card -> radio audio
  input. Audio alone does **not** key PTT.
- **PTT**: the separate rig control/PTT graph must be present and the
  backend must not be halted. Never bypass the authorized talker/interlock.

## 2. Verify the actual audio device, not just a configured block

After `Refresh routing`, the rig backend properties show physical
capture and playback as `ready`, `opening`, or `unwired`.
`opening` means an asynchronous worker exists but the sound device
is not yet open.

Check the rrserver log for:
- `Native alsa capture device '...' opened ...` (or `pulse`).
- `Native alsa playback device '...' opened ...`.
- `SrvRouting capture ... first ... PCM frames from physical card`.
- `Rig rig0: accepted authenticated talker PCM (... playback=wired ...)`.
- `TX started ptt_session=...` followed by `TX closed ...`.

Use the read-only helper on a retained server log or a piped excerpt:

```sh
rr-audio-preflight /path/to/rrserver.log
# Or from a source checkout:
perl tools/rr-audio-preflight /path/to/rrserver.log
```

If the device remains `opening`, use the `audio.device` warnings:
backend registration, wrong ALSA card, ALSA permissions/busy device,
or Pulse not available in the rrserver process session are distinct
failure modes. Cached inventory is **not** proof of open/ready hardware.

## 3. Receive-only smoke check

First connect a known-working KiwiSDR or OpenWebRX SDR and verify
continuous client audio, tune, and reconnect. For NovaSDR, FM-DX,
Web-888, PhantomSDR, and UberSDR, verify each compatible endpoint
individually: catalog recognition does not guarantee a station grants
third-party clients. None of this requires RF transmission.

## 4. Authorized transmit smoke check

Use a suitable dummy load, attenuation/monitoring and legal operating
conditions for the radio before trying on-air RF. With a listener on
the connected client, verify that its microphone produces talker PCM
at rrserver and that the physical playback endpoint is `ready`.
Then exercise an authorized short PTT cycle. Confirm:
- PTT interlock/authorization passes, backend key-down occurs, and
  key-up works independently of the PCM worker.
- `pcm.hub` logs an authorized talker frame with playback wired.
- Radio receives the intended microphone audio with acceptable levels,
  without feedback or clipping.
- The PTT session closes; the hardware is no longer transmitting.

Only after this local check should the operator attempt the first QSO.
A remote build or CI cannot confirm an actual RF transmission.

## 5. If Apply Routing fails

A new audio graph is staged and the physical workers are reloaded
before SQLite commits its revision. Synchronous activation failure
restores the preceding live graph and keeps the saved snapshot.
On asynchronous device loss, graph connections persist and the native
device worker logs failed opens/disconnects and retries automatically.
Review `routing`, `pcm.hub`, `ptt`, and `audio.device` entries.

If uncertain, share logs beginning with server startup, through a
routing refresh and one **receive-only** check. Redact credentials,
tokens and identifying information before sharing externally.
