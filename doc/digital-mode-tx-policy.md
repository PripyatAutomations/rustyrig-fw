# Digital RX/TX eligibility and decoder backlog

This file is the conservative design policy for RustyRig's amateur-radio
digital-mode support. The [amateur mode list](https://en.wikipedia.org/wiki/List_of_amateur_radio_modes)
is a discovery aid, not a declaration that every protocol can be sent
legally or that every voice codec is open.

## Licensing baseline: GPLv2-compatible code only

RustyRig's project licensing baseline is GPLv2. New decoder source,
tables and dependencies must be original GPLv2-compatible material or
used under an expressly verified compatible license. **Do not copy GPLv3+
source, character tables, tests or adaptations into the GPLv2 codebase.**
Public protocol descriptions, standards and independently measured on-air
behavior may guide original implementations, subject to applicable rights.
A standalone GPLv3 helper is not an automatic exception to this project's
licensing policy: obtain maintainer approval before proposing one.
DominoEX, Contestia, Throb/ThrobX, Olivia and the conservatively
GPLv3-classified libpsk integration are built by the independent
rustyrig-modems-gpl3 source package. The GPLv2 core retains only
launcher policy and mode metadata, and does not link or ship those workers.

## Default-deny TX contract

* Every new worker is receive-only by default. FD4 accepts PCM; FD1 emits
  bounded typed decode records. A receive worker **must not** open FD5,
  key PTT, change a rig's TX VFO, or open a transmitting sound device.
* `RR_MODEM_CAP_TX_AUDIO` is an **explicit, reviewed allowlist bit**. The
  `modems/tests/modem_capabilities.c` gate must be updated with a deliberate
  protocol-by-protocol review before that bit can be granted. An RX mode
  never acquires TX capability just because its decoder supports coding.
* For amateur-band TX, require a publicly documented, implementable protocol,
  implementation licensing that permits distribution, and an independent
  legal/regulatory and band-plan check for the operator's jurisdiction,
  frequency, bandwidth and station authorization. Public documentation,
  open-source *software* and freedom to transmit are three different tests.
* Proprietary/restricted technologies may receive **only** when legally
  permissible and implementable without unlawfully bypassing access controls.
  Do not add their encoders, TX waveform output, TX presets, or PTT routes.
  A receive decoder does not assert the legality of a transmission.
* Even an eligible open TX encoder stays behind separate user confirmation,
  TX-enabled setting, hardware/graph PTT controls, transmit privileges,
  watchdog timeout and RF-band checks. The RX event path must not key PTT.
* Tests may synthesize waveform *fixtures* for receive verification; keep
  these generator functions inaccessible to the live FD5/PTT path.

## Shared architecture for later open-mode TX

Keep waveform detection/demodulation, timing/AFC, framing/FEC, text/image
decoding and event generation as separable layers. Protocol codewords and
FEC constants should be reusable by **separately authorized** future
encoders; receive workers must stay passive. A central mode registry should
eventually own presets, rates, required bandwidth, event type, licensing
metadata, RX maturity, and TX eligibility rather than duplicating the same
logic across CLI, patchbay and manager.

## Candidate receiver families

| Family | RX direction | TX policy |
| --- | --- | --- |
| CW / MCW | Audio-tone keyed Morse, variable WPM; initial fixed-speed decoder available | Open protocol; could be reviewed for TX later |
| Throb / ThrobX | 2-of-9 and 2-of-11 multitones, raised-cosine pulses, narrow AFC | Open/documented modes; possible future TX after review |
| MT63 | FFT multitone, deep interleave and framing | Open/documented; future TX review |
| QPSK31/63, PSK63/125 | Reuse PSK timing, soft FEC and framing where compatible | Open mode variants; future TX review |
| AMTOR-A | CCIR476 plus ARQ link state, time/slot synchronization | Future TX only after interactivity/PTT safety review |
| JT65/JS8/FSQ, FSK441 | Decode and structured reports, clarify mode-specific protocols | Per-protocol review; avoid assuming decoder reuse |
| M17 / FreeDV | Open digital voice via Codec2 or other legitimately available vocoders | Future TX only with protocol/codecs/license/regulatory review |
| DMR, D-STAR, NXDN, Fusion, P25 | FSK/GMSK demod, frames and metadata, optional lawful vocoder RX | **RX only** for proprietary/restricted vocoders and encoders |
| PACTOR-II/III/IV, closed transport variants | Only lawful passive analysis/decode where feasible | **No TX** without a demonstrably open and lawful protocol |
| Other proprietary modes | Passive RX only, with clear origin and provenance | **No TX** |

## Verification levels

1. Compiles with `-Wall -Wextra` on supported toolchains.
2. Standalone independent waveform tests pass at all promised PCM rates.
3. Integrated CLI, routing, modem manager, event dispatch, package install
   and CI safety tests pass.
4. Independent reference implementation (for example fldigi) waveforms
   decode correctly, in both polarities where relevant.
5. Off-air RF testing establishes realistic AFC, drift, multipath and weak
   signal behavior. Do not call a worker interoperable based only on its
   synthetic fixture test.

References: fldigi source and user manual, original protocol documentation,
and the Wikipedia amateur-mode overview. Preserve upstream attribution and
license boundaries when adapting implementations.
