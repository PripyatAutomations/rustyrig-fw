> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

## Additional native receive connectors (beta)

A maintained list of **unsupported public directories, browser-only discovery
sources, and candidate receive transport modules** (including HD Radio, RDS,
SDRconnect, WebSDR and NovaSDR) is in
[Receiver discovery and transport backlog](receiver-transport-backlog.md).
A receiver listing remains useful even when RustyRig cannot yet open its
native audio stream; the Directory must label the difference explicitly.

The client-side Receiver Directory now offers **UberSDR** and **FM-DX**
stations alongside KiwiSDR. UberSDR uses the public instance registry at
`https://instances.ubersdr.org/api/instances`; FM-DX uses
`https://servers.fmdx.org/api/`. Configure the feeds under
**Edit Directories…**, refresh the directory, and select an online entry.
With local rrbridge enabled, **Connect** creates a receive-only
`local.sdr.*` source that can feed Routing, recording, or DSP blocks without
an rrserver or a hardware ham rig.

The native UberSDR bridge uses the documented `POST /connection` UUID
registration followed by an authenticated-session `/ws` Opus stream
(protocol v4). It currently supports **USB, LSB, AM, SAM, FM, CWU, CWL**
with demodulated mono PCM. The bridge also supports an optional native
RF waterfall via the upstream spectrum WebSocket; wide IQ remains unsupported. `libopus0` is required at runtime; `libcurl` is required by
the bridge package for nonblocking session registration. This is an
experimental connector: full live upstream and HiDPI/multi-client testing
is still outstanding. Remote station capacity and access restrictions
remain authoritative; a directory listing never overrides a server refusal.

For a private operator-approved endpoint choose **Add SDR → UberSDR**,
enter a plain `http(s)://host:port` URL, and use **Local rrbridge**.
Passwords/session bypass are not yet supported by that dialog. Existing
KiwiSDR operator opt-outs remain enforced. FM-DX uses its experimental
MP3 receive decoder, which requires ffmpeg at runtime.

## Two additional playable KiwiSDR directories

The server-wide public catalog now includes **CQDX KiwiSDR** (published
machine-readable JSON at
`https://cqdx.io/api/v1/receivers/kiwisdr`) and the **Receiverbook
KiwiSDR** map (`https://www.receiverbook.de/map?type=kiwisdr`) in addition
to the existing Aether Kiwi and Receiverbook OpenWebRX feeds.

- Both use the **existing native KiwiSDR transport**. No additional
  `rrbridge` module is needed.
- Each gets a separate source preset in **Edit Directories**, separate
  independent display filter, and the same 24-hour bounded server-side
  cache with last-good snapshot recovery.
- The CQDX adapter uses the documented `source/updatedAt/receivers`
  envelope, validates the base URL, frequency-range units (kHz to Hz),
  latitude/longitude and user counts. Its published counts are from the
  last six-hour source refresh, **not live occupancy**. Attribution is
  `CQDX (cqdx.io)`; https://cqdx.io/terms applies.
- Receiverbook's map embeds a read-only JSON snapshot of listed
  receivers. This is an unsupported HTML integration and may change.
  Never crawl its paginated site or probe individual receivers.
- The platform driver and directory provider are separate: CQDX and
  Receiverbook Kiwi entries are `driver=kiwi`, allowing the usual
  audio, waterfall and operator permission checks. A source listing
  does not override an individual receiver's access settings.
- The existing receiver records use canonical URLs as keys; overlapping
  Aether/CQDX/Receiverbook stations **merge instead of appearing
  several times**. This expands discovery/fallback coverage, not a
  guaranteed count of unique new online receivers.

Both can be disabled independently; existing source-file profiles gain
one-time new presets without losing custom sources or preferences.
The CQDX integration does not scrape the protected Kiwi upstream list
or bypass any operator/site restrictions.

## Receiver directory expansion (December 2026)

We distinguish three cases so the public directory does not silently
promise receiver connections that its native bridges cannot make:

1. **Native, machine-readable public catalogs already integrated:** Kiwi/Aether
   (`https://cdn.aethersdr.com/kiwi.json`), Airspy SpyServer
   (`https://airspy.com/directory/status.json`), FM-DX
   (`https://servers.fmdx.org/api/`), UberSDR
   (`https://instances.ubersdr.org/api/instances`), SDR List
   (`https://sdr-list.xyz/api/v1/receivers`), and the server-cached
   Receiverbook OpenWebRX map integration. SDR List includes several
   independent protocol families, **not** a promise that a given station's
   audio/FFT bridge is implemented. An `OpenWebRX` custom normalized JSON
   mirror is accepted when the operator supplies a trustworthy feed.
2. **Integrated alternative Kiwi public catalogs:** CQDX publishes
   `https://cqdx.io/api/v1/receivers/kiwisdr` (six-hour upstream snapshots,
   unprivileged GET). RustyRig normalizes this feed and the Receiverbook
   Kiwi map into the shared daily cached catalog, with separate source
   presets and visibility filters. These largely overlap the *same*
   Kiwi network as Aether; canonical receiver URLs merge, rather than
   counting duplicate listings as new stations. Receiverbook's embedded
   map JSON remains an experimental, undocumented integration.
3. **Browsable reference directories without a verified, reusable bulk
   metadata API:** `https://swiss-sdr.ch/en/receivers` (curated Swiss
   KiwiSDR, OpenWebRX(+), Web-888, UberSDR),
   `https://www.rx-888.com/web/rx.html` (Web-888),
   `https://map-sdr.p00lack.cc/` (mixed platforms),
   `https://www.websdr.org/` (WebSDR), and
   `https://phantomsdr.github.io/servers` (PhantomSDR).
   Show these as **external browser links/reference sources**, never
   download their HTML into the native JSON catalog or silently crawl
   individual operators. If they publish a documented JSON feed later,
   add a bounded provider adapter with provenance and normal caching.

**FM-DX waterfall:** The optional Spectrum Graph plugin can supply cached,
completed **RF scan snapshots** (not continuous RF FFT) through a read-only
HTTP endpoint. `rrbridge-fmdx` converts new, recent scans to the existing
1024-bin RF spectrum row on demand without asking the shared receiver to
sweep. Audio remains independent of plugin presence, HTTP errors or timeouts.
The regular FM-DX demodulated PCM can also feed an **AF** waterfall; label
that in hertz of audio, not in megahertz of RF. Details and limitations:
[waterfall-sources.md](waterfall-sources.md).

**Public listing versus connection:** Keep the explicit `ext_api` /
operator-permission checks, retain each source's provenance, de-duplicate
identical receiver URLs, and keep Browser-only/unavailable/password-required
entries visibly distinct. An empty or broken provider must retain its
last-good generation rather than appearing as a newly empty directory.

## FM-DX and PhantomSDR-Plus (listener beta)

**FM-DX Webserver:** Choose an online station from the FM-DX directory
or add a manual `http(s)://host:port` endpoint with the **FM-DX**
protocol. RustyRig receives the operator's WFM MP3 audio through the
native `rrbridge-fmdx` module, decodes it with the optional runtime
`ffmpeg`, and publishes 16 kHz mono PCM for Routing and DSP. Its
`/text` connection provides frequency readback and tuning.
A stalled audio connection now closes and retries with a fresh MP3
decoder; this is useful after transient station disconnects and avoids
retaining stale FFmpeg stream state. It remains an experimental beta.

**PhantomSDR-Plus:** Recent versions can optionally expose KiwiSDR
compatibility **on the station's own host and existing HTTP port**.
It is disabled unless the station operator enables
`[kiwi_emulation] enabled = true`. In the Directory, right-click
a PhantomSDR+ entry from SDR List and choose **Connect using
Kiwi-compatible audio + waterfall (if enabled)**. Or use **Add SDR**
and choose **KiwiSDR / Web-888 / PhantomSDR+ (Kiwi protocol)**,
supplying the same station URL. This uses RustyRig's existing Kiwi
bridge for audio, RF waterfall, S-meter and retuning, without
pretending that every PhantomSDR+ server permits it.

**I/Q separation:** These paths are audio-demodulated receives, not
I/Q sources. Keep raw network I/Q on a dedicated SDR-source pipeline
with sample format, rate, frequency and independent DSP routing.
The current `rrsdrbridge/` tree contains DDS-control code; it does
not currently implement that network I/Q ingest path. Neither
FM-DX nor Kiwi emulation should silently convert or mislabel I/Q
streams as 16 kHz mono audio.

## Cluster/local SDR Connect semantics

Local USB and cluster-managed RTL-SDR devices are **not** public Kiwi,
OpenWebRX, or SpyServer receiver URLs. The Directory therefore gives
these entries a single **Connect** / **Disconnect** action, without
Connect Sequential or Connect Random.

- **Cluster SDR room**: a server-advertised `#sdr-XXXXXXXX` row joins
  that **exact** existing room through its authenticated server profile.
  The standard JOIN confirmation and media subscription bring up RX;
  no new slice or rrbridge is created. Disconnect sends PART.
- **Cluster SDR hardware**: a physical RTL-SDR row uses the authorized
  slice allocation/attach dialog. On allocation, the server supplies
  the resulting room and the client joins it. The directory never
  invents room hashes from USB serial numbers.
- **Local RTL-SDR**: a standalone USB receiver uses the native
  `rrsdr` local device dialog. Once running, it exposes the
  `&local-sdr` UI room instead of attempting a remote URL connection.
  A local rrserver retains hardware priority, in which case the
  cluster slice path is used.

Random/sequential fallback remains available for public SDR URL
groups only. Connected and Cluster SDRs can also display the same
live room as separate tree projections; these entries point at the
same room and not duplicate media sessions.

## Editable directory source profiles and connection groups

The GTK SDR Directory has **Edit Directories…** next to its source
visibility filters. This configures the directory *feeds*, not individual
receiver endpoints. Each source has a name, operator group, HTTPS URL,
priority (-1000 to 1000), enabled flag and a type: **Auto-detect**, KiwiSDR,
OpenWebRX, SpyServer, SDR++ Server, SoapyRemote, rtl_tcp or KA9Q.
Auto-detection recognizes known Kiwi/OpenWebRX URL patterns, distinguishes
Receiverbook query types, identifies the Airspy public SpyServer listing,
and recognizes the schema-1 JSON provider envelope. An unknown page cannot be treated as an arbitrary
JSON feed just because it uses HTTPS. The Airspy public listing has a structured endpoint at
`https://airspy.com/directory/status.json` (as used by SDRangel). The
source editor now recognizes that exact path and offers it as the disabled
SpyServer preset. The HTML map is not a feed. The native JSON listing is now normalized
into a **metadata-only SpyServer catalog**. Local clients and rrserver keep
independent SQLite snapshots; a connected client can receive the server's
verified, paginated SpyServer snapshot. The preset remains disabled by default:
enable it explicitly in **Edit Directories…** on the machine responsible for
fetching (the server's service account has its own source-profile file).
SpyServer entries can appear when the Availability filter is active, but
public listings are **metadata-only**, not automatically Connect-capable.
An operator can instead add an explicit `spyserver://host:5555` URL and
try the new experimental native SpyServer IQ/FFT module. It has synthetic
protocol coverage but still requires live receiver testing. Neither the public directory nor the
`fullControlAllowed` field grants permission to retune shared hardware. Explicitly selected
unsupported protocol types are similarly configuration placeholders, not
an excuse to attempt unsupported network/receiver protocols.

Sources are saved in the operator's
`$XDG_CONFIG_HOME/rustyrig/sdr-source-profiles.ini`, with separate
per-account settings for standalone rrclient and headless rrserver
(the latter typically runs as the `rustyrig` user). The highest-priority
enabled, recognized source is used for each implemented feed type; ties
follow list order. Opening the dialog does not fetch anything.
A standalone client can still use the old configured or cached feed when
no source profile file has been saved. A connected client receives verified
Kiwi/OpenWebRX catalog snapshots from its chosen rrserver instead of
independently pulling the same upstream URLs. Both retain local SQLite
caches, so temporary server disconnection does not erase known receivers.
The server fetches, validates and publishes its own catalog; editing the
client's local source profiles does **not** silently alter a remote server.

The SDR Directory also supports **Ctrl/Shift multiselection**, and right-click
**Connect Sequential** / **Connect Random** on selected receivers or any
group. Sequential tries eligible URLs in descending provider-source
priority, with stable ties. Random uses an unbiased shuffle without
repeating an endpoint. Only one attempt runs at a time; it advances on
rejection or timeout and stops when a local bridge reports connected or
the server confirms receiver room attachment. **Random SDR** now tries
subsequent eligible receivers if the first fails. Choose **Cancel Connection
Attempts** to stop a series. Server-profile groups have the same
sequential/random menu, stopping when the connection state reports
authentication/connection success. A server row's right-click **Set Priority…**
sets a per-profile integer stored in the local client DB and used for
sequential group ordering; it does not change credentials or group membership. These are best-effort automatic
fallbacks; they do not probe or validate every receiver in advance.

Under **Favorites**, use **New Favorites Group…** in the bottom toolbar
or right-click the Favorites root to create a group; right-click a group to
delete it. Drag any listed receiver onto **Favorites** to favorite it, or onto
a custom Favorites folder (or an existing receiver inside that folder) to
file or move it there. Dragging onto **Connected SDRs** invokes the ordinary
Connect workflow, not a special connection bypass. These URL-based drops
work across the directory's sorted/filtered tree without reordering its
catalog rows. Right-click one or more receiver entries to
**Move to Favorites Group** as a keyboard/mouse alternative.
Membership is stored separately in
`$XDG_CONFIG_HOME/rustyrig/sdr-favorite-groups.ini`, not in the public
receiver database. Deleting a folder leaves its entries favorited and
places them back under the ordinary Favorites root. Provider refreshes,
server changes and missing-upstream warnings cannot delete these folders.

Current limitations: linked-server authority election/replication, remote
administration of source profiles, production-ready multi-slice IQ routing,
and SDR++/SoapyRemote connectors are separate work. The rtl_tcp and
SpyServer single-slice IQ modules are experimental and not live-tested. The SpyServer catalog normalizer is wired but has
not been validated against a live current Airspy listing in this environment. Unrecognized feeds are not advertised as working receivers.
Connection retry logic has strict compile and selection/metadata tests;
real-radio end-to-end behavior and remote server permission handling still
require integration testing.


# Receiver Directory

Press **Alt-Z** in GTK to open the Receiver Directory, or use
`/receivers`. KiwiSDR is the first provider; the directory, UI, cache and
configuration use generic receiver names. Other WebSDR types need explicit
provider parsers and access rules; they are not silently treated as KiwiSDRs.

The dialog searches name, location, host, grid, contact and hardware. It shows
published users/capacity, API allowance, hardware/limits, antenna, frequency
coverage, available contact information, additional properties and observation
times. Contact information is often absent from the directory; that is shown
as **Not published**, without fetching a receiver's web page or `/status`.

**Show unavailable** is unchecked by default. When unchecked, the
Availability filter hides directory-reported offline/flagged/missing entries,
web-only or unknown API policies, and locally marked Unreachable/Restricted
receivers. **API-limited** KiwiSDRs remain visible: a positive `ext_api`
permits third-party clients even when the operator reserves some channels
for browser listeners. The directory labels them `API limited` and the
connection still respects that operator-defined channel limit. **Favorites are exempt:** saved receivers
remain visible in the Favorites tree (including custom folders) regardless
of their availability status. In the TUI's flat list, favorite entries are
likewise never hidden by this toggle. Geographic and Connected copies still
follow the availability filter. Check Show unavailable to inspect the
unfiltered directory or a hidden connected session. The default filtered
list means "no known obstacle", not "tested reachable" or a guarantee of
an open channel.
**Mark unreachable**, **Mark restricted**, and **Clear report** save local
observations; they do not probe the receiver. Reports remain separate from the
published offline flag and external API policy. Clearing a report cannot
permit a receiver whose operator disabled external API access.

**Connect** requests the selected endpoint through the currently selected,
authenticated RustyRig server. The server reuses an existing matching bridge or
creates a temporary RX-only rig, then the client joins its room. Creating the
rig does not contact the receiver; joining/subscribing supplies demand. Leaving
the room or disconnecting releases the receiver when nobody else needs it.
Temporary rigs expire after sixty seconds without demand, with a default cap of
eight (`websdr.max-temporary`). `websdr.idle-timeout` sets unused rig lifetime
in seconds (1–3600, default 60). Idle source connections are released promptly;
this timeout controls removal of the temporary rig descriptor. Room history
remains ordinary chat history.

**Add to server config** requires `websdr.admin`. The server appends the validated
bridge section and roster entry atomically to its main configuration file.
The receiver is then available to `websdr.listen` users, including after restart.
Saving does not join the room or open audio. **Copy URL** and **Copy bridge
config** remain available for manual configuration; directory coverage fields
are hints, while the connected driver's capabilities remain authoritative.

TUI users can run `/receivers connect <URL>` or `/receivers add <URL>` using a
listed, API-permitted endpoint or an explicit URL outside the cache. Known
directory restrictions remain enforced. The browser supports explicit URL actions
through its connected server, without a local directory cache or import dialog.
Only Kiwi HTTP endpoints are currently supported; endpoint parsing belongs to
the driver provider, while privileges and lifecycle use generic WebSDR names.

In the GTK directory tree, receivers with neither a known continent nor a
known country appear directly under one **Unknown** heading, rather than
**Unknown → Unknown**. If a receiver has no published country but provides
a valid 4/6/8-character Maidenhead grid, the GTK directory can optionally
recover its country from the installed Natural Earth 50m/110m SpatiaLite
country boundaries. It assigns the country only when the **entire grid cell**
falls within a single country polygon; border and coastal ambiguity remains
Unknown. The lookup is offline and cached, and the original catalog's country
is not overwritten. Without installed map-data packages, it simply keeps the
published category. State/province subgroups prefer verified region codes in published
locations. When these are absent, the optional Natural Earth **admin-1**
state/province polygons in the upgraded 50m/110m map packages may classify a
receiver from its Maidenhead grid, but only if the **whole grid rectangle**
is contained in one subdivision of the matching country. Border ambiguity
remains unclassified, and the catalog record is never changed. Map packages
without admin-1 polygons retain the published-region-only behavior.

The **Connected SDRs** heading remembers its last
expanded/collapsed state in the client database, including across directory
refreshes and application restarts. Geographic countries and states use
accordion behavior, closing their expanded siblings when a new sibling opens.

## Fetching and caching

The temporary default is AetherSDR’s JSON mirror. Replace it with our own
mirror before release, or set the URL empty to disable fetching:

```
# [general], or /set keys
receiver-directory.url = https://cdn.aethersdr.com/kiwi.json
receiver-directory.cache =
```

The URL must be a permitted HTTPS JSON mirror. Plain HTTP is accepted only
for loopback fixtures. Direct requests to `kiwisdr.com` and its subdomains are
refused; there is no origin fallback, redirect following, browser impersonation,
CAPTCHA handling, receiver scanning or image loading.
A client-core timer checks the persisted cache deadline every five minutes and
starts a nonblocking HTTPS revalidation when it is due, even if the SDR
Directory tab remains closed. The first check occurs after startup without
blocking GTK. A connected rrserver also maintains its own daily directory
snapshot and clients periodically request that shared catalog. Importing a JSON
file is available through the dialog or `/receivers import <file>`; TUI users
can use `/receivers refresh` and `/receivers` to fetch and list eligible rows.

`RRCLIENT_RECEIVER_DIRECTORY_URL` overrides the URL for development without
changing shipped configuration. A temporary development environment file and
a downloaded snapshot may be kept under ignored `run/`; neither is installed.
The temporary source is the documented AetherSDR JSON CDN. RustyRig still
needs its own permitted mirror before release.

KiwiSDR's maintainer asked AetherSDR to mirror its directory to reduce aggregate
client traffic; see their [integration notes](https://github.com/aethersdr/AetherSDR/blob/main/docs/kiwisdr-public-directory.md)
and [schema-1 contract](https://github.com/aethersdr/AetherSDR/blob/main/docs/kiwi-json-schema.md).
RustyRig implements that published JSON shape independently, with an optional
`provider: "kiwi"` discriminator. Unknown providers/schemas are refused.
It does not scrape the origin's HTML. Operator `ext_api` zero and missing policy
remain distinct, and neither is offered for API bridge configuration.

One worker fetches/parses metadata without blocking the GTK/audio loop. Requests
identify as `RustyRig/<version> ReceiverDirectory`, use certificate verification,
allow compression, and cap decoded bodies at 8 MiB and lists at 10,000 entries.
There is one in-flight request and a **24-hour normal cache lifetime**
for successful revalidations, persisted across client restarts. Failed mirror
requests retain the last verified snapshot and retry after one hour; a longer
Retry-After delay is honored (up to seven days). Cache-Control max-age
may also extend the normal refresh deadline. The server's upstream fetch uses
the same one-day successful interval and one-hour failure retry; it now
initiates due fetches from its own poll loop, not only when a client asks.
Client checks of the server cache run every six hours while connected so
a snapshot fetched just after a client request is picked up later. **Shift+click
Refresh list** explicitly forces a direct mirror download, bypassing the cached
deadline and conditional HTTP validators; use it sparingly during development.
When connected to rrserver, ordinary **Refresh list** first requests the
server-owned catalog; without a usable authenticated server it falls back to
the local mirror. ETag/Last-Modified support conditional GET on ordinary refreshes. Invalid responses,
429s, unavailable mirrors and unexpected redirects retain the last good list.
No request is sent to any receiver by directory browsing or filtering.

The private SQLite cache defaults to
`$XDG_CACHE_HOME/rustyrig/receivers.sqlite3` (normally
`~/.cache/rustyrig/receivers.sqlite3`). `receiver-directory.cache` overrides it.
`directory_cache` holds the last payload/validators and persisted retry deadline;
`receiver_records` holds canonical URLs, provider identity, original properties, `last_seen`,
`deleted` (missing from the directory) and `offline` flags. `receiver_state`
holds local failure/restriction reports, reasons and timestamps. Endpoint URLs
with and without a root slash/default port share a record.

## Learned metadata and retirement

`receiver_details` stores nonempty fields individually with `directory` or
`live` provenance and an observation time. Directory updates cannot replace
live learned fields; blank fields never erase earlier information. Older live
observations cannot replace newer live observations. A successful connection
can fill missing name, contact, location, antenna, hardware, grid, coverage and
published external API allowance, when the receiver supplies those fields.

The Kiwi driver extracts an allowlist from the normal `load_cfg` message.
Passwords and unrelated configuration are never copied. Versioned local bridge
IPC carries those fields; rrserver caches them using the same endpoint identity
as capability hints, and exposes read-only `receiver.*` rig properties. Native
clients coalesce those properties into the directory only after the rig has a
confirmed `receiver.connected_at`. Reopening/discovering a cached rig needs no
receiver connection. Metadata received through server links uses the same object
properties. Normal tuning updates do not rewrite the directory database.

Missing entries are retained with `deleted=1`; reported offline receivers remain
separate records. Their details and local reports survive list refresh, import,
restart and temporary directory outages. A valid directory update purges entries
that are still missing and were last seen over 90 days ago, including their
per-field metadata and local reports. A listing or confirmed live observation
refreshes last-seen. Offline entries still present in the directory are retained.
Refresh failure never retires or purges receivers.

## Station privileges

These are server account privilege strings, in addition to existing radio/media
permissions:

| Flag | Scope |
|---|---|
| `websdr.listen` | Listen to enabled receivers from the server's configured bridge roster. |
| `websdr.connect` | Connect to any supported endpoint through a temporary server rig; also permits configured receivers. |
| `websdr.admin` | Add a receiver to the server configuration; does not itself grant listening or ad hoc connection. |
| `bridge.use` / `bridge.admin` | Retained configured-bridge access compatibility. |

Owners/general administrators retain access. `websdr.connect`, `websdr.admin`,
`bridge.admin`, and wildcard grants covering them are owner-controlled through
existing account administration. For example:
`/user privs alice add websdr.listen`.
The provisional `kiwi.connect` flag is replaced by `websdr.connect`; existing
accounts using it need an explicit owner grant of the generic flag.

Configured bridge permission is enforced at room JOIN and at media membership,
subscription, codec selection, demand and fanout, including direct RTP. Existing
sessions lose media access when their bridge entitlement is removed. Directory selection respects published operator API restrictions; the receiver
continues to enforce its external API allowance for explicit connections.

This browser does not yet expose remote bridge creation/editing or an arbitrary
public-Kiwi connection request. The separate administration/public-selection
entitlements provide the policy boundary for those future server operations;
they do not authorize clients to submit unchecked endpoints to rrserver.

## GTK browser grouping

Receiver Directory uses a fixed top-level hierarchy: **Connected SDRs**,
**Favorites**, **Recent SDRs** (successful connections, most recent first; `sdr.directory.recents` defaults to 10), **Local SDRs** (when the host discovers any RTL-SDR devices),
**Cluster SDRs** (when authenticated server inventory lists SDR hardware),
then alphabetical **Continents → Countries → Receivers**. Local SDRs uses
`rrsdr --list` for non-claiming discovery; selecting a device opens the
existing local SDR dialog, which defers to an authenticated local rrserver.
Cluster SDRs includes the directly connected rrserver (even if the connection
profile is called `localhost`) as well as linked nodes. Its visible label
uses the owning site's advertised name; the profile is retained for routing
slice requests. Opening the directory requests missing resource inventory
through the existing asynchronous Explorer resource pipeline, without
opening Explorer or refreshing public SDR provider feeds. The special groups
open on first display while geographic groups start collapsed. Unknown or
unrecognized published country names are grouped under **Unknown**; the
continent lookup is entirely offline and never contacts a mapping service.
Discovered RTL-SDR devices are displayed from the already-received resource
catalog, grouped under Cluster SDRs with their receiving server, model and USB
serial. These rows represent physical hardware, not yet a tuned receive stream.
Click **Request Slice…** (or drop hardware onto Connected SDRs) to request an
independent `sdrN.sliceN` receiver, specifying frequency and AM/NFM; or
choose **Listen to an existing slice** to select a configured slice from the
owning server, displaying its frequency/mode, and share its VFO. The authenticated owning rrserver enforces
`websdr.connect`, `websdr.admin`, owner or admin rights. When accepted, its
dedicated RX media channel has an authoritative `#sdr-XXXXXXXX` listening
room; rrclient requests JOIN through the selected connected server (directly
or across authenticated mesh relays). The client displays
the hardware in Connected SDRs once the room is joined, with **Disconnect**
(PART) and **Tune Slice…** actions. For shared slices, the longest-present
listener owns tuning, and the server accepts changes only within the shared
hardware's ±1 MHz center. Unused client-created slices are automatically
released after the last listener leaves, subject to preserving the physical
owner while sibling slices remain. Existing slices are not deleted when a
listener leaves. Room joining, filtering, and rebuilding this tree never
trigger a public SDR-directory network fetch.

A linked-node SDR catalog entry can be requested via an intermediate
connected rrserver: the signed service parent identifies the USB owner and
only that node performs slice allocation. The originating user needs locally
a `websdr.connect` privilege (or higher) and an explicit matching
`user@site` RX grant on the owner. The signed SDR room is then JOINed and
its RX media is subscribed through the existing linked-server relay path.

Connected SDRs and Favorites remain visible even when empty; any other group
with no matching children is hidden. Drag a receiver onto **Favorites** to
add it to favorites, or onto **Connected SDRs** to start the normal connection
workflow (including the existing permission and room selection checks). DND
uses the stable receiver URL rather than a sorted tree row number.

Column sorting changes only the order of receiver siblings in each group,
never the Connected/Favorites/continent priority or the alphabetical order of
countries. Expansion of continents and countries survives directory redraws.
A connected or favorite receiver also appears under its continent/country. The connected section includes local Kiwi bridge
attachments and **this client's own** receiver connections associated with an authenticated,
currently online server profile, not only the selected connection. Connected
rows bypass source and unavailable filters, and active connections missing
from a changed catalog snapshot remain listed as generic live SDR entries. It does not
show SDRs merely because another mesh user is operating them.

The tree uses the existing directory cache for receiver metadata. Connected
SDR instances absent from that catalog cannot be displayed by URL yet;
exposing those requires an additional connected-resource inventory from the
mesh/catalog. The same receiver can be selected under either tree group.

Local rrbridge receiver rows report **Connected** only after the helper
confirms it is online, not merely because its subprocess exists. An initial
attempt displays **Connecting…**, with **Cancel Connection** available even
before the handshake succeeds. If an established connection drops temporarily,
the helper's recovery shows **Reconnecting…**, not an immediate disconnect.
A crashed helper, broken control/media channel, or a Kiwi driver that exhausts
its three attempts ends the session, clears the VFO/stream, and refreshes the
directory. Saved favorites and cached receivers remain for manual retry.

Group labels are displayed exclusively in the Location column; Receiver and Country cells remain blank on group rows. Connected SDRs is pinned first and Favorites second; continents and their countries sort alphabetically. User-expanded geographic groups are restored when the directory is rebuilt.

User favorites, marks and last-connected history are stored in persistent
`$XDG_STATE_HOME/rustyrig/client.db` (normally `~/.local/state/rustyrig/client.db`).
Existing user metadata is copied once from the legacy cache database, including
entries missing from the current catalog. Clearing the receiver cache does not
remove these preferences. Explicitly clearing a mark or favorite is permanent.

## Manually added Kiwi receivers

The GTK SDR Directory provides **Add SDR…**. In the TUI receiver directory,
use **Add SDR**, or press **N** in the graphical TUI directory. Enter a
`http://` or `https://` Kiwi URL (including the port when needed), an
optional display name and user identifier, and an optional Kiwi password.
Choose **Local rrbridge** or select a specific authenticated **rrserver
proxy**. The Connect option starts listening after adding; otherwise the
receiver is added to the directory and favorites for later connection.

Manual Kiwi records use `provider='manual'` and `pinned=1` in
`receiver_records`, separate from downloaded catalog entries. They are
automatically added to favorites. Favorited public receivers are also
persistently pinned. Directory refreshes cannot mark pinned entries deleted;
the 90-day stale-record purge excludes them. If a pinned public favorite
is absent from a successful upstream refresh, its independent
`missing_upstream` flag is set. The SDR directory retains the entry, marks
it **Removed upstream**, and shows an orange warning (orange row background
in GTK and graphical TUI; orange warning text in scripted TUI).
The flag clears automatically when a subsequent catalog includes that URL. Public favorites can receive
updated directory metadata while preserving their favorite status. Manually
added receiver metadata is preserved even if a public catalog later lists
the same URL. Unfavoriting a public receiver manually releases its pin;
manually added entries remain pinned independently.

A manually added receiver is an explicit operator choice and does not imply
the public directory has granted API access to that endpoint.

Kiwi passwords and user identifiers are **session-only**: they are not
stored in the receiver catalog or client database. The local bridge passes
the password through its private temporary configuration to Kiwi
authentication. The bridge sends the optional user identifier to Kiwi.
Credentials must be re-entered after client restart. **Password-protected
Kiwi connections are currently local-only**; rrserver proxy credential
forwarding is not implemented and the Add SDR dialog rejects that
combination rather than silently ignoring the password.

## Individual SDR directory visibility

One SDR Directory merges supported upstream catalogs and locally added
receivers. The GTK **Directories** dropdown and TUI **Directories** popup
offer independent checkboxes for each known upstream and receiver family:
KiwiSDR/AetherSDR, OpenWebRX, SpyServer, FM-DX, UberSDR, SDR List,
SDRx, Receiverbook, NovaSDR, PhantomSDR, Web-888, WebSDR, VertexSDR,
rtl_tcp, SDR++, SoapyRemote, KA9Q, Manual/Local and Cluster.
The TUI opens this multi-select with **D**.

The cache records both the upstream directory and the underlying
receiver protocol. Both relevant filters apply: disabling SDRx hides its
entries even if their receiver type is SpyServer; disabling SpyServer hides
those receiver types regardless of upstream. Unknown sources are left visible
rather than guessed into an unrelated category. This affects visibility only:
favorites, marks and cached receivers are never deleted by a checkbox.
Preferences use `visible_sources_v2` in
`~/.config/rustyrig/receiver-directories.ini`; the old aggregate Other
checkbox is not carried into the new format.

Receiver names are explicitly prefixed with the platform, such as
`[KiwiSDR] Station A` and `[OpenWebRX] Station B`, in GTK, TUI and
connection notices. The display name itself remains unchanged in SQLite.

### OpenWebRX catalog and independent daily cache

An optional, separately permissioned HTTPS feed can be configured:

```ini
[general]
receiver-directory.url = https://cdn.aethersdr.com/kiwi.json
receiver-directory.openwebrx-url =
```

`RRCLIENT_OPENWEBRX_DIRECTORY_URL` overrides the OpenWebRX setting. No
Receiverbook HTML scraper or automatic remote receiver probing is used.
Until an agreed JSON feed exists, leave the second URL empty and import
provider JSON by file (or add receivers manually). Each provider's successful
catalog is stored in the existing SQLite receiver records. A separate
`directory_provider_cache` stores its source, payload, last attempt/success
and next allowed automatic attempt. Every automatic HTTP attempt, including
a failed one, is rate-limited to **at most once per provider per 24 hours**
across restarts. **Force Refresh** bypasses that deadline, fetching both
configured providers sequentially; a failed feed leaves existing receiver
rows intact. A successful Kiwi refresh cannot mark OpenWebRX entries removed,
nor the reverse. Pinned favorites remain visible with their existing
orange `Removed upstream` warning when absent from that specific feed.

### Normalized OpenWebRX feed format (for agreement with maintainers)

```json
{
  "schema": 1,
  "provider": "openwebrx",
  "receivers": [
    {
      "driver": "openwebrx",
      "url": "https://receiver.example.org/",
      "name": "Example multi-band receiver",
      "location": "Example City",
      "country": "Example Country",
      "ext_api": 1,
      "profiles": [
        {
          "id": "hf|80m",
          "name": "80 meters",
          "center_freq": 3650000,
          "sample_rate": 192000
        },
        {
          "id": "vhf|2m",
          "name": "2 meters",
          "center_freq": 145000000,
          "sample_rate": 2048000
        }
      ]
    }
  ]
}
```

The `ext_api` field is an explicit authorization/policy hint supplied by
the feed operator, **not** something RustyRig infers from a website being
public. Without permission, display metadata only. A profile's
`center_freq ± sample_rate/2` gives its **individual** receive band,
not an overall continuous tuning range. The profile ID is optional in
informational listings but should be the real `SDR ID|profile ID` value
if supplied, not an invented ID based on the human-readable name.
OpenWebRX's `/status.json` typically supplies profile names, center
frequencies and sample rates but not necessarily selection IDs. Profile
switching depends on valid IDs and the receiver operator's shared-device
policy. The OpenWebRX bridge dynamically advertises the currently active
profile's tuning limits once connected.

## Proxy preferences

The SDR Directory toolbar's **Settings** button contains the independent **Proxy rrbridge via connected rrserver** toggle and two saved SOCKS proxy selectors. The rrbridge toggle is saved across sessions and sends the receiver request via the existing **rrprotocol** connection to the selected rrserver, where its rrbridge runs; the resulting stream is carried over rrprotocol. It does **not** tunnel rrbridge through the selected SOCKS proxy. It requires an authenticated online rrserver for use.

The SOCKS selectors are:

- **Directory updates:** direct or a named SOCKS5/SOCKS5H proxy for client-side HTTP/HTTPS directory downloads. A selected saved proxy supersedes legacy `http.proxy.<host>` configuration. SOCKS5H sends DNS resolution through the proxy.
- **SDR connections:** direct or a named SOCKS5/SOCKS5H proxy for local KiwiSDR and OpenWebRX receiver connections. The selection covers both Kiwi audio and waterfall WebSockets, and is passed to the local rrbridge process on new connections. A removed/invalid proxy blocks the connection rather than silently falling back to direct.

**Edit Proxies…** uses the existing client-wide named proxy database (also available in server connection settings); the two selections persist in `client.db` separately. An existing local receiver session keeps its current path until disconnected and reconnected. Server-side rrbridge connections, SpyServer, RTL-TCP and cluster/local hardware are not tunneled through the client's SOCKS proxy selection; use Direct or the appropriate independently managed server/receiver settings for those.


## User SDRs and personal subgroups

**Add SDR** accepts every supported native receiver driver: KiwiSDR
(including operator-enabled PhantomSDR+ emulation), OpenWebRX,
SpyServer, rtl_tcp, FM-DX, NovaSDR and UberSDR. Enter an endpoint,
a display name and an optional **User SDR group**. The group entry
accepts an existing group or a new name, creating the latter as part
of adding the receiver.

Manual entries appear in **User SDRs → Ungrouped** or **User SDRs →
your subgroup** rather than cluttering the geographic public directory.
Right-click the User SDRs root to create groups or add receivers;
right-click a group to delete it; right-click a manual receiver to
move it into a different User SDR subgroup. Deleting a group leaves
its receivers in Ungrouped. Existing Favorites and their independent
folder memberships remain untouched.

User SDRs and folder assignments persist locally across restarts and
upstream catalog refreshes. The public source policy remains authoritative: a manual receiver cannot
override a published KiwiSDR API opt-out, and native bridge eligibility
never permits transmitting. SDR List's browser-first `ext_api=0` is
metadata about an unconfirmed protocol, not a station's published
operator opt-out. An explicit Kiwi-compatible connection to a
PhantomSDR+/Web-888 station may be saved as a manual receiver only when
the operator has enabled the optional compatibility endpoint.

## Beyond HF: public VHF/UHF/microwave directory references

The receiver source editor now includes optional **browser reference**
presets for Receiverbook (OpenWebRX and WebSDR HF/VHF/UHF stations),
the official PhantomSDR receiver list, and the community SDR list
at sdr.shbrg.nl. These are **disabled by default**: they are useful
discovery pages, but we do not claim they have a stable, authorized
machine-readable public export endpoint. We do not scrape HTML listings
as if they were JSON directories.

The machine-readable SDR List, SpyServer and FM-DX feeds remain the
primary source of broader-spectrum coverage. Exact coverage depends on
each station's front end, antenna and advertised frequency bands; a
receiver being listed never proves a specific band is available.

### Cluster-first network policy

While any authenticated rrserver connection is available, the client
maintenance scheduler requests the **shared server-side snapshots**,
not a separate public HTTP download. The server independently refreshes
each feed according to its persisted TTL and serves verified cached
generations to clients. Directory browsing and ordinary UI refreshing
are local cache operations. An explicit user-forced refresh is the
exception, subject to the cluster's authorization/rate limits.
Standalone clients can continue to refresh their own persistent
cache on the normal daily schedule.

**Privacy boundary:** Manual/User SDRs, their folders, credentials,
favorites and recents belong to each individual rrclient's local
storage. They are not uploaded as directory additions to rrserver,
published into the global public catalog, or synchronized to other
clients. A manually requested *remote connection* can of course
disclose the selected endpoint to the chosen server for that session.

## Receiverbook OpenWebRX map importer (experimental)

Receiverbook's open-source `views/map.ejs` embeds a JSON array of public
**online** receivers. The global catalog now imports the OpenWebRX map
using exactly one bounded HTTPS map request per normal 24-hour cache
period, rather than crawling the paginated directory or contacting
individual receivers. It validates the embedded data before replacing
its last-good SQLite snapshot. Authenticated clients receive the result
through the same SHA-256-verified, paged `receiver-directory` protocol,
with `directory.provider=receiverbook`, and merge it as a separate
source while retaining normal OpenWebRX backend identifiers.

Upstream Receiverbook is an **unsupported integration**: its site markup
is not a stable public API. If the embedded JSON format changes, RustyRig
retains its last-good snapshot and reports a catalog warning. Do not
increase request frequency to compensate. SDRx.io's historical
`stations.json` endpoint remains disabled until a working feed can be
verified.

`receiverbook` is a public metadata directory, not a remote tuner
permission grant. Only connect when each listed receiver supports a
compatible, operator-enabled receive protocol. User SDRs and their
subgroups remain client-private.
