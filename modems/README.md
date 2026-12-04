# RustyRig isolated digital modem workers

The `rustyrig-modems` package contains the GPLv2-compatible receive-only
workers in this source tree: FT8, WEFAX, APRS, multimon-ng adapter, RTTY,
FeldHell, MFSK, NAVTEX/AMTOR-B, THOR and CW. All run as separately
spawned worker processes using the versioned FD4 PCM/FD1 event interface.

```sh
make -C modems -j"$(nproc)"
make -C modems test
sudo make -C modems install
```

GPLv3-derived workers have moved to
[rustyrig-modems-gpl3](https://github.com/PripyatAutomations/rustyrig-modems-gpl3):
**PSK31/63/125, Olivia, DominoEX, Contestia and Throb/ThrobX.**
They are optional, independently packaged executables. The existing GPLv2
launcher and UI retain mode selections and find the workers at
`/usr/libexec/rustyrig/modems/` when installed. This core source tree
does not link their GPLv3 DSP libraries or ship duplicate executables.

The PSK and Olivia workers implement RX and experimental open-protocol TX.
Worker FD0 accepts text commands; FD5 emits PCM waveform only when the
host enables its TX route. Rig PTT, transmission privileges, safety checks
and routing remain host-owned. DominoEX, Contestia and Throb/ThrobX
remain **RX only**, regardless of installed package.

### PSK live keyboard terminal

Client-local PSK decoders now use a subtab of the normal **Terminal** page,
rather than the message-send decoder view. RX characters appear as they are
decoded (they do not wait for a newline). The entry queues typed/pasted
characters while TX is active. **TX** obtains the existing modem-owned,
authorized rig PTT session, **RX (drain)** finishes the queued characters
before releasing PTT, and **Abort** cancels the waveform and releases it
immediately. The worker accepts `START`, bounded hex-encoded `DATAHEX`
and `END` messages in addition to the existing `TX <message>` protocol.

The top-right TX elapsed timer turns **red** as soon as the core has
scheduled the final PTT unkey delay after worker `TX_DONE` (currently
750 ms). It also warns in red during the last 15 seconds of the core's
finite TX safety timeout. Both deadlines are published in the regular
modem snapshot; the UI does not infer them from whether the text entry
looks empty. The tooltip shows the remaining release/watchdog time.
After PTT release, the timer resets to normal RX appearance.

The terminal's top-right **TX MM:SS** indicator is computed from the core
monotonic timestamp set after confirmed PTT authorization; it continues
through drain and clears on release. Snapshot updates are requested once
per second while a PSK tab is present. The existing finite TX timeout and
server interlocks remain in effect; this clock is a display, not a substitute
for the transmitter's own timeout protection.

Olivia and other message-style decoders retain their message composer.
The module is intentionally structured for future streaming keyboard modes,
but currently only the PSK engine advertises this UI flow.

**FT8 remains RX-only**; the worker does not have slot-synchronized TX.
The interim 16→8 kHz receive conversion is still a two-sample box average,
and the TX upsampler is also provisional, not a band-limited converter.
The new client TX code has **not been build-tested or RF-tested**; validate
with dummy loads, PTT release/timeout tests and signal measurements before
allowing live transmission. Existing server-owned modem workers remain a
separate implementation with their own fd 3 lease and fd 5 ingress work
still outstanding.

```ini
[serial]
;ttyMODEM0=modem:/usr/libexec/rustyrig/modems/rrmodem-psk BPSK31 1500
;ttyMODEM1=modem:/usr/libexec/rustyrig/modems/rrmodem-olivia 8 500
;[serial:ttyMODEM0]
;rig=rig0
;[serial:ttyMODEM1]
;rig=rig0
```

These exports are examples, commented until installed. **Server-owned**
workers still lack an authorized FD 3 PTT lease and FD 5 TX injection.
The client-local Routing TX implementation above is separate; do not
equate the client PTT/audio gates with a server-owned lease.

Olivia is GPL-3.0-or-later. libpsk source headers claim MIT but its README
license section says GPL-3.0: treat it as GPL-3.0 pending clarification.
Keep both workers separate from rrserver; later move each worker directory
and its build/packaging rules into standalone repositories.


## WEFAX weather fax (receive-only)

**Routing / Patchbay → Add → Modem → WEFAX** creates an ordinary
\`modemN\` decoder, with the same 16 kHz mono S16LE input pin, modem
worker lifecycle and decoder tab as FT8, PSK31 and SSTV. Its executable
is \`rrmodem-wefax\`, installed in the standard modems directory.
Unlike PSK/Olivia, it has no TX encoder or authorized PTT path.

WEFAX is image FM on audio, normally with a 1900 Hz center and
1500–2300 Hz black-to-white range. Tune the receiver appropriately
(e.g. USB on the weather-fax carrier offset) and route its audio to the
decoder. Configure IOC 576 or 288 and 60, 90, 120 or 240 lines/minute;
defaults are 576 / 120. This first version scans continuously at the
configured timing and **does not yet detect APT start/stop or correct
phasing/skew automatically**.

Each completed scan line is emitted from the decoder's normal worker stdout
as bounded `WEFAX_LINE chart_id row width offset count hex_pixels` fragments
(96 grayscale pixels maximum per fragment, below the existing 256-byte
modem decode event limit). `WEFAX_BEGIN chart_id width height IOC LPM`
starts a new chart; `WEFAX_END chart_id` closes it.

**No image file or shared filesystem is required**. The GTK decoder tab
reconstructs the chart from the image events and repaints the updated rows
inside the same image/scrollback widget used by SSTV. The same worker
executable and PCM FD4 protocol are available to client-local modems and
server-owned modem serial exports. Server operators can export it using
`serial.ttyMODEM0=modem:/usr/libexec/rustyrig/modems/rrmodem-wefax 576 120`;
native clients now automatically subscribe to permitted server modem decode
events, and remote WEFAX scanlines render in independent RX-only GTK decoder
tabs without opening a serial PTY (see `doc/modem-events.md`).
Optionally `RR_WEFAX_ARCHIVE=1` writes a private
`$XDG_DATA_HOME/rustyrig/wefax/` PGM archive at the worker host.

Offline synthetic black/white scan test:

\`\`\`sh
make -C modems test-wefax
\`\`\`

This checks emitted per-line events and the image file, not RF live
acquisition, APT alignment, carrier offsets or image fidelity under
fading/noise. Run a live weather-fax test before treating it as
production-grade.

## SSTV verification

The SSTV worker is **enabled by default** and fetched into an external
checkout when missing. To disable the worker and its package contents, set
`WITH_SSTV=no`. Upstream redistribution rights still require review before
publishing packages. There is a synthesized Martin M1 roundtrip test:

\`\`\`sh
make -C modems WITH_SSTV=yes test-sstv
\`\`\`

SSTV receiver recovery behavior:

- Each VIS mode has a finite nominal image duration, with 1.5 seconds
  of live-stream decode slack. A full image at PCM EOF is finalized even
  without those extra samples when the nominal mode duration was received.
- After a VIS header, 6 seconds of sustained near-silence **and** a
  significant relative drop from the picture's established audio level
  terminates an incomplete image; quiet but steady captures remain valid.
- If FD4 remains open but no PCM arrives for 8 seconds, the worker aborts
  the current image instead of waiting indefinitely in `read(4)`.
- A distinct new VIS header detected consistently on consecutive probes
  preempts a damaged image immediately, even before nominal mode timeout.
- Every aborted `SSTV_BEGIN` is paired with `SSTV_ERROR` and `SSTV_END`.
  The partial image remains visible in GTK, is not archived as completed,
  and the worker resumes searching for the next VIS without restarting.

`make -C modems WITH_SSTV=yes test-sstv` now exercises complete
Martin M1 reconstruction, silence followed by another image, immediate
next-VIS interruption, and a paused-but-still-open PCM stream followed
by a second image. These are synthetic input tests; RF fading,
in-band interference, and other SSTV modes still need on-air testing.

That test validates 16 kHz FD4 input, complete `SSTV_BEGIN`, `SSTV_LINE`, and
`SSTV_END` RGB events, reconstructs the pixel raster, and compares it against
an optional locally archived PPM. Both decoders share GTK image scrollback.
**SSTV decoding and rendering have not been verified on a live receiver here**.

## Weak-signal AWGN benchmarks

```sh
make -C modems test-snr      # PSK31, Olivia 8/500, and FT8
make -C modems ft8-snr       # FT8 alone (also runs inside test-snr)
```

These are *measurement* targets, not pass/fail sensitivity certifications.
They print full-message recovery counts over deterministic Gaussian noise seeds.
PSK31 spans +10 through -45 dB (5 trials/point); Olivia 8/500 spans
+10 through -45 dB (3 trials/point); FT8 spans +5 through -55 dB
(3 trials/point) with a generated 15-second WAV slot. FT8 may take longer.

**SNR definition:** measured clean waveform mean-square divided by injected
noise variance across the **entire sampled Nyquist bandwidth**. This differs
from the conventional FT8 SNR referenced to 2500 Hz. Do not compare the
absolute SNR numbers to WSJT-X reports without reference-bandwidth conversion.
The FT8 SNR is measured over the 6 kHz sampled Nyquist band at 12 kHz;\nthis is 3.80 dB lower than the equivalent 2500 Hz reference SNR.\nOlivia/PSK use 8 kHz input (4 kHz Nyquist bandwidth), which is\n2.04 dB lower than the equivalent 2500 Hz reference SNR.\nA zero-decode result at low SNR is a measurement, not a test failure.\nThe tests are idealized waveform→decoder tests, not over-the-air measurements.
They omit frequency error, fading, interference, clock drift and real audio-path
resampling. The FT8 runner uses the upstream WAV generator and decoder, not the
live rrmodem-ft8 worker's wall-clock and 16-to-12 kHz resampler.

For an exact production sensitivity test, add worker-end-to-end test fixtures
and check both decoding and false positives with noise-only inputs.

## Experimental SSTV decoder (C, sstv-ref)

An optional **C11** SSTV worker, `rrmodem-sstv`, uses
[brainwagon/sstv-ref](https://github.com/brainwagon/sstv-ref), whose upstream
contains both an encoder and a decoder. RustyRig currently enables only
**receive**, using the regular 16 kHz signed mono PCM stream on fd 4. Completed
images are emitted as bounded RGB pixel packets (`SSTV_BEGIN`, `SSTV_LINE`,
`SSTV_END`) directly on the modem event channel. GTK renders these records
locally or over the remote modem subscription without opening a shared file.
Set `RR_SSTV_ARCHIVE=1` to *optionally* save PPM under
`$XDG_DATA_HOME/rustyrig/sstv` (or `~/.local/share/rustyrig/sstv`).
The worker now measures its live 16 kHz PCM level every half second,
publishing `SSTV_LEVEL` RMS/peak dBFS and clipping percentages. The GTK
Terminal tab shows an input meter, a VIS synchronization state and image
progress. After VIS detection, the wrapper invokes the upstream decoder on
**complete 64-row prefixes** (to bound the expensive frequency-estimation
work), emits bounded `SSTV_LINE` fragments as each block becomes available,
and updates `SSTV_PROGRESS`. The existing
`SSTV_BEGIN/LINE/END` stream and optional PPM archive stay compatible.
This is block-progressive preview, not a continuous line-accurate streaming
DSP decoder: it re-decodes a bounded prefix approximately every 64 rows,
which adds work and depends on successful VIS/scanline synchronization.

If SSTV appears in Routing but produces no decoder tab or image, verify that
`modems/rrmodem-sstv` (or `/usr/libexec/rustyrig/modems/rrmodem-sstv`)
exists and is executable. Normal builds use `WITH_SSTV=yes` and obtain
an external upstream checkout, while `WITH_SSTV=no` excludes the worker. The Routing and Modem Manager dialogs now
reject a missing worker with an explicit explanation, and the client log
records start failures. A running SSTV decoder opens a Terminal subtab
with a listening status before the first successful picture; it needs
actual 16 kHz mono RX PCM from the patched source. Direct `local.sdr.N`
streams now feed the modem from the same PCM path as other receivers.
An idle meter indicates missing source PCM; a moving meter with no image
indicates the worker has not recognized a supported VIS header.
Poor gain, clipping or mis-tuning can prevent synchronization even when
the PCM meter is moving.

The upstream currently **does not state a redistribution license**.
RustyRig keeps the third-party source in a separate checkout instead of
vendoring it. Local builds now fetch that checkout automatically and include
the resulting worker in the modem package by default. **This does not grant
redistribution permission**; verify upstream permission before distributing
those binary packages. To build or test manually:

```sh
make -C modems rrmodem-sstv      # fetch missing external checkout
make -C modems test-sstv
# Or omit SSTV while building all other modems:
make -C modems WITH_SSTV=no all
# Start rrclient from the rustyrig-fw root to find modems/rrmodem-sstv.
/modem start sstv <stream-id>
```

`make -C modems test-sstv` builds the upstream C encoder and sends a
generated Martin M1 test waveform into the worker over fd 4; the test
requires a complete RGB event stream and checks its raster against a test-only
optional PPM archive. This integration is experimental and has **not**
yet passed an end-to-end local build or off-air RX test. Decodes are
buffered until a complete image is received. No TX/PTT path is available.


## AMTOR-B (SITOR Mode B) general FEC text receive

AMTOR-B is closely related to the existing NAVTEX/SITOR-B Mode B
100-baud, 170 Hz-shift, 7-bit CCIR 476 broadcast FEC channel.
It can reuse the existing **rrmodem-navtex** executable without
duplicating demodulation or time-diversity logic, but unlike a
NAVTEX bulletin it must not require ZCZC headers or NNNN terminators.

A distinct RX-only **amtor** engine launches the shared worker as
AMTOR-B or AMTOR-BR (reverse), with default 1615 Hz audio mark,
16/44.1/48 kHz FD4 input and bounded amtor.decode JSON carrying
plain recovered text plus cumulative repaired-character count.
The worker still requires recognized ALPHA/REP phasing; the ability
to join halfway through a transmission and live RF accuracy need
further tests. No CAT, FD5 waveform or PTT capability is exposed.

Use **AMTOR-B / broadcast FEC RX** in Routing or Modem Manager
or run /modem start amtor recording.playback AMTOR-B 1615.
The optional testdata WAV **amtor-b-cq-test-599.wav** contains
an original, header-free CCIR 476 broadcast FEC transmission.
Its exact PCM is decoded by make -C modems test-navtex,
which also checks reverse polarity and bad direct-symbol recovery.

**AMTOR-A is not included here:** ARQ Mode A needs synchronized
three-character transmission/acknowledgment blocks and selective
retransmission; pretending its bursts are Mode B output would
produce unreliable text and misleading duplex behavior.

## NAVTEX / SITOR-B maritime broadcast receiver

`rrmodem-navtex` is a **native RX-only** CCIR 476 receiver for
SITOR-B / NAVTEX on demodulated mono S16LE audio (FD4, 16/44.1/48 kHz).
It runs at **100 baud / 170 Hz shift**, with default 1615 Hz mark and
1785 Hz space. Use `SITOR-BR` if receiver polarity is reversed.

It implements 7-bit 4-of-7 character detection, published CCIR 476
letters/figures codes and shifts, ALPHA/REP phasing and *DX/RX time
diversity*: a character invalid in the direct copy can be repaired by
its delayed repetition five symbol slots later. It parses NAVTEX
`ZCZC XXnn` start markers (station ID, subject, two-digit serial)
and `NNNN` end markers. Bounded FD1 JSON `navtex.decode` records
carry `station`, `subject`, `serial`, `repaired` (cumulative
repaired symbols), `complete` (boolean), and `text`. Maritime
bulletins are **not** used to fabricate amateur callsign/map spots.

```sh
make -C modems rrmodem-navtex test-navtex
# /modem start navtex recording.playback SITOR-B 1615
```

In Routing/Modem Manager select **NAVTEX / SITOR-B RX** or the
reverse preset. `rustyrig-testdata` includes
`navtex-sitor-b-ab01.wav`, an independently generated complete
`ZCZC AB01 ... NNNN` bulletin for Recording Playback. Test CI covers
real 100-baud audio, letters/figures, normal/reverse polarity, 16/44.1/48k
capture rates, and corruption in the DX copy repaired from RX.
The protocol-only `navtex/ccir476.h` exports the same alphabet and
shifts to a possible future encoder; this worker has no TX FD5/PTT path.

**Limits:** current bit decisions depend on an aligned incoming sample
clock and a recognizable ALPHA/REP phasing preamble. Frequency AFC,
fractional bit-clock recovery, robust fading/multipath acquisition and
live maritime RF captures remain to be implemented and validated.
A successful synthetic fixture is not proof of NAVTEX reception at sea.

## Contestia (optional GPLv3 worker)

Contestia RX is now maintained by the **separately licensed** repository
[rustyrig-modems-gpl3](https://github.com/PripyatAutomations/rustyrig-modems-gpl3),
not this GPLv2 package. Install its `rrmodem-contestia` executable to
enable Contestia receiver presets through the existing modem registry.

## MFSK32 / MFSK64 extended text reception

The native rrmodem-mfsk process now recognizes **MFSK16, MFSK32 and
MFSK64**, with an optional R suffix for reversed tone order. All use
16 Gray-coded tones and the K7 rate-1/2 convolutional FEC,
depth-10 deinterleaver and MFSK Varicode. The tone spacings/baud
rates are 15.625, 31.25 and 62.5 Hz, respectively. Input is real
16/44.1/48 kHz mono S16LE PCM on FD4, and output is mfsk.decode JSON
with the selected mode.

**Important:** MFSK16 preamble acquisition, continuous AFC and early/late
clock recovery have synthetic stress-test coverage. MFSK32/64
currently hold their preamble-acquired center and clock; the MFSK16
AFC/clock-loop gains are deliberately *not* applied at the faster
rates until separately verified. The current decoder requires a
700–5000 Hz center and adequate room for all 16 tone bins.

Routing and Modem Manager offer MFSK32/64 normal and reverse RX.
The optional rustyrig-testdata package installs
mfsk32-cq-test-599.wav and mfsk64-cq-test-599.wav for
Recording Playback. Both are tested with independent real 16-tone
FEC/Varicode synthetic audio at three sample clocks. TX is disabled.

## DominoEX and Throb/ThrobX (optional GPLv3 workers)

DominoEX and Throb/ThrobX receivers are built and distributed by
[rustyrig-modems-gpl3](https://github.com/PripyatAutomations/rustyrig-modems-gpl3).
They are not linked into GPLv2 RustyRig code. Install
`rustyrig-modems-gpl3` to enable the corresponding receive presets.
Throb remains experimental pending live RF and AFC validation.

### CW / MCW receive (fixed-speed, experimental)

`rrmodem-cw` decodes conventional keyed Morse from an audio carrier using
coherent narrowband tone filtering, envelope tracking, a bounded edge
debouncer and selectable 5..60 WPM timing. It takes mono S16LE FD4 at
16, 44.1 or 48 kHz and publishes `cw.decode` JSON on FD1. There is no
FD5 waveform, PTT, soundcard ownership or rig control path.

```sh
make -C modems test-cw
/modem start cw recording.playback 20 700
```

OZ7IGY also sends its callsign and Maidenhead locator as **FSK
Morse**, rather than ordinary on/off-keyed CW. The decoder has optional
`12-250` and `12-400` receive presets (mark audio 800 Hz, spaces
550/400 Hz, respectively). They feed the same `cw.decode` event path,
with extra `fsk_shift_hz` metadata.

```sh
/modem start cw recording.playback 12-250 800
/modem start cw recording.playback 12-400 800
```

To receive PI4, use the separately GPLv3-packaged
`rrmodem-pi4` worker, choosing the **PI4 / OZ7IGY** preset from
the routing editor or `/modem start pi4 recording.playback OZ7IGY 800`.
The new `OZ7IGY` channel group tunes the radio to USB 800 Hz below
its nominal carrier. PI4 currently performs **known callsign matching**
against 146 4-FSK symbols; it is not yet a general unknown-message
decoder. Independent full-minute PI4/CW/carrier recordings reside only
in the optional `rustyrig-testdata` package.

This is **fixed-WPM** decoding. Synthetic 15/20/30 WPM tests validate
a narrowband keyed signal; variable-speed hand keying, QRM, weak-signal
tracking, tone acquisition and live RF interoperation are not yet verified.
A future transmit encoder, if approved, must be a separate gated component.

### THOR native RX (experimental)

The **rrmodem-thor** standalone receiver supports THOR4/5/8/11/16/22,
each with an `R` reverse option, via 16/44.1/48 kHz mono S16LE on FD4.
It emits bounded `thor.decode` JSON on FD1. The IFK+ 18-tone step decoder
feeds the K=7 rate-1/2 FEC, 4×10 deinterleaver, and MFSK primary Varicode.
It has **no TX/FD5, PTT, or device-opening code**.

```sh
make -C modems test-thor
/modem start thor recording.playback THOR16 1500
```

The independent THOR8/11/16 PCM synthetic tests pass. Other rate variants,
weak-signal AFC, fldigi interoperability, live RF, secondary text and THOR
image receive remain unverified/unimplemented. This is deliberately not
advertised as a mature off-air decoder.

The separate **rrmodem-domino** RX-only worker decodes 18-tone IFK+
frequency-step modulation and DominoEX nibble Varicode characters.
Select DOMINOEX5, DOMINOEX11, DOMINOEX16 or DOMINOEX22, with an optional
R suffix for reverse polarity. Real 16/44.1/48 kHz mono S16LE FD4
audio produces bounded domino.decode JSON text, mode, center, reverse,
lock and signal-quality fields.

The DominoEX varicode table comes from fldigi (GPL-3.0-or-later) with
attribution, isolated in this **GPL-3+ standalone executable**; do
not link or copy it into RustyRig GPL-2-only libraries. The table
and IFK+ tone-step definitions can be reused for a future encoder,
but the worker has no FD5 waveform or CAT/PTT control.

The independent modem tests recover actual text for EX5/11/16/22
and reverse mode; the optional test-data package installs the original
dominoex16-cq-test.wav recording. Test with:

    make -C modems test-domino
    /modem start domino recording.playback DOMINOEX16 1500

**Limits:** live HF reliability, frequency acquisition/AFC, clock
tracking, fading and independent fldigi off-air cross-decoding are
unverified. THOR is not simply another DominoEX mode: its IFK+
symbols carry FEC-protected MFSK Varicode and require a separate
interleaver/Viterbi decoder and secondary channel parser.

## MFSK16 text receive decoder (initial interoperable path)

`rrmodem-mfsk` is a standalone C, **RX-only** MFSK16 worker. Its FD4
input is mono S16LE PCM at 16, 44.1, or 48 kHz; FD1 carries bounded
`mfsk.decode` JSON records with decoded text. It implements:

- 16 Goertzel audio-tone bins with 15.625 Hz spacing, 15.625 Bd
- Bounded **preamble-assisted carrier acquisition** searching ±60 Hz
  around the configured center; a short held RX buffer is replayed
  after lock, preserving the initial symbols
- Continuous **decision-directed AFC** tracking the strongest selected
  symbol's frequency within ±60 Hz, and an **early/late symbol-clock
  loop** to follow modest sample-rate errors and fractional burst start
- Burst idle detection that resets FEC, bit framing and the timing
  loops before acquiring a later transmission
- Gray-coded 4-bit symbols and optional reversed receive tone order
- The standard 4×4×10 MFSK16 convolutional deinterleaver
- NASA K=7, rate-1/2 convolutional code (0x6d/0x4f) and 48-bit
  Viterbi traceback with hard decisions
- Standard MFSK Varicode (not PSK31 Varicode) mapped to printable ASCII

`modems/mfsk/mfsk16-protocol.h` contains the shared symbol
parameters, FEC polynomials, Gray mapping and standard MFSK
Varicode codebook that a **future TX encoder** can reuse.
RX currently has no FD5 encoder, CAT control, or PTT integration;
the shared modem capability registry deliberately denies TX.

```sh
make -C modems rrmodem-mfsk test-mfsk
# TUI: /modem start mfsk recording.playback MFSK16 1500
```

In **Routing → Add → Modem** or **Modem Manager** choose
**MFSK16 / Normal RX** or **MFSK16 / Reverse RX** and center
frequency 1500 Hz (configurable 350..5000 Hz). You may route
a genuine 44.1/48 kHz `.hq` soundcard capture source directly,
or standard 16 kHz receiver/recording audio. All decoding text
goes through the existing Terminal, script event and watch pipeline.

The optional `rustyrig-testdata` package includes
`mfsk16-cq-test-599.wav` (standard, 16 kHz, correctly tuned).
The wave's Gray, convolutional FEC, interleave and Varicode
layers are synthesized independently from the C worker.
The CI suite checks real recovered `CQ TEST 599` characters at
all three declared PCM clocks with reversed-tone tests, initial
center offsets of ±24–32 Hz, gradual frequency drift, arbitrary
fractional-symbol burst onset, fading, ±700–800 ppm clock error,
silence/invalid-command rejection and idle-start reacquisition.
The scripted test generator does not use RustyRig's decoder code.

Worker JSON includes `afc_hz` (relative to configured center),
`tuned_center_hz`, `timing_adjust_samples` (last next-symbol boundary
adjustment), and `locked`, in addition to the existing decoded text.
GTK shows the AFC and timing correction on MFSK16 text rows; scripts
receive these metrics on `modem.decode` and callsign watcher events.
AFC and symbol-clock tracking have no connection to transmit/PTT.

**Locking behavior:** the MFSK16 convolutional-zero preamble produces a
known edge tone, used to resolve initial frequency ambiguity even when
the RX center is several 15.625-Hz tone bins off. A newly attached
receiver must encounter that preamble (typically at the start of the
next transmission). Connecting halfway through an arbitrary message
without a preamble is not yet supported. On an idle soundcard the worker
keeps a bounded rolling startup window and resumes acquisition when a
new transmission arrives.

**Limits:** the first burst must contain the standard zero-symbol
preamble and the audio center must be within ±60 Hz of the signal for
initial lock. It still uses hard FEC decisions, and the timing/AFC
loops have not been validated over real fading HF or against external
fldigi recordings. Adaptive fading equalization, soft FEC metrics,
preamble-free mid-message acquisition, robust multipath operation,
MFSK picture mode and over-the-air tests remain. Do not
claim it decodes arbitrary public KiwiSDR MFSK16 transmissions yet.
The synthetic fixture is an interoperability baseline, not an
RF-performance benchmark.

Server HQ capture example (requires matching *physical* graph route):

```ini
[serial]
;ttyMODEM9=modem:/usr/libexec/rustyrig/modems/rrmodem-mfsk MFSK16 1500 48000
;[serial:ttyMODEM9]
;rig=rig0
```

## FeldHell / Hellschreiber receive decoder

`rrmodem-hell` is a native, standalone C **RX-only** FeldHell
(Hellschreiber) image decoder. It accepts mono S16LE audio on FD4 at
16, 44.1 or 48 kHz and demodulates a narrow OOK audio tone (default 980 Hz;
configurable from 300 to 5000 Hz). The 122.5-dot/s carrier is scanned
bottom-to-top in seven rows per column, with 17.5 columns/s; each printed
row is doubled to a 14-pixel display raster. This is an **image-text mode**,
not a varicode, Baudot or ASCII text framing scheme. No OCR is attempted.

The bounded FD1 event protocol is:

```text
HELL_BEGIN 1 700 14 980
HELL_COLUMN 1 0 00ff...    # exactly 28 hex chars, one grayscale column
HELL_END 1
```

Every column is displayed progressively as a facsimile ticker in the same
GTK image scrollback used by WEFAX and SSTV. Each remote client can render
the server's existing subscribed modem event stream without opening a
shared file. A line or worker failure does not invent a callsign spot.

```sh
make -C modems rrmodem-hell test-hell
# Client TUI worker request; GTK opens the actual raster viewer:
# /modem start hell recording.playback "" 980
```

Select **hell** in Routing → Add → Modem or Modem Manager, choose its
audio source, and set the mark audio tone to 980 Hz unless the receiver
is tuned otherwise. **Recordings → Test WAVs** contains
`feldhell-cq-test.wav` in the optional `rustyrig-testdata` package.

On a configured rrserver physical HQ capture branch, the same process
can receive genuinely native 48 kHz samples:

```ini
[serial]
;ttyMODEM8=modem:/usr/libexec/rustyrig/modems/rrmodem-hell 980 48000
;[serial:ttyMODEM8]
;rig=rig0
```

**Future TX architecture:** `modems/hell/hell-protocol.h` records the
symbol rate, glyph-cell dimensions and shared bottom-to-top transmit
scan order. An encoder can traverse the inverse raster mapping and
generate keyed audio for the existing FD5 PCM worker contract. It must
still have an *independent* waveform/stream implementation and be
explicitly admitted by RustyRig's default-deny TX engine capabilities
and normal PTT/rig permissions. No FD5 encoder, TX permission, CAT,
PTT or transmit UI is added by this receive work. The original fixture
has a small self-authored test glyph set; production text-to-glyph
mapping and pulse shaping are future work.

These are synthesized waveform tests (the fixture is independently
generated), **not** claims of successful live HF decoding or tested TX.
The current receiver does not implement automatic center-frequency
tracking, horizontal skew adjustment or OCR.

## RTTY / ITA2 Baudot receive decoder

`rrmodem-rtty` is a **native, standalone C receiver**, with no external GUI
decoder or third-party library requirement. It uses RustyRig worker FD4 for
16, 44.1 or 48 kHz mono S16LE PCM and emits bounded `rtty.decode` JSON
records on FD1 (including actual baud rate, shift, mark frequency and polarity).
It has **no transmitter, fd5 waveform, CAT control or PTT permission**.

Supported ITA2 / amateur RTTY presets:

- `45` — 45.45 baud / 170 Hz shift; `45R` reverses mark/space
- `50`, `75`, `100` — those baud rates, 170 Hz shift; add `R` to reverse
- `45-425`, `75-850R`, etc. — optional 425/850 Hz shifts and polarity
- Mark audio frequency configurable from 300 to 5000 Hz (default 2125 Hz).
  Default normal polarity uses 2125 Hz mark / 2295 Hz space.

**Initial frequency acquisition:** append `A` to a preset, such as
`45A`, `45RA`, `45-425A`, or `75-850RA`. The decoder buffers
and replays the first half-second of FD4 input, searches actual
received mark/space energy in a bounded ±75 Hz window, and decodes
using the selected offset. The decode record includes `tune_hz`
(the acquired mark frequency) and `auto_tune`. This is **initial
acquisition only**, not a continuous AFC / long-term drift tracker.
The standard non-`A` presets retain their fixed-frequency behavior.
Tests cover clean/noisy 16/44.1/48 kHz signals with up to ±55 Hz
initial offset and inverted mark/space polarity.

**Reusable symbol codec:** `modems/rtty/ita2.h` now holds the
standard letters/figures code tables, LTRS/FIGS shifts, LSB-first data
width and a pure character→symbol helper. The RX worker uses that same
table. An eventual text-to-waveform encoder can use the helper without
duplicating the ITA2 alphabet; it still needs a separately reviewed
TX PCM path and PTT authorization. The codec mapping and shift changes
are covered by a strict C unit test inside `test-rtty`.

Only ITA2 asynchronous **1 start + 5 data LSB-first + 1.5 stop** framing
and letters/figures shifts are implemented. No arbitrary ASCII RTTY, FEC,
SITOR-B/NAVTEX, AFC, or claims of commercial-service interoperability.
Tune the receiver's audio mark accurately. Use a `*R` mode if the radio's
sideband polarity produces inverted mark/space.

```sh
make -C modems rrmodem-rtty test-rtty
# Client TUI example: /modem start rtty recording.playback 45 2125
```

In **Routing → Add → Digital / Modem**, select **RTTY / 45**,
**RTTY / 45R**, **RTTY / 50**, **RTTY / 75**, **RTTY / 100** or wider
shift variants, then patch the source to `modemN.rx`. The Modem Manager
offers the same selections. Use the native `.hq` soundcard capture output
to keep genuine 44.1/48 kHz PCM, or regular 16 kHz receiver/recording taps.
The worker's declared clock follows the chosen PCM source. RTTY output
uses the normal Terminal, `modem.decode` scripts, and (when a valid
callsign/grid pair is decoded) map observation/spot facilities.

For server-owned workers, an example native-rate configuration is:

```ini
[serial]
;ttyMODEM7=modem:/usr/libexec/rustyrig/modems/rrmodem-rtty 45 2125 48000
;[serial:ttyMODEM7]
;rig=rig0
```

A 44.1/48 kHz worker must be wired to the physical rig's matching HQ
capture output in the server graph; 16 kHz PCM must **never** be upsampled
and misrepresented as native capture. The same worker can be launched with
`16000` for normal low-rate routes. Decode subscription remains subject
to the server's existing authenticated modem permissions.

The independent test generator emits two fixtures under
`/usr/share/rustyrig/testdata/recordings/` when `rustyrig-testdata`
is installed: `rtty-45-baudot-cq.wav` (correctly tuned) and
`rtty-45-baudot-cq-detuned+55hz.wav` (55 Hz high, use **RTTY / 45A**).
Open **Recordings → Test WAVs**;
start RTTY / 45 on `recording.playback` before pressing Play. The
worker's `make -C modems test-rtty` target exercises all rates and modes,
noise, frequency offsets, invalid arguments, quiet input, and this
exact fixture; these are *synthetic* tests, not over-the-air verification.

## multimon-ng receive-only signaling adapter

`rrmodem-multimon` is an isolated C worker using the **system** `multimon-ng`
executable. It accepts RustyRig's **16, 44.1 or 48 kHz** S16LE mono RX audio on FD4,
converts it directly with an anti-aliasing FIR to multimon-ng's 22,050 Hz
raw-input format, and sends bounded `multimon.decode` JSON lines on FD1.
It does not open a sound card, radio serial port, PTT lease or TX PCM FD.

Build and run the integration smoke test without hardware or the external
decoder package:

```sh
make -C modems rrmodem-multimon test-multimon
```

For actual reception, install `multimon-ng` with your system package
manager. In **Routing → Add → Digital / Modem**, select
`multimon-ng / DTMF`, `multimon-ng / POCSAG`, `multimon-ng / FLEX`,
etc., or use `multimon` as the generic worker and specify a mode in
the existing **Mode** field. Connect the block's receive input to an
SDR, rig, or `recording.playback` PCM source. The **Terminal** displays
results; successful records also produce `modem.decode` events.

Current modes accepted by the adapter include `DTMF`, `EAS`,
`POCSAG512`, `POCSAG1200`, `POCSAG2400`, `FLEX`, `FLEX_NEXT`,
`GSC`, `UFSK1200`, `CLIPFSK`, `FMSFSK`, `AFSK1200`,
`AFSK2400`, `AFSK2400_2`, `AFSK2400_3`, `HAPN4800`,
`ZVEI1/2/3`, `DZVEI`, `PZVEI`, `EEA`, `EIA`, `CCIR`, and
`MORSE_CW`. `POCSAG` starts all three POCSAG baud rates in one
process; `TONES` combines DTMF/ZVEI1/EEA/CCIR. The installed
multimon-ng version must actually support the selected demodulator.
`FSK9600` remains disabled pending appropriate discriminator-audio
fixtures and real-frame validation; it must never be fed a fake HQ stream.

**Client physical soundcard RX:** the patchbay exposes
`src.client.dsp0` (existing processed 16 kHz primary capture) and
`src.client.dsp0.hq` (native 44.1/48 kHz). Selected secondary
capture devices similarly expose `src.client.<device-id>.hq`.
Wire the **.hq** source to `modemN.rx` to avoid the legacy 16 kHz
downsample. The client launches a separate native-rate fwdsp capture
tap *only while that source is connected*, leaving voice/TX and
other low-rate consumers untouched. The device must actually open at
the chosen clock; a missing/rejected hardware capture must show an
unavailable source, never silently pretend the samples are HQ.
Native-rate soundcard capture and multimon processing remain receive-only.

**Server physical soundcard RX:** a configured `ttyMODEM` worker may use
the same executable. Supply an explicit rate argument matching the actual
hardware capture clock and connect the server patchbay's native RX HQ
output to that worker's HQ input. This is separate from its normal 16 kHz
modem input; mismatched rates do not get fabricated or mixed.

For example:

```ini
[serial]
;ttyMODEM6=modem:/usr/libexec/rustyrig/modems/rrmodem-multimon DTMF 48000
;[serial:ttyMODEM6]
;rig=rig0
```

Remote subscription continues to require server serial-export privileges.
Avoid collecting or redistributing private paging payloads; the
standalone client decode path is preferable for private monitoring.
Multimon signaling text is not interpreted as callsign spots on the map
and the code **never** exposes TX or PTT for this worker.

A clean DTMF `123#` fixture is generated into `rustyrig-testdata` by
`tools/generate-modem-testdata.py` and accessible from the Recordings
window's **Test WAVs** folder. The CI suite also installs real multimon-ng and verifies that the same
generated DTMF waveform decodes through FD4 to JSON events. This confirms
the synthetic decode path at **all three** input rates, not off-air RF performance. See [digital decoder roadmap](../doc/digital-decoder-roadmap.md).

## Packaging

Debian packaging includes SSTV alongside the other modem workers by default
when `WITH_SSTV=yes`. Pass `WITH_SSTV=no` to exclude it. Confirm
redistribution permission before publishing SSTV-containing packages.
Debian, RPM and Arch package modem workers as `rustyrig-modems`.
Workers install to `/usr/libexec/rustyrig/modems/` rather than `/usr/bin`
or writable runtime state. Normal builds use `WITH_MODEMS=yes`; set
`WITH_MODEMS=no` to build RustyRig without these workers.


## APRS / AX.25 via Dire Wolf (initial RX integration)

`rrmodem-aprs` is a separate C worker using the system's **Dire Wolf**
executable. It inherits the regular RustyRig external-modem lifecycle:
mono 16 kHz S16LE receive audio comes from the patchbay on FD 4, and
decoded Dire Wolf text lines are relayed through the existing modem
decode events (local or remote). It never opens a sound card itself;
stdin of the Dire Wolf child is a resampled 48 kHz S16LE stream.
The resampler is an FIR interpolator, not sample repetition.

Supported **RX-only** options currently:
- `300`: HF AFSK packet
- `1200` (default): VHF AFSK AX.25/APRS
- `9600`: server-side RX from the **native 44.1/48 kHz HQ capture**,
  before the existing 16 kHz decimator, with an explicit sample-rate
  argument matching the hardware device. The client-local 9600 route
  still needs an independently exposed native-rate capture source and
  remains disabled there. A low-rate RX source cannot be upsampled into
  functional 9600-baud data.

Try a client-local modem in the existing Routing graph or:
```text
/modem start aprs <rx-source> 1200
/modem start aprs <rx-source> 300
```

Optional rrserver [serial] export (requires the worker and Dire Wolf):
```ini
[serial]
ttyMODEM3=modem:/usr/libexec/rustyrig/modems/rrmodem-aprs 1200
[serial:ttyMODEM3]
rig=rig0
```

For a 9600-baud server-owned decoder, configure:
```ini
[serial]
ttyMODEM5=modem:/usr/libexec/rustyrig/modems/rrmodem-aprs 9600 48000
[serial:ttyMODEM5]
rig=rig0
```

The server's existing native RX HQ capture branch supplies this worker
only when the rig is configured for the matching 48 kHz sample rate and
its receive/modem graph path is enabled. With a 44.1 kHz device, change
the last argument to `44100`. In server routing the modem advertises
`PCM_9600_IN` and a reserved `PCM_9600_OUT` pin. The latter does
**not** presently synthesize or transmit 9600-baud packets; it has no
PTT lease. An actual flat discriminator/data audio feed is needed for
9600 G3RUH reception, rather than a voice-optimized speaker output.

The worker generates a private temporary Dire Wolf configuration with
`ADEVICE stdin null`, `AGWPORT 0` and `KISSPORT 0`. In this
receive-only mode, it does not
silently start the normally enabled TCP TNC listeners, digipeater or
APRS-IS services. It removes the temporary configuration on shutdown.

Decoded APRS station positions now feed the existing offline Map / Decoder
Spots view as blue squares with actual packet coordinates, distinct from
Maidenhead grid centers. The map handles ordinary and base-91 compressed
station position packets; unsupported APRS objects, Mic-E and ambiguous
positions are not guessed.

By default the APRS worker emits human-readable Dire Wolf RX decode lines,
including APRS positions for the offline map. To expose **binary KISS RX**
through RustyRig's existing MODEM serial tunnel, append `kiss` to the
worker command:

```ini
[serial]
ttyMODEM6=modem:/usr/libexec/rustyrig/modems/rrmodem-aprs 1200 kiss
[serial:ttyMODEM6]
rig=rig0
```

For 9600 KISS RX, use `rrmodem-aprs 9600 48000 kiss` with a true
48 kHz HQ RX input, or specify `44100` for a 44.1 kHz capture.

In KISS mode Dire Wolf writes to an **isolated per-worker pseudo-terminal**.
RustyRig incrementally validates its binary KISS frames and forwards only
KISS data frames over the existing binary MODEM channel. No public TCP
listener, fabricated decoded text or unsafe byte-to-line conversion is
needed. Inbound client KISS writes are drained and **not sent to Dire Wolf**:
this is an RX-only packet endpoint until a rig-authorized TX audio/PTT
supervisor is implemented. For a **local** APRS decoder, use the `1200-kiss` or `300-kiss` mode
option in the existing modem-routing dialog (or `/modem start aprs`).
The client preserves the binary KISS stream in
`RR_SERCOM_SERIAL_MODEM_OUTPUT` and the modem RX event while translating
valid AX.25 UI payloads into ordinary APRS decode/map events. Other KISS
commands are not treated as APRS traffic. Default `1200` and `300`
continue to use Dire Wolf's human-readable output; server exports can
likewise use the explicit `kiss` command suffix.

Local 9600 KISS and transmit remain disabled until native-rate HQ capture
and a separately authorized PTT/TX source are wired.

The `test-aprs` target tests the binary-safe KISS codec independently,
and CI also checks the isolated PTY against generated 1200-baud AX.25 audio
using real Dire Wolf. Neither test keys a radio.

APRS packet transmit, outbound KISS commands and PTT remain disabled. It must not
be advertised as a KISS TNC yet. The next stage is a separate binary-safe
KISS/AX.25 packet interface on the existing ttyMODEM tunnel, with outbound
packet framing tied to an authorized TX PCM path and watchdog-enforced PTT
lease. Dire Wolf's optional digipeater / APRS-IS features are **not**
implicitly enabled by RustyRig. No automatic beaconing or transmission.

Build/install:
```sh
make -C modems rrmodem-aprs
make -C modems test-aprs
sudo apt install direwolf  # optional runtime dependency on Debian/Devuan
```
