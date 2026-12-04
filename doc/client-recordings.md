# Client stereo recordings

The GTK client has a **Recordings** toolbar tool. Its floating panel uses the
shared GTK tree-row striping and lists local Ogg and FLAC files and folders
under `~/.local/share/rustyrig/recordings`.

Click **RECORD** to capture the output of the client's stereo RX mixer. The
format chooser supports Ogg/Vorbis (default), FLAC and Both. The Both option
writes two copies of the same PCM in parallel with a shared
`RECORDING_ID` Vorbis/FLAC tag. The output is 16 kHz two-channel audio, as
presented to the client playback DSP before the final speaker sink.

Click **STOP** to close the encoder input. When encoding has finished, a
name prompt appears; Cancel leaves the automatically generated name. Example filenames now use a readable frequency and timestamps, without forcing
unknown CAT modes into the name:

`2026-11-12_15-38-00 - 10.004 MHz - Local_monitor - RX - end-15-38-07.ogg`

`2026-11-12_15-38-00 - 14.37 MHz USB - dsmiia00.rig0.A - RX - end-15-38-07.flac`

The start date is included only once; the ending clock time follows `end-`.
The full, unrounded frequency, CAT mode, rig and receiver identities remain
available in the codec metadata. New filenames are generated for new recordings;
existing files are not renamed automatically.

Recordings include available title, user, timestamp, frequency, mode, site,
rig and VFO tags. The core-thread snapshot supplies the logged-in username, connected server,
room/rig/VFO, grid and all currently routed RX stream identifiers; GTK does not
read live connection structures. When a Maidenhead grid is available, latitude/longitude tags contain its
**approximate center**, explicitly marked with LOCATION_SOURCE; these are not
claimed to be actual GPS measurements. Filenames use readable start/end
local timestamps, without UUIDs. The unique recording ID remains in the
Ogg/FLAC metadata, linking formats from the same recording. If a filename
already exists, a numeric suffix such as `(2)` is added before recording.

The recording manager presents a hierarchical, expandable folder/file tree (up to
24 directory levels and 3000 entries for responsiveness). A `..` parent entry
appears while browsing a subfolder, but never at the Recordings root.
Drag a recording onto a folder to move it, including its Ogg/FLAC companion
when present; invalid moves outside the recordings root and collisions
are rejected. Symlinked folders are not traversed. The Rename / Move dialog
remains available for renaming or choosing a destination explicitly.

The list can play files through the existing RX PCM engine by decoding into
two separately routed L/R input streams. The Play and Stop Playback buttons
control this source. At natural EOF the worker now marks its L/R streams as
finite, allowing the final sub-80 ms PCM block to bypass the normal
startup prebuffer; the playback-finished event occurs only after the mixer
queues drain. An explicit Stop still terminates immediately. Rename/Move offers a new name and a dropdown listing
the Recordings root and all existing nested subdirectories. Moves are
restricted to the managed recording tree.
Paired Ogg/FLAC formats move together. Download copies to a selected
destination, New Folder makes subdirectories, and Delete
confirms before removing an item. Directories must be empty to delete.

## Dependencies and design notes

Recording, playback, and waveform analysis use native `libFLAC`,
`libvorbis`, `libvorbisfile` and `libogg` APIs. FFmpeg is not needed for
client recordings. Development headers are required at build time; normal
client packages link the corresponding runtime libraries.

Encoding and decoding run in-process on isolated worker threads. The audio
callback uses a bounded, four-second ring buffer and a nonblocking mutex
attempt, preventing slow disks or codec processing from blocking the PCM hub. A
failed/full queue can drop samples; diagnostics and more detailed recording
status still need integration.

This is a new **client** recording facility, separate from server PTT and RX
FLAC recording documented in `doc/recordings.md`.

## Waveform playback (GTK)

Double-click an Ogg/FLAC file or select **Play** in the recordings manager to
open an independently movable **Recording Playback** floating panel. The
waveform is rendered as separate left and right peak-envelope tracks. Analysis
is performed asynchronously through native decoders and normalized to 16 kHz,
then accumulated into 800 Hz peak-envelope groups and bounded to 4096 peak
columns. It never decodes on the GTK thread or holds the entire file in memory.

**Click anywhere in the waveform** to start playing from that position; the
vertical playhead follows playback progress. Controls include Play, Pause, Stop,
Reverse and Delete. Reverse plays audio backwards using short four-second
decode windows rather than buffering the entire recording. Selecting Reverse
before Play starts from the end. A file deletion requires confirmation and
updates the recording browser. Only files in the local managed recordings
directory can be opened/deleted via the player.

Playback requests are serialized into the core event domain and feed two
individually routed L/R PCM hub streams. GTK owns drawing and panels; PCM
and recording codec workers never call GTK. Hovering, focusing, or opening a waterfall
source/VFO selector makes it fully opaque. While idle, these drop to
36% opacity so they don't obscure the displayed spectrum.

## Audio Graph — permanent recording playback source

The client Audio Graph always contains a **Recording Playback** stereo
source (`recording.playback`), even while no file is playing. Its two
underlying PCM hub streams are retained and routed independently to the left
and right speakers. Drag/click its L/R wires to select the playback
destinations; those routes are remembered in the client settings database.
Play, stop and natural end-of-file do not remove the node or erase its
routing. Changing the destination during playback preserves buffered PCM.

Each graph input port (including Recording Playback) has a small gain fader
immediately beside its connection, with a **0 dB (unity) default**, range
-60 to +12 dB, and independent left/right settings. Adjustments execute in
the core-owned PCM mixer and persist per source/port, independent of the
global RX volume. The per-source input trim does not alter the original
decoded PCM fed to the standalone RX waterfall or local modem decoders.
The routed stereo mix/monitor recording captures the *pre-input-trim,
pre-master-gain* signal. Changes to any listening gain slider never
change the recorded samples.


## Decode SSTV, WEFAX, RTTY, FeldHell, MFSK16 and NAVTEX from recorded WAV files

The Recordings browser and waveform player accept PCM16 mono/stereo WAV
(including 11.025, 16, 44.1 and 48 kHz), in addition to OGG and FLAC.
The client decoder converts playback to 16 kHz stereo. The **Recording
Playback** source feeds local modems from its original decoded PCM, not its
speaker mixer, listening gain or selected output route:

- `recording.playback`: half-sum of left and right channels (mono decoder input)
- `recording.playback.L`: original decoded left channel
- `recording.playback.R`: original decoded right channel

The selectable modem sources exist even when the player is stopped, so
first add an SSTV or WEFAX modem in Routing and select the source above,
then start the recording. Set the source to `recording.playback.L` or `.R`
if the two recording channels are out of phase or one is silent. **Muting
the playback speakers must not mute the decoder.**

### Installed, reproducible decoder fixtures

Install optional `rustyrig-testdata` to get seventeen locally generated PCM16 WAV
recordings under `/usr/share/rustyrig/testdata/recordings/`:

- `sstv-martin-m1-bars.wav`: SSTV Martin M1 VIS 44, full 320x256
  G/B/R color bars (~115 seconds, 16 kHz mono).
- `wefax-ioc576-120lpm-bars.wav`: WEFAX IOC 576 / 120 LPM,
  64 grayscale/diagonal scanlines (32 seconds, 16 kHz mono).
- `multimon-dtmf-123hash.wav`: DTMF digits 1, 2, 3 and # with guard silence
  (16 kHz mono); select the `multimon / DTMF` decoder block.
- `rtty-45-baudot-cq.wav`: RTTY 45.45 baud / 170 Hz ITA2 CQ and test
  exchange with FIGS/LTRS shifts (16 kHz mono). Select `RTTY / 45`
  with 2125 Hz mark and route `recording.playback` to `modemN.rx`.
- `rtty-45-baudot-cq-detuned+55hz.wav`: the same synthetic RTTY
  message with its AFSK tones 55 Hz above nominal. Select **RTTY / 45A**
  (acquire), leave the configured mark at 2125 Hz, and compare decoding
  against the fixed **RTTY / 45** preset. This exercises initial frequency
  acquisition, not continuous AFC.

- `feldhell-cq-test.wav`: FeldHell 122.5-baud OOK at 980 Hz, containing
  an original bitmap-font CQ TEST facsimile message. Select **hell**
  with 980 Hz center and route `recording.playback` to `modemN.rx`;
  the text appears as raster columns in the GTK decoder tab, **not OCR**.

- `mfsk16-cq-test-599.wav`: interoperable MFSK16 CQ TEST 599 text
  encoded with Gray-mapped 16 tones, NASA K7 FEC, depth-10 interleaving,
  and standard MFSK Varicode. Select **MFSK16 / Normal RX**,
  1500 Hz center, and route `recording.playback` to the modem input.
  The initial receiver expects symbol alignment and accurate tuning.

- `mfsk32-cq-test-599.wav`: 31.25-baud 16-tone MFSK32 using the
  same K7 convolutional FEC and MFSK Varicode with doubled tone spacing.
  Select **MFSK32 / Normal RX** with 1500 Hz center.

- `mfsk64-cq-test-599.wav`: 62.5-baud 16-tone MFSK64
  with FEC/Varicode and quadrupled tone spacing. Select
  **MFSK64 / Normal RX**, 1500 Hz center.

- `dominoex16-cq-test.wav`: real 18-tone DominoEX16 IFK+ differential
  text waveform with original CQ TEST 599 repeated, at 1500 Hz center.
  Select **DominoEX / 16 RX** and route Recording Playback to its input.

- `amtor-b-cq-test-599.wav`: header-free, 100-baud
  AMTOR-B broadcast FEC text with CCIR 476 alphabet, phasing and
  delayed DX/RX error correction. Choose **AMTOR-B / broadcast FEC RX**
  at 1615 Hz mark, and listen without a required NAVTEX ZCZC header.

- `navtex-sitor-b-ab01.wav`: 100-baud SITOR-B / NAVTEX
  170 Hz shift with a complete independent CCIR 476
  `ZCZC AB01 … NNNN` bulletin and repeated FEC characters.
  Select **NAVTEX / SITOR-B RX**, 1615 Hz mark, and route
  `recording.playback` to the modem RX input.

- `cw20-cq-test.wav`: original Morse 20 WPM CQ TEST text using a
  700 Hz audio tone. Select **CW / 20 WPM RX**.

- `ifkp1-cq-test-599.wav`: offline 33-tone IFKP1 incremental
  frequency-keyed CQ TEST waveform, 1500 Hz center. Select **IFKP / 1 RX**
  (requires the separately packaged GPLv3 worker).

- `fsq3-cq-test-599.wav`: offline 33-tone FSQ3 incremental
  frequency-keyed CQ TEST waveform, 1500 Hz center. Select **FSQ / 3 RX**
  (requires the separately packaged GPLv3 worker).

- `oz7igy-pi4-cw-fsk250-60s.wav`: a whole 60-second
  beacon cycle with PI4 OZ7IGY 4-FSK 146-symbol identification, 12 WPM
  FSK Morse `OZ7IGY JO55WM` (800/550 Hz), followed by 800 Hz carrier.
  Select **PI4 / OZ7IGY matched RX** for the opening 24.33s or
  **Beacon CW FSK / 12 WPM -250Hz** for the following Morse ID.
- `oz7igy-pi4-cw-fsk400-60s.wav`: the same minute with
  800/400 Hz FSK Morse (for the high microwave beacon variant).
  Select **Beacon CW FSK / 12 WPM -400Hz**. The PI4 identifier
  and unmodulated carrier remain identical.

For a live OZ7IGY receiver, tune the USB dial 800 Hz below the
station's published nominal RF carrier. The twelve new OZ7IGY
channel presets in `config/radio.channels.json` already use that
dial convention; they are **receive-only** (`tx_power: 0`).
The experimental PI4 worker recognizes a known beacon callsign,
not arbitrary unknown calls. The carrier is ordinary unmodulated
audio and can be used independently for frequency accuracy.

These **optional** fixtures and their generator are supplied exclusively
by the separately installable `rustyrig-testdata` source package, never
by the regular client, server or modem packages. `rrpk` does not fetch,
build or install `rustyrig-testdata` unless `--with-testdata` is provided.

The standalone generator is installed at
`/usr/share/rustyrig/testdata/tools/generate-modem-testdata.py` and can
be executed with `python3 PATH OUTPUT_DIRECTORY`. A sibling checkout at
`rrpk/src/rustyrig-testdata` also works for optional decoder tests.
The generator needs no external libraries, third-party recordings or
network downloads.

Both **Recordings** and the **Recording Playback** waveform player have
**Home** and **Test WAVs** buttons. Home opens the personal recordings
browser (`~/.local/share/rustyrig/recordings/`); Test WAVs opens
the installed fixture directory. The test-data library is read-only
(no rename, delete or folder creation), but playback and Save Copy
work normally.

Route Recording Playback AUDIO OUT to the desired modem AUDIO IN, start the
modem first, then play the corresponding fixture. The codec input is
`recording.playback` (mono) or its individual `.L` and `.R` taps.
WEFAX's line decoder uses configured IOC/LPM and does not require the
broadcast synchronization preamble for this synthetic fixture. SSTV includes
a full VIS leader and is intended to exercise automatic mode detection.
The MFSK32/64 and DominoEX fixtures are decoded by
`make -C modems test-mfsk` and `make -C modems test-domino`,
respectively, with independent waveforms and decoded text checks.
The AMTOR-B fixture and NAVTEX fixture are both decoded by
`make -C modems test-navtex` (same CCIR 476 physical layer).
The NAVTEX fixture is decoded by `make -C modems test-navtex`
along with its synthetic 16/44.1/48 kHz polarity and
damaged-character repair scenarios.
The MFSK16 fixture is decoded by `make -C modems test-mfsk`
at three source rates, including reversed polarity.
The RTTY fixture is also decoded by the isolated `make -C modems test-rtty`
CI suite, along with separately generated 16/44.1/48 kHz noise and offset
samples. FeldHell is verified by `make -C modems test-hell` using the
generated fixture. None of these fixtures substitute for over-the-air
noise/jitter tests.
The DTMF fixture can exercise multimon-ng via the normal Recording Playback
source; the decoder is strictly receive-only.

For manual reference captures (provided by their original sites; not
vendored into RustyRig):

- **SSTV Martin M1:** `https://raw.githubusercontent.com/brainwagon/sstv-ref/main/martin_m1_test.wav`
  (the external sstv-ref checkout also includes an M1 encoder for
  reproducible self-generated WAVs)
- **Real NOAA marine WEFAX:** `https://www.2bsailing.ca/info/wefax/48HrWindWave_Valid201302011200.wav`
  (alternate chart: `48HrSurface_Valid201302011200.wav`)
- **Synthetic WEFAX 120 LPM calibration:** `https://sstv.org.uk/samples/protocols/weather-fax-120/sample.wav`
  (32-line strip without start/phasing tones)

Download the selected WAV to `~/.local/share/rustyrig/recordings/`,
refresh Recordings, and open the waveform player. Start the modem
*before* pressing Play so SSTV gets the complete VIS header, and set
WEFAX to the recording's known IOC/LPM. During playback SSTV should
report PCM levels, detect VIS and display image progress; WEFAX should
emit `WEFAX_BEGIN` and `WEFAX_LINE` events. The WEFAX worker currently
uses an operator-configured line rate/IOC and does not synchronize itself
to a real NOAA chart's APT/phasing preamble.

The existing codec regression test now creates and decodes both 16-kHz
stereo and 48-kHz mono PCM16 WAV files, validating resampling and seek.
`make -C modems test-wefax test-sstv` exercises the standalone modem
workers, **not the GTK playback-to-modem connection**. An interactive
Recordings → Routing → Terminal check is still required to verify the
complete UI path.
