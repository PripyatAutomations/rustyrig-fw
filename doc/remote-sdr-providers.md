> **Documentation status (2026-12-08):** Retained upstream working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# Remote SDR providers: native implementations and transport backlog

> **Status review (December 8, 2026):** Native connector source is present
> for KiwiSDR, OpenWebRX, UberSDR and FM-DX (among other transports), but
> implemented protocol code is not proof that an upstream station accepts
> a connection. The [receiver directory](receiver-directory.md) details
> discovery, currently advertised transports and remaining live tests;
> the [receiver transport backlog](receiver-transport-backlog.md) tracks
> unsupported formats and browser-only references. The historical plan
> below should not be read as the complete current provider inventory.

RustyRig separates **where a receiver is listed** (server-owned SDR
directory) from **how it is connected** (rrbridge/rrsdr backend). A radio
brand must not imply a wire protocol, and a directory listing is not
permission to retune another operator's hardware.

## Existing implementations

| Protocol | Receiver examples | Integration |
| --- | --- | --- |
| KiwiSDR | KiwiSDR public receivers | Native `rrbridge-kiwi` |
| OpenWebRX / OpenWebRX+ | OpenWebRX hardware profiles | Native `rrbridge-openwebrx`; server-cached provider directory |
| UberSDR | Public and operator-approved UberSDR stations | Experimental native `rrbridge/module.ubersdr.c` Opus receive and optional waterfall; upstream live interoperability still under test |
| FM-DX | FM-DX public servers | Experimental native `rrbridge/module.fmdx.c` MP3 receive via ffmpeg; waterfall and HD-FM support are not certified here |
| RustyRig Cluster SDR | RTL-SDR on rrserver / rrsdr | Server-owned slices; independent codec/transport |
| rtl_tcp | rtl_tcp network receiver | Experimental `rrbridge-rtl_tcp` module; CU8 IQ, shared 16k slice |
| SpyServer v2 | Airspy-compatible receivers | Experimental `rrbridge-spyserver` module; decimated IQ and FFT, live validation outstanding |

Server-owned OpenWebRX snapshots now use independent 24-hour caches and
the same authenticated, paged, verified catalog protocol as Kiwi.
Clients use the server copy instead of separately downloading the upstream
directory. Linked rrserver authority election remains to be implemented.

## Experimental IQ bridges (new, live verification pending)

`rtl_tcp://host:1234` and `spyserver://host:5555` are native,
receive-only endpoints handled by separate `rrbridge` modules. The same
versioned IQ FD6 IPC and host-side 16 kHz mono decoder support both a local
client and an rrserver. There is no second `rrbridge-iq` executable.

The first decoder is a **single channel per worker**, not the final
multi-slice resource graph. No protocol module demodulates IQ. Upstream
tuning is command-only because neither protocol provides an unambiguous
hardware readback; SpyServer's `CanControl` flag is respected, and when
upstream tuning is forbidden the client can digitally tune within the
already-received IQ passband.

The SpyServer directory is metadata-only by default. An operator may add
an explicitly authorized SpyServer URL to Favorites and attempt a native
connection, but this must not imply all public listing entries are
automatically connectable. Neither protocol has been confirmed against a
live peer in this development environment. RF fidelity, reconnect behavior,
IQ/FFT compatibility, permissions and true multi-slice fanout still need
end-to-end validation.

## Additional protocols (not yet implemented)

2. **SDR++ Server (`sdrpp://`)**, TCP 5259: a general remote SDR
   source for hardware supported by SDR++. IQ stream, selectable format,
   separate demod/slicer in RustyRig. This differs from SpyServer; do
   not equate their wire formats.

2. **SoapyRemote (`soapyremote://`)**, typically port 55132: flexible
   for SDRplay, LimeSDR, HackRF, USRP, Airspy and other SoapySDR modules.
   Requires an optional SoapySDR dependency or a separate worker, not a
   silent hard dependency of every RustyRig install. Enumerate sample
   rates, channels, antennas, gains and RX/TX capabilities before connecting.

3. **KA9Q-radio (`ka9q://`)**: RTP multicast/subchannel controls and
   explicit local multicast configuration, not a publicly discoverable
   HTTP receiver. Require source/channel ownership and correct RTP timing.

4. **WebSDR.org**: separate proprietary browser-oriented protocol.
   No generic bridge without an explicitly supported site/protocol and
   permission; never scrape third-party WebSDR servers indiscriminately.

## Shared backend contract

- An endpoint has a **protocol/driver** and capabilities, not merely a URL.
- Directory candidates are metadata only; they do not probe, consume a
  remote slot, join a room, or create a backend until selected.
- The remote IQ source feeds the same **IQ -> slicer -> 16 kHz PCM or
  native-rate HQ audio -> codec -> transport** model as `rrsdr`.
  Decimation/reclocking should be explicit and avoid multiple conversions.
- Keep independent streams per receiver/slice and the same VFO widgets,
  FFT waterfall, per-device/slice controls and RX permissions.
- Respect multiple concurrent users. A local VFO control request must not
  retune a shared hardware center without operator authorization.
- Never advertise TX/PTT for a receiver-only remote protocol.
- Reject malformed/untrusted advertised metadata and unbounded frames;
  bound worker reconnect/backoff, bandwidth, sample buffers and queue size.
- Remote directory fetch belongs to one server-side authority per provider
  (with independent snapshot validators/TTL), not every GTK/TUI client.
  A configured network-wide authority and link replication require
  explicit generation/digest propagation.
- Manual endpoints may be explicitly configured before a provider publishes
  an authorized feed. A directory entry alone must not be reported as
  connectable until its native backend is implemented and tested.

## Tests required before enabling each new Connect action

Isolated protocol fixtures, sample format/rate conversion, independent VFO
tuning, reconnect with persisted catalog entry, malformed frames and malicious
lengths, permission/restricted-control behavior, source loss, and
end-to-end audio/waterfall on a live server. Do not claim a new receiver
works solely because its listing appears in the directory.
