> **Documentation status (2026-12-08):** Retained upstream working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# Receiver discovery and transport-module backlog

RustyRig wants to welcome listeners who do not yet own a radio. A discoverable
receiver is **not** necessarily a receiver that RustyRig can tune or hear.
Preserve that distinction, rather than discarding a useful listing because a
transport module is still missing.

This inventory records both implemented and candidate receiver families. It
is not an authorization to scrape sites or bypass station operators' policies.
Never imply that a browser reference is a JSON/API source. Show name, source,
protocol guess/verified protocol, link, and one of **Native RX**, **Native
RX experimental**, **Browser only**, **Module wanted**, **Access required**,
or **Unavailable**. An operator may opt out or require authentication.

## Live catalog feeds already configured

| Feed | URL | What it finds | RustyRig status |
|---|---|---|---|
| Kiwi/Aether | https://cdn.aethersdr.com/kiwi.json | KiwiSDR, Aether-compatible | Native Kiwi audio + RF waterfall |
| Airspy | https://airspy.com/directory/status.json | SpyServer | Native IQ/audio and FFT |
| FM-DX servers | https://servers.fmdx.org/api/ | FM-DX Webserver | Experimental WFM audio; passive Spectrum Graph snapshots when enabled |
| UberSDR instances | https://instances.ubersdr.org/api/instances | UberSDR | Experimental native Opus and RF spectrum |
| SDR List | https://sdr-list.xyz/api/v1/receivers | Multiple server protocols | Per-entry driver matters; not all protocols supported |
| Receiverbook | https://www.receiverbook.de/map?type=openwebrx | Online OpenWebRX | Experimental bounded server-side HTML metadata importer, no stable API |
| CQDX Kiwi public API | https://cqdx.io/api/v1/receivers/kiwisdr | Published KiwiSDR public receivers | Native Kiwi transport; separate daily cached import; CQDX attribution and as-of timestamp |
| Receiverbook Kiwi | https://www.receiverbook.de/map?type=kiwisdr | KiwiSDR subset of Receiverbook map | Native Kiwi transport; experimental bounded HTML metadata importer |
| SDRx.io | https://sdrx.io/stations.json | Historically mixed stations | Disabled by default: endpoint unreliable; keep cached entries |

The above lists are already represented in the receiver-directory code. Adding
a second feed that indexes the same stations must not duplicate entries.

## Discovery candidates: no automatic native fetch yet

| Directory/reference | URL | Potential family | Next step |
|---|---|---|---|
| Swiss SDR receivers | https://swiss-sdr.ch/en/receivers | Kiwi, OpenWebRX, Web-888, UberSDR | Browser reference unless a documented bulk feed is offered |
| Web-888 map/list | https://www.rx-888.com/web/rx.html | Web-888 / Kiwi compatible | Browser reference; verify Kiwi emulation per host |
| Community SDR map | https://map-sdr.p00lack.cc/ | Mixed receivers | Browser reference; investigate permission for a structured feed |
| Classic WebSDR | https://www.websdr.org/ | WebSDR | Browser reference until a native WebSDR adapter and usable public listing agreement |
| PhantomSDR servers | https://phantomsdr.github.io/servers | PhantomSDR / PhantomSDR+ | Browser reference; check operator-enabled Kiwi compatibility before Native RX |
| Community PhantomSDR list | https://sdr.shbrg.nl/sdr/ | PhantomSDR and others | Browser reference until stable import contract documented |

Do **not** silently treat HTML as an API. If a directory offers a supported
export, add a small provider adapter, bounded refresh and persistent last-good
cache before enabling unattended imports. Retain the original source and
receiver protocol separately. Favor server-owned refresh once per TTL and
source-attributed deduplication over every-client scraping.

## Transport-module candidates

| Protocol/platform | Present state | Module opportunity |
|---|---|---|
| KiwiSDR / Web-888 / operator-enabled PhantomSDR+ Kiwi compatibility | Native | Improve handshake/alternate API detection and waterfall interop |
| OpenWebRX / OpenWebRX+ | Native | Additional frontend/channel protocols where upstream version differs |
| SpyServer | Native | Continue validating IQ and FFT on real sites |
| rtl_tcp | Native IQ, shared DSP audio | Derived RF waterfall from actual CU8 IQ |
| FM-DX Webserver | Experimental WFM MP3 | RDS/RBDS metadata, HD Radio plugin/service selection, scanner/metrics feeds |
| UberSDR | Experimental native | Verify real instances and independently published RF waterfall |
| NovaSDR | Experimental native /audio ADPCM/Opus | Verify actual public upgrades, receiver settings, and /waterfall zstd+CBOR |
| Classic WebSDR | No native transport | Research permissible audio/tune protocol; browser links meanwhile |
| SDRconnect | No native transport | Official SDRplay WebSocket API for audio, tune, remote controls; follow licensing |
| SoapyRemote | Endpoint discovery without verified live media | Dedicated compatible remote hardware/IQ bridge |
| SDR++ server | Endpoint discovery without verified live media | Versioned SDR++ remote stream module |
| KA9Q-radio | Endpoint discovery / cluster-specific work | RTP/RTCP + discovery for suitable operator-exported channels |
| PhantomSDR without Kiwi emulation | No generic native route | Dedicated native transport if operator permits and protocol is documented |

**Prioritize working audio** and a frequency/mode readback before marking a
new module as supported. Then add separately demand-driven RF waterfall if the
upstream can actually provide it. For every transport, keep PCM and spectrum
on independent bounded paths; don't let a slow waterfall stall sound. Where
only demodulated PCM exists, offer a clearly labeled **AF waterfall** (audio
frequencies) instead of inventing a panoramic RF view.

## FM-DX features worth exploring

- **HD Radio / NRSC-5:** See
  https://github.com/Seehed/NRSC5_HDRadio . Discover whether a particular
  FM-DX server publishes plugin status, HD1/HD2/HD3 program selection,
  decoded station identifiers, codec/audio and metadata over permitted
  interfaces. Preserve rights and access controls; don't assume every FM-DX
  tuner supports it. Start with receive-only program metadata/audio support.
- **RDS/RBDS:** PS, RT, PI, PTY, AF, station country and relevant enhanced
  decoder data, when published. Useful for showing radio newcomers what a
  signal actually represents. See
  https://github.com/LucasGallone/RDSExpert-Plugin .
- **Station scan / Spectrum Graph:** The passive RF snapshot importer reads
  cached scans but **never triggers a sweep** of a shared tuner. A distinct
  age-labeled scan-history view is needed; don't repaint stale data as live RF.
  See https://github.com/AmateurAudioDude/FM-DX-Webserver-Plugin-Spectrum-Graph .
- **FM stereo, signal metrics, signal meter and MPX:** Investigate only when
  the server exposes a documented receiver-readable stream. MPX/composite
  and decoded-audio spectra must not be labeled as panoramic RF.
- **Plugin discovery:** FM-DX plugins are optional/versioned; probe explicit
  read-only capabilities instead of hardcoding every feature for all stations.
  See https://github-wiki-see.page/m/NoobishSVK/fm-dx-webserver/wiki/Plugin-List .

## NovaSDR live diagnostic, December 7 2026

Observed at `http://novasdr.iw9gdc.it`: `rrbridge-novasdr` loads, starts,
and the client's RX-source is registered, but repeated early WebSocket closes
produce no initial settings, no PCM, and a client-side 30-second timeout.
This **does not** establish that the SDR is down: transport errors were
previously reduced to the unhelpful message "WebSocket disconnected".

The native `librustyaxe` WebSocket API includes a detailed failure string in
`RR_TRANSPORT_EVENT_ERROR` (e.g. HTTP rejection status, TLS, DNS). The Nova
module now preserves that string, logs the target URL and retry attempt,
reports whether the socket ever upgraded, closes stalled attempts instead of
leaving a dead allocated socket, and reports retry exhaustion. After rebuilding,
consult these exact messages before choosing a fix.

Protocol reference: https://github.com/phasor-labs/NovaSDR/wiki/PROTOCOL
(`GET /server-info.json`, `GET /receivers.json`, WebSockets
`/audio` and `/waterfall`; audio starts with JSON settings then NSDA v2
Opus/IMA ADPCM). The upstream troubleshooting guide notes that immediate
WebSocket closes may mean proxy upgrade headers are missing:
https://github.com/phasor-labs/NovaSDR/wiki/Troubleshooting .

The test URL may redirect HTTP to HTTPS, reject the upgrade, or be temporarily
unavailable; **none of these is confirmed by the supplied log alone**.
Don't disable TLS verification or bypass server authentication to force it.

## Contribution criteria

For a new provider or module, include an upstream documentation URL and
version, a known-good test fixture, station or directory permission assumptions,
timeouts/backoff, source attribution, isolated decoder and bounded-packet
tests, and clear connection status in both Log and GUI/TUI. Prefer a small
`rrbridge-*.so` transport over protocol branches in GTK. Keep discoverability
separate from native availability so directory coverage can grow before the
matching transport modules ship.
