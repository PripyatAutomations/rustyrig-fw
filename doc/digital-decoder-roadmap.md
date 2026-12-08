> **Documentation status (2026-12-08):** Retained upstream working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# Digital-mode decoder expansion and patchbay integration

This plan tracks both the GPLv2 core `rustyrig-fw` and the independently packaged GPLv3-only workers in [rustyrig-modems-gpl3](https://github.com/PripyatAutomations/rustyrig-modems-gpl3). The independent [rustyrig-testdata](https://github.com/PripyatAutomations/rustyrig-testdata) package supplies reproducible playback fixtures; rrpk never fetches or installs these unless explicitly given `--with-testdata`. Worker availability depends on which packages are installed; the registry does not automatically install the optional binaries.

Status: multimon-ng, RTTY/Baudot, FeldHell, MFSK16, NAVTEX/SITOR-B and Contestia text RX implemented (2026-12-04); other families remain on the backlog. This is **not** a claim of live RF verification.

See also [modem workers](../modems/README.md), [DSP worker contract](dsp-workers.md), [modem event protocol](modem-events.md), [recording playback](client-recordings.md), and [offline map](offline-map.md).

![Decoder architecture](digital-decoder-architecture.svg)

## Policy and goals

- Make remote public SDRs, cluster slices, local SDRs, physical rigs and recording.playback equally useful for **receive** exploration; neither a local rrserver nor a physical radio is required.
- **Never support TX for proprietary modes**, including VARA or any other proprietary waveform/transport. Proprietary RX compatibility can only be evaluated later for legal, technical, and licensing feasibility. Do not add TX controls/PTT connections for such decoders.
- **Enforced in client core:** modem TX selection is default-deny; currently only `psk` and `olivia` are approved engine names. Every new open TX implementation needs explicit code review and an allowlist change.
- For open modes, TX remains an independently gated capability requiring genuine compatible hardware, explicit permissions, authorized rig/VFO/PTT connections, and RF testing. Never equate “upstream has an encoder” with “RustyRig TX ready”.
- Decode third-party/potentially private messages with appropriate access controls: default local-only presentation for paging/private payloads; do not indiscriminately forward or log private message bodies to a cluster.
- Prefer packaged system binaries with optional user-installed paths, while never allowing untrusted remote messages to supply executable paths.
- Build around the existing C/worker architecture; do not create parallel incompatible modem managers.

## Current implementation inventory (checked against main)

| Existing worker | RX | TX | Observations / next steps |
|---|---|---|---|
| `rrmodem-psk` | yes (GPLv3 add-on) | experimental client-local | Isolated `rustyrig-modems-gpl3` executable; BPSK/QPSK31/63/125, DATAHEX/START/END, FD5 gated entirely by host/PTT graph |
| `rrmodem-olivia` | yes (GPLv3 add-on) | experimental client-local | Isolated `rustyrig-modems-gpl3` Olivia worker, TX through separately authorized host route |
| `rrmodem-ft8` | yes | no | ft8_lib worker, 16 kHz input; timing/resampling/real-RF tests first |
| `rrmodem-aprs` | yes | no | Dire Wolf 300/1200; server native-HQ 9600, client 9600 missing native-rate source; KISS/AX.25 path already exists |
| `rrmodem-wefax` | yes | no | 96-pixel bounded line packets, shared image viewer; improve APT phasing/skew and live testing |
| `rrmodem-sstv` | experimental | no | Martin M1 VIS, progressive 64-row prefix decoding, shared viewer; live RF and redistribution license need verification |
| `AMTOR-B` (shared `rrmodem-navtex`) | yes (synthetic header-free CCIR476 FEC text tests) | **no** | AMTOR-B is general broadcast FEC, 100Bd/170Hz, not NAVTEX's required ZCZC framing; AMTOR-A ARQ remains outstanding |
| `rrmodem-navtex` | yes (synthetic full-message / DX-RX FEC tests) | **no** | Native CCIR476 at 100 baud/170Hz shift, ALPHA/REP phasing, 4-of-7 letters/figures, 5-slot duplicate repair, typed NAVTEX message fields, FD4 16/44.1/48k; live RF, AFC and bit-clock synchronization remain |
| `rrmodem-contestia` | yes (same-library authentic FEC roundtrip) | **no** | Separate `rustyrig-modems-gpl3` Jalocha 6-bit mode, 8/250,16/500,32/1000 synthetic text at 16/44.1/48k FD4 with anti-aliasing resampler; external fldigi/capture tests and live-RF remain |
| `rrmodem-thor` | yes (THOR8/11/16 synthetic IFK+ FEC text RX) | **no** | Separate 18-tone IFK+ THOR4/5/8/11/16/22 with reverse, K7 FEC, depth-10 interleaving, native 16/44.1/48k PCM; **experimental**: no AFC, fldigi live-RF validation, secondary channel or images |
| `rrmodem-domino` | yes (synthetic 18-tone IFK+ character tests) | **no** | Optional `rustyrig-modems-gpl3` DominoEX5/11/16/22, forward/reverse, 16/44.1/48k FD4, full Varicode text RX; off-air sync/AFC and fading remain |
| `rrmodem-mfsk` | yes (synthetic carrier/clock tracking and FEC text tests) | **no** | 16-tone MFSK16/32/64 at 15.625/31.25/62.5 Bd, Gray, depth-10 deinterleave, K7 rate-1/2 Viterbi, standard Varicode; preamble lock and MFSK16 AFC/early-late clock loop; faster-mode AFC and real RF remain |
| `rrmodem-throb` | yes (six synthetic modes + reverse + burst-reacquire tests) | **no** | Optional GPLv3 worker; Throb1/2/4 and ThrobX1/2/4, native 16/44.1/48k FD4, bounded quality metric; AFC/live RF not verified |
| `rrmodem-ifkp` | yes (experimental synthetic RX) | **no** | Optional GPLv3 33-tone IFKP 0.5/1/2 text decoder, native 16/44.1/48k FD4; AFC, picture RX and independent real-air interoperability remain |
| `rrmodem-fsq` | yes (experimental synthetic RX) | **no** | Optional GPLv3 33-tone FSQ 1.5/2/3/4.5/6 text RX, native 16/44.1/48k FD4; directed-message framing and real-air verification outstanding |
| `rrmodem-pi4` | yes (known OZ7IGY reference + synthetic full-minute sequence) | **no** | Separately GPLv3-packaged 146-symbol / 6 baud PI4 4-FSK **known-beacon matched detector**, native 16/44.1/48k FD4; not yet an arbitrary-call decoder or live-air verified |
| `rrmodem-rsid` | yes (primary+extended synthetic identifier tests) | **no** | Optional GPLv3 202-label Reed–Solomon identifier detector: reports signaled mode ahead of a transmission, does not actually decode identified payload; AFC, wideband detection and real-RF pending |
| `rrmodem-cw` | yes (15/20/30 WPM synthetic Morse) | **no** | Original GPLv2 CW/MCW 5–60 WPM fixed timing, native 16/44.1/48k FD4; off-air adaptive speed/AFC future |
| `rrmodem-hell` | yes (synthetic OOK image tests) | **no** | Original 122.5 baud FeldHell receive-only worker, 16/44.1/48k FD4, bounded progressive 14-row image columns, GTK raster + server subscriptions; live RF, AFC and horizontal timing validation pending |
| `rrmodem-rtty` | yes (synthetic ITA2 tests) | **no** | Native 45.45/50/75/100 baud, 170/425/850 Hz shift, reverse, tunable mark, 16/44.1/48k FD4; CI waveform/figure/capture tests; live RF and AFC remain |
| `rrmodem-multimon` | yes (synthetic DTMF verified) | **never** | External multimon-ng, bounded JSON records, FIR conversion 16/44.1/48k→22050, selectable demods, mock and real-backend DTMF CI tests at all three rates; live RF testing pending |

Client core supports eight local decoder slots and currently registers twenty-one RX engine names. Remote subscribed events and `modem.decode` already exist; map markers are keyed by band and mode. `ttyMODEM` is a virtual serial/application interface, **not an audio pin**. The existing worker ABI uses fd0 application input, fd1 decoded output, fd2 diagnostics, fd3 control, fd4 RX PCM, fd5 TX PCM. Do not confuse an existing descriptor with a fully implemented server-side PTT lease (see dsp-workers.md).

The client now uses a common, compile-time-safe inventory in
`inc/rrclient/modem.capabilities.h` for worker executable lookup, TUI
engine choices, native PCM support, raster/text handling and TX policy.
Its default-deny TX bit is tested in standalone CI; **only the separately packaged open-protocol
PSK/Olivia** keep the previously available experimental TX capability.
Remaining hard-coded per-engine configuration remains in the option
validator; server exports still classify workers by command name.
Versioned mode presets, licensing metadata and server-side authorization
should be added to the registry as follow-up work. Existing
`rrmodem-aprs` has a reusable adapter model.

## Mode-family backlog (do not duplicate existing workers)

| Priority | Family | Additions | Candidate reuse | Input / TX |
|---|---|---|---|---|
| P0 | Signaling | DTMF, EAS/SAME, ZVEI, CCIR/EEA/EIA, POCSAG, FLEX, GSC, CLIPFSK, FMSFSK, UFSK1200 | multimon-ng | Demodulated PCM / RX |
| P0 | Packet | FX.25, IL2P, advanced AX.25 framing, KISS tools | extend existing Dire Wolf wrapper | PCM or native-rate HQ / RX first |
| P1 | Legacy TOR / AMTOR | **AMTOR-B implemented** (shared SITOR-B/CCIR476 RX, generic text, normal/reverse), **AMTOR-A ARQ** outstanding (3-character block timing, selective repeat/ACK semantics, monitored RX only first) | `rrmodem-navtex` CCIR476 table and 100-baud/170-Hz FSK | 7-bit 4-of-7 and mode-specific framing; TX protocol only until explicit RF/PTT safety review |
| P1 | Throb + ThrobX | THROB1/2/4, THROBX1/2/4; one/two simultaneous tones, 9-tone and extended variants; slower symbol timing and distinct character mapping | per-tone Goertzel/FFT blocks, sample-clock acquisition | RX-first with independent test waveforms, future TX shared symbol alphabet |
| P1 | THOR | THOR5/8/11/16/22 first; IFK+ 18-tone differential mapping, **MFSK Varicode + convolutional FEC + interleaver**, separate from unprotected DominoEX | DominoEX IFK+ carrier, MFSK FEC/Varicode and interleaver | RX-first; independent fldigi interoperability before release as live-ready |
| P1 | HF keyboard | CW (multimon available), PSK extensions, Olivia presets, Contestia extensions (initial RX implemented), MFSK extensions (MFSK16/32/64 RX implemented), DominoEX (initial RX implemented), THOR, MT63, Throb; **RTTY ITA2, FeldHell and MFSK16 text RX implemented separately** | fldigi DSP or independent worker APIs; check licensing | Narrow audio / open TX eventually |
| P1 | Timed weak signal | FT4, WSPR, FST4/FST4W, JT65/JT9/JT4, Q65, MSK144 | WSJT-X / ft8_lib where possible | Timestamped audio / RX first |
| P2 | Digital voice | FreeDV, M17, DMR, P25, D-STAR, YSF, NXDN, dPMR, TETRA | codec2/FreeDV, DSD-family | PCM or IQ/discriminator; RX first |
| P2 | Aviation / maritime | AIS, ADS-B, UAT, ACARS, VDL2, HFDL, NAVTEX enhancements (baseline RX implemented) | AIS-catcher, readsb, dumpvdl2, xng | often wideband IQ / RX |
| P3 | Satellite / telemetry | weather imagery, radiosondes, amateur telemetry, rtl_433 sensor families | SatDump, rtl_433 | IQ or specialty audio / RX |
| Research | Other | ARDOP, JS8, open Winlink-compatible paths; receive-only proprietary recognition | independent legal/technical review | Never proprietary TX |

No assumption that all candidate projects provide stable libraries, acceptable licenses, or turnkey mode coverage. Validate each before shipping. Do not claim CTCSS/DCS is supplied by multimon-ng; it needs a separate block/decoder.

## multimon-ng implementation plan (first new integration)

**Objective:** Add `rrmodem-multimon` as a **single RX-only worker implementation** whose selected demodulator(s) appear as convenient independent patchbay blocks, e.g. `modemN.multimon.pocsag1200`, `modemN.multimon.dtmf`. Use user-friendly labels in the UI. One block can select a single demod or a named group (e.g. POCSAG 512/1200/2400); multiple blocks on the same source should share one upstream PCM tap and, where feasible, one multimon-ng process running multiple `-a` decoders, with results tagged by the originating demod.

**Confirmed upstream names:** `POCSAG512`, `POCSAG1200`, `POCSAG2400`, `FLEX`, `FLEX_NEXT`, `GSC`, `EAS`, `UFSK1200`, `CLIPFSK`, `FMSFSK`, `AFSK1200`, `AFSK2400`, `AFSK2400_2`, `AFSK2400_3`, `HAPN4800`, `FSK9600`, `DTMF`, `ZVEI1`, `ZVEI2`, `ZVEI3`, `DZVEI`, `PZVEI`, `EEA`, `EIA`, `CCIR`, `MORSE_CW`, `DUMPCSV`, `X10`. Not every installed version contains every name: interrogate the installed executable and only advertise verified capabilities. Avoid presenting test/visualization modes like `SCOPE` as useful message decoders.

### Block contract

- **Inputs:** `audio.in` S16LE mono, with declared actual 16/44.1/48 kHz sample rate; optional `source.metadata` inherited from upstream. `FSK9600` must be checked against the true native-rate source; never fake it via upsampling 16 kHz.
- **Outputs:** `decode.events` (bounded structured records), optional `packet.out` for validated frame-producing demods, `status` / `health`; no `audio.tx`, `ptt` or rig-control outputs.
- **Parameters:** mode/multiselect, polarity (where relevant), filters, sensitivity, charset, log privacy, capture metadata and source/decoder identity. Use discovery-driven widgets and safe settings validation.
- **Process:** `rrmodem-multimon` consumes fd4 PCM; converts from 16, 44.1 or 48 kHz directly to multimon-ng's 22,050 Hz input rate, using the shared band-limited resampler rather than integer duplication or a box filter. Spawn multimon-ng directly with a fixed argv array (no shell), raw stdin and captured stdout/stderr; keep fd0 for app commands and fd3 for supervision as with the existing ABI. Do not open a sound device.
- **Events:** parse and classify upstream stdout *without assuming output lines are fixed or stable across versions*. Preserve a sanitized bounded raw record and mode plus UTC capture timestamp, RF frequency, audio offset, source, decoder ID, payload type, confidence if measured (never invent SNR). Do not infer a callsign or position from arbitrary pager text.
- **Sharing:** multiple demods on one audio source may share a single resampler/multimon process; only merge where sample format, actual source, timestamp domain, configuration and privacy policy match. Dynamic reconfiguration may require a short safe restart; preserve independent visual block and event identities.
- **Security:** constrained executable paths, argv whitelist, bounded buffers, nonblocking queues, output rate limits, controlled restarts and explicit drop counters. Do not leak captured pager/private payloads into cluster/global decode feeds by default.
- **Lifecycle:** graph add/remove/edit, reload/restore, server and local client parity; source loss/reconnect must reset decoder state without wedging the graph or leaving a false “Connected”.
- **Avoid duplicate APRS:** use existing `rrmodem-aprs`/Dire Wolf for APRS and packet framing; `AFSK1200` in multimon is useful for generic signaling/testing, not a replacement for the current AX.25 pipeline.

### Patchbay interaction and diagram

```mermaid
flowchart TD
  A["Receiver: online SDR / cluster slice / real rig / recording"] --> B["Patchbay source PCM / IQ with timestamps"]
  B --> C["Shared PCM fanout and format negotiation"]
  C --> D["Multimon adapter; sample-rate conversion"]
  D --> E["Demod blocks: POCSAG / FLEX / DTMF / SAME / ..."]
  C --> F["Existing workers: FT8 / PSK / Olivia / APRS / WEFAX / SSTV"]
  E --> G["Unified modem.decode event bus"]
  F --> G
  G --> H["Terminal / image / map / RustyScript / local archive"]
```

Expected UX: Add → Modem → multimon-ng → choose one or several demods → place near the source → auto-plumb RX PCM only when auto-routing is active. Show one block per demod for flexible layout, with optional grouped multi-demod block. Show unavailable demods as disabled with explanation, not as functioning blocks. Matching decoder events appear in the normal Terminal with source, mode, time and frequency, and can be filtered separately.

### Native soundcard modem input implementation

The client now offers primary `src.client.dsp0` (existing 16 kHz
voice/compatibility capture) and `src.client.dsp0.hq` (native-rate RX tap),
plus `src.client.<stable-device-id>.hq` for selected secondary capture
devices. A high-rate tap is an on-demand, dedicated fwdsp capture endpoint
started only while a modem is wired to it. Each source publishes the
correct clock; multimon's worker command declares the same clock and
restarts when a graph edit changes that rate. The original 16 kHz voice,
modem, and TX paths are not silently changed.

The server's existing physical 44.1/48 kHz rig capture fanout admits
`rrmodem-multimon MODE 44100|48000` when the corresponding HQ modem
input is **explicitly patched**. Low-rate legacy PCM is refused for
those workers. Native-rate contracts are independently tested in CI.
This is not a promise that every ALSA/Pulse device can open twice at
different rates: such failures must be reported to the operator, and a
future shared tee after native capture would improve hardware efficiency.

### Acceptance tests

1. A deterministic signed 16-bit audio fixture for each enabled demod, plus negative/noise-only fixture; validate decoded payload and rate of false positives.
2. End-to-end recording.playback → patchbay → multimon → events → terminal/script. Store freely redistributable **generated** fixtures in `rustyrig-testdata`, reachable via recording window Home and browser.
3. 16 kHz → native supported rate conversion with calibrated tone/frequency tests and bounded latency; record drift/discontinuity behavior.
4. Parallel demods on one tap; dynamically add/remove a demod while keeping the source and other demods running or restarting deterministically.
5. Simultaneous standalone client and rrserver routing; no duplicated hardware ownership; server can publish permission-controlled metadata.
6. Slow/crashed worker, malformed/oversize stdout, missing binary, missing permissions and source reconnect: no blocking audio thread, no unbounded memory, no stale Connected status.
7. Ensure no `ptt` or `audio.tx` pins, no TX commands and no path through a generic trigger that could accidentally key the rig.
8. All existing PSK, Olivia, FT8, APRS, WEFAX and SSTV tests continue to pass.

### Delivery increments

- [ ] P0: add worker descriptor registry / capability discovery; register existing six engines without behavior regressions.
- [x] P0: implement multimon worker, bounded output parser, explicit 16/44.1/48k→22050 anti-aliased resampling, and event tagging. Other arbitrary sample rates are still unsupported.
- [x] P0: expose DTMF, EAS, POCSAG and FLEX along with selected additional upstream modes; add a mock PCM/JSON test and a generated DTMF recording fixture. GitHub Actions installs real multimon-ng and verifies DTMF decoding at all three input rates. Off-air RF performance remains unverified.
- [ ] P0: graph UX: local patchbay/manager offers multimon choices and existing modem RX source routing; verify server editor add/persistence, grouped worker sharing and automatic plumbing.
- [ ] P1: selectively add other supported multimon demods and protocol-specific event parsers.
- [x] P1: implement native, open RTTY/Baudot RX with 45.45/50/75/100 baud, 170/425/850 shift, reverse, high-rate soundcard PCM, independent synthesized noise/offset/FIGS tests and a rustyrig-testdata WAV.
- [x] P0: centralize fourteen RX engine names, TX permit bits, image output and native PCM flags in a shared capability registry, backed by standalone TX default-deny tests.
- [x] P1: implement header-free AMTOR-B receive mode on top of the NAVTEX CCIR476 worker (normal/reverse, FEC repair and original WAV), sharing the executable safely; AMTOR-A ARQ remains separate.
- [x] P1: extend the shared MFSK FEC/Varicode RX worker to MFSK32 and MFSK64, including normal/reverse presets and testdata WAVs; separate faster-mode AFC and off-air checks remain.
- [x] P1: add a separately GPL-3+-licensed DominoEX 18-tone IFK+ RX worker (5/11/16/22, normal/reverse), independent synthetic varicode audio tests, package and Routing integration; live HF qualification remains.
- [x] P1: implement native RX-only SITOR-B NAVTEX with CCIR476 alphabet, phasing, 100-baud FSK, five-slot diversity repair, structured message metadata, and independently generated playback fixture. Clock sync/AFC and off-air verification remain.
- [x] P1: integrate GPL-3+ upstream Jalocha Contestia decoder as isolated RX-only worker, add 8/250, 16/500, 32/1000 presets and real six-bit FEC roundtrip tests; independent real capture cross-test remains.
- [x] P1: decode MFSK16 text with native 16-tone Goertzel RX, Gray mapping, 4x4x10 deinterleaving, K7 Viterbi and MFSK Varicode; 16/44.1/48k and reversed polarity verified with an independently generated WAV, reusable protocol table for future encoder; no TX support.
- [x] P1: add native FeldHell OOK receive worker; transport bounded progressive raster columns through normal local/remote decode events, render in GTK, and bundle freely generated playback test WAV; share 122.5-baud pixel ordering with future encoder in `modems/hell/hell-protocol.h`.
- [ ] P1: improve existing worker validation, extend packet/weak-signal decoders with no duplicate managers.
- [ ] P2: IQ/discriminator-source capability discovery and digital voice / aviation blocks.

### RTTY/Baudot implementation and limits

The new `modems/rtty/rrmodem-rtty.c` is a native C receive-only worker.
An asynchronous ITA2 state machine finds SPACE start bits, samples
five LSB-first Baudot bits and validates the MARK stop interval. Two
coherent AFSK filters select mark and space from the actual source clock.
The preset also accepts reversed polarity; FIGS/LTRS shift codes are
decoded in the receiver, not post-processed as invented ASCII.

The worker uses the same FD4/FD1 contract as existing modems, without
fd5/TX or any PTT lease. The client patchbay has individual RTTY baud /
shift / reverse choices, the modem supervisor attaches the correct
16/44.1/48 kHz clock and emits `modem.decode`; the server can advertise
the worker and route real physical HQ PCM to its explicitly connected
input. An independently generated `rtty-45-baudot-cq.wav` comes from
the `rustyrig-testdata` recording generator. The RTTY workflow checks
carrier offset, noisy PCM, rate changes, ITA2 letters/figures, unsupported
arguments and silence. Optional `A` mode presets perform bounded initial
frequency acquisition at up to ±75 Hz around the configured mark, replay
all buffered samples, and report the acquired mark frequency in JSON.
Synthetic tests recover up to ±55 Hz offsets on 16/44.1/48k sources.

**Still outstanding:** over-the-air validation, continuous AFC / long-term
frequency-drift tracking (bounded ±75 Hz **initial acquisition** now exists
using a half-second buffered pre-roll), true single-device capture fanout to avoid
double opens, parity/ASCII variants, SITOR-B/NAVTEX, shared multi-decoder
worker inventory/registry, and a full application integration build on
the supported Linux distributions. No RTTY TX capability has been added.

### MFSK16 receive baseline

`modems/mfsk/rrmodem-mfsk.c` uses FD4 native-rate audio, detects the
16 standard MFSK16 tones, deinterleaves four coded bits per symbol,
decodes a rate-1/2 K7 convolutional stream and parses IZ8BLY MFSK
Varicode into printable text. `modems/mfsk/mfsk16-protocol.h`
provides reusable Gray, FEC and Varicode constants for a later
encoder (not currently authorized).

The test signal is **independent** of the C receive implementation:
`modems/tests/mfsk_worker.py` synthesizes real 16-tone, FEC/interleaved
PCM at all supported source clocks and checks actual recovered text.
The separate `tools/generate-modem-testdata.py` emits a packagable
`mfsk16-cq-test-599.wav` verified by the same decode test.

**Update (2026-12-04):** the receiver now has a burst/acquisition
buffer, bounded ±60 Hz frequency search using MFSK's known
zero-symbol preamble, a continuous decision-directed AFC correction,
an early/late symbol-clock recovery loop and burst-idle reset.
The expanded synthetic tests recover full text despite ±24–32 Hz
frequency error, gradual drift, fading, fractional-symbol onset,
and ±700–800 ppm clock error at 16/44.1/48 kHz. Metadata
`afc_hz`, `tuned_center_hz`, `timing_adjust_samples` and `locked`
is included with decode events and visible in the GTK Terminal.

**Remaining before live HF RX should be claimed:** live/recorded fldigi
cross-decoding, robust multipath and fading tests, soft Viterbi
metrics, preamble-free mid-message lock, wider frequency acquisition,
and MFSK image reception. Initial lock still requires an MFSK16
zero-symbol preamble; these synthetic results are not proof of
general-purpose arbitrary remote SDR decoding.

### TX-ready mode architecture (not a TX implementation)

For every new open RX modem, keep these contracts independent:

1. **Wire format:** a portable, versionable protocol module specifying
   symbol timing, framing, mapping tables, polarity and normalization. RTTY
   has ITA2 and FeldHell has `hell-protocol.h` with the on-air scan order.
2. **Pure DSP:** the receive demodulator consumes declared-rate FD4 audio;
   an eventual encoder separately emits declared-rate FD5 mono PCM. Neither
   implementation opens a sound card, controls CAT, or asserts PTT.
3. **Capability metadata:** `inc/rrclient/modem.capabilities.h` now
   supplies the thirteen distinct RX executables and fourteen engine names, native-rate/raster
   flags and a default-deny TX encoder bit. The client core and TUI use
   this same inventory, with `modems/tests/modem_capabilities.c`
   exercising the allowlist without third-party dependencies. Expand
   it later with validated mode presets, licensing metadata, declared
   output content types, rate ranges and server privileges. **No new
   decoder automatically receives TX authority.**
4. **Route and safety:** reuse current modem-owned TX PCM, confirmed rig
   PTT state, TX watchdog, and duplex/audio graph permission checks;
   a decode event alone never authorizes a TX route. Server-owned TX
   currently has a separate authorization path to finish.
5. **Offline reference fixtures:** keep an independent modulation-only
   test generator that emits portable WAVs; require worker roundtrips at
   supported rates, no-TX regression checks, representative noise/tuning
   variations and future PTT-off/failure tests before enabling transmit.

FeldHell's receiver **prints a raster**; it has no OCR or text decode,
and a future TX path would need a carefully licensed full glyph set
and pulse shaping. The new `feldhell-cq-test.wav` fixture is based
on an independently authored minimal test font only.

## Candidate upstream references

- multimon-ng: https://github.com/EliasOenal/multimon-ng — GPL-2.0, raw stdin and concurrent demods; check runtime `-a` list.
- multimon-ng manpage: https://man.archlinux.org/man/multimon-ng.1.en
- Dire Wolf: https://github.com/wb2osz/direwolf — existing RustyRig APRS adapter.
- fldigi: https://github.com/w1hkj/fldigi — wide-ranging HF keyboard modem reference.
- WSJT-X: https://wsjt.sourceforge.io/wsjtx.html — weak signal family.
- FreeDV / codec2: https://github.com/drowe67/codec2
- SatDump: https://github.com/SatDump/SatDump
- rtl_433: https://github.com/merbanan/rtl_433
- DSD-family digital voice projects require protocol/vocoder/license checks before selection.

This plan is intentionally technology-focused; it is **not** a claim of completed implementations or of RF qualification.

## OZ7IGY VHF/UHF/SHF beacon reception

`config/radio.channels.json` supplies twelve dedicated **OZ7IGY** USB
receive-only memories at the station's official current nominal carriers:
28.271, 40.071, 50.471, 70.071, 144.471, 432.471, 1296.930,
2400.930, 3400.930, 5760.930, 10368.930 and 24048.930 MHz.
The stored VFO dial is 800 Hz **below** each RF carrier, keeping the
PI4 burst centered near 800 Hz audio. Notes preserve the exact nominal
frequency, grid `JO55WM54`, CW/PI4 details and source. All entries
have `tx_power=0`; tune actions never engage PTT. Existing users get
only missing OZ7IGY records added to the channel library, without
overwriting operator-edited entries.

Run the GPLv3 `rrmodem-pi4 OZ7IGY 800 16000` receive worker to
recognize the 146-symbol PI4 identifier, then the GPLv2
`rrmodem-cw 12 800 16000 250` or `400` for the FSK Morse callsign
and locator. A full 60-second synthetic receive reference resides
exclusively in optional `rustyrig-testdata`, including carrier.
PI4 currently matches a **known expected call**, not arbitrary PI4
messages, and neither worker has TX authority.

See <https://www.oz7igy.dk/> for the station and
<https://rudius.net/oz2m/ngnb/pi4.htm> for the published PI4 specification.
