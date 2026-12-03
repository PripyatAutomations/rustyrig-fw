# Remote SDR providers: protocol-first implementation plan

RustyRig separates **where a receiver is listed** (server-owned SDR
directory) from **how it is connected** (rrbridge/rrsdr backend). A radio
brand must not imply a wire protocol, and a directory listing is not
permission to retune another operator's hardware.

## Existing implementations

| Protocol | Receiver examples | Integration |
| --- | --- | --- |
| KiwiSDR | KiwiSDR public receivers | Native `rrbridge-kiwi` |
| OpenWebRX / OpenWebRX+ | OpenWebRX hardware profiles | Native `rrbridge-openwebrx`; server-cached provider directory |
| RustyRig Cluster SDR | RTL-SDR on rrserver / rrsdr | Server-owned slices; independent codec/transport |

Server-owned OpenWebRX snapshots now use independent 24-hour caches and
the same authenticated, paged, verified catalog protocol as Kiwi.
Clients use the server copy instead of separately downloading the upstream
directory. Linked rrserver authority election remains to be implemented.

## Next protocols (not yet advertised as operational bridges)

1. **Airspy SpyServer (`spyserver://` or `sdr://`)**, first priority:
   The public machine-readable listing is
   `https://airspy.com/directory/status.json` (independently referenced by
   SDRangel). The editable source preset and bounded metadata JSON adapter recognize
   it. rrserver maintains an independent SQLite snapshot, distributes paged
   digest-verified catalog chunks, and clients preserve their own cache.
   The **native IQ/FFT bridge is not implemented**, so this data is visible
   only as metadata and cannot yet start a receiver.
   Airspy R2/Mini and HF+/Discovery, plus other hardware hosted by SpyServer.
   Default TCP 5555. The server delivers independently retunable, decimated
   **complex I/Q** and a separately subscribed spectrum. It is not an
   OpenWebRX audio/WebSocket session. Implement protocol/version/capability
   negotiation, narrowest permitted IQ subscription, gain/center tuning
   restrictions, IQ sample-format conversion, actual sample-rate metadata,
   timeouts, and waterfall without unnecessarily requesting full RF IQ.
   A tuner moves only when the upstream permits it; show its supported
   tuning range and whether control is locked by other listeners.

2. **SDR++ Server (`sdrpp://`)**, TCP 5259: a general remote SDR
   source for hardware supported by SDR++. IQ stream, selectable format,
   separate demod/slicer in RustyRig. This differs from SpyServer; do
   not equate their wire formats.

3. **SoapyRemote (`soapyremote://`)**, typically port 55132: flexible
   for SDRplay, LimeSDR, HackRF, USRP, Airspy and other SoapySDR modules.
   Requires an optional SoapySDR dependency or a separate worker, not a
   silent hard dependency of every RustyRig install. Enumerate sample
   rates, channels, antennas, gains and RX/TX capabilities before connecting.

4. **rtl_tcp (`rtl_tcp://`)**, normally TCP 1234, and explicitly
   compatible gateways such as `hfp_tcp` for Airspy HF+. Wideband raw IQ
   only; expensive over the public internet. Prefer SpyServer's
   server-side decimation for limited-bandwidth or public receivers.

5. **KA9Q-radio (`ka9q://`)**: RTP multicast/subchannel controls and
   explicit local multicast configuration, not a publicly discoverable
   HTTP receiver. Require source/channel ownership and correct RTP timing.

6. **WebSDR.org**: separate proprietary browser-oriented protocol.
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
