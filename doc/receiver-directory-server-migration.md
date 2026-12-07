# Server-owned receiver directory (migration contract)

The SDR Directory is a **catalog of external receiver metadata**, not a collection of
live rrserver rigs. Do not insert thousands of directory entries into the live
object inventory or spawn bridges until a user requests a connection.

## First implementation on main

The server now contains `rrserver/receiver.directory.c` and registers the service
with the authenticated `RR_SERVER_ROUTE_EVENT` handler. This **does not yet
replace the client directory fetcher or replicate the catalog through links**.

The first protocol is `msg.type=receiver-directory`, `directory.cmd=status|list|refresh`,
optionally `directory.request=<opaque correlation ID>`. `status` reports a
cached generation, SHA-256, source, timestamps and fetch activity.
`list` also accepts `directory.page=N` and returns **at most eight**
12,000-byte raw chunks encoded in Base64 (`directory.cmd=chunk`,
`directory.sequence`, `directory.total`, `directory.digest`).
The client must request subsequent pages and verify the digest before
committing a snapshot. Empty server caches produce status-only responses while
one asynchronous HTTPS fetch runs. The `refresh` command bypasses the normal server-side cache deadline only
for authenticated users with `owner`, `admin`, or `kiwi.dir.refresh`.
Unauthorized requests receive a correlated `directory.cmd=denied` response
and do not start an upstream download. Forced fetches are coalesced when one is
running and rate-limited to once per 60 seconds. The `status` and `list`
commands remain available to authenticated clients using the shared cache.

Configuration keys: `receiver-directory.url` defaults to
`https://cdn.aethersdr.com/kiwi.json`, and
`receiver-directory.cache` optionally chooses the server's SQLite location,
otherwise `$XDG_CACHE_HOME/rustyrig/server-receivers.sqlite3`.
The fetch uses libcurl with no redirects, no ambient proxy and HTTPS only;
the server validates the declared Kiwi schema and entry cap before promotion.
Service initialization failure is nonfatal to radio operation.

The native client now requests paginated snapshots from an authenticated
server and verifies SHA-256 before atomically importing into its established
SQLite schema. GTK, TUI, and future browser clients can share these messages:
send `{"msg.type":"receiver-directory","directory.cmd":"list","directory.request":"unique-id","directory.page":0}`,
inspect the `status` response, collect `chunk` responses in sequence order,
request the next page after eight chunks, and compare the assembled body with
`directory.digest` before treating it as usable. If a new server has no
snapshot yet, it returns status without chunks until its asynchronous mirror
fetch finishes. The native client retries briefly and keeps the local offline
cache intact on timeout, digest mismatch, or disconnection.

**Pending:** advertise generation/digest over authenticated server links,
elect a single directory authority, ensure local browser clients use this
protocol, and add end-to-end integration tests for mixed-version peers and
malformed/partial transfers. The direct HTTP client fallback remains in the
source during the transition; it is not a long-term authority.

## OpenWebRX provider (server owned)

OpenWebRX now has an **independent** server-side catalog service
(`rrserver/receiver.openwebrx.c`), using the same authenticated
`msg.type=receiver-directory` / `status|list|refresh` protocol as Kiwi.
Each request/reply includes `directory.provider=openwebrx`; older Kiwi
messages omit that key and default to `kiwi`. Provider-specific client
downloads use separate correlation IDs, SHA-256 verification and pagination.
OpenWebRX imports update only OpenWebRX records and retain cached Kiwi,
manual, cluster, and favorited receivers.

Server settings (both default to **empty**, so no upstream is scraped
without an operator choosing a permitted feed):

```ini
receiver-directory.openwebrx-url = https://your-authorized-mirror.example/openwebrx.json
receiver-directory.openwebrx-cache =
```

The URL should return `{"schema":1,"provider":"openwebrx","receivers":[...]}`.
The explicit legacy Receiverbook URL
`https://www.receiverbook.de/map?type=openwebrx` is also accepted as an
operator-selected transitional source: only rrserver fetches its page and
normalizes the embedded directory metadata; the JavaScript is never executed.
Neither source triggers receiver probing. A successful update is checked
at most every 24 hours; failures retry after one hour. The server retains
the last validated SQLite snapshot across restarts and failures. Refresh
bypasses the interval only for owner/admin/`kiwi.dir.refresh` and is
coalesced/rate-limited; ordinary authenticated clients request cached
snapshots, not the public directory.

Clients request both catalogs over their selected authenticated rrserver;
when connected they do not automatically download OpenWebRX/Receiverbook
from upstream. Without a server, the older local cached/standalone behavior
remains. **One configured rrserver is the source for its connected clients**.
Election/relay of one authority *across multiple distinct rrservers* remains
separate future mesh work and is not claimed by this stage.

## Authority and storage

- `rrserver` owns HTTPS mirror fetches, validation, four-hour caching, and
  SQLite snapshots (default under the server's data directory, not the UI
  process cache). Never retrieve directly from kiwisdr.com; use only an
  explicitly configured permitted mirror.
- Keep `receiver_records`, `receiver_details`, `receiver_state`, and
  `directory_cache` semantics, including 90-day retained tombstones and
  operator API restrictions.
- A single network authority is elected/configured for linked servers.
  Other servers cache signed/versioned snapshots from that authority; absence
  of a route must not prevent using a previously validated local copy.
- No per-receiver HTTP probe is triggered by browsing, filtering, or a cache
  refresh. An actual connection remains subject to websdr permissions.

## Wire contract

- New directory namespace: `receiver-directory.request` with `list`,
  `status`, and `refresh` operations. The selected authenticated server
  answers independently of the active room.
- Snapshot response includes `source-node`, monotonic generation, fetched
  timestamp, not-before refresh deadline, schema, record count, and content
  digest. Send records in bounded, sequenced chunks plus a final checksum,
  not one unbounded WebSocket frame. A client applies the complete snapshot
  atomically; partial data must not overwrite its last good cache.
- A normal request returns the cached generation. Explicit force requests
  require `owner`, `admin` or `kiwi.dir.refresh` on the receiving server and
  are rate-limited; an unprivileged user cannot bypass the gate through
  a client-side direct HTTPS fallback while connected to an rrserver.
- Server links advertise the generation/digest once and transfer snapshot
  data on demand, rather than distributing thousands of entries through
  `server.inventory.catalog` every time a peer connects.
- Publish only the normal receiver directory metadata and its provenance.
  Local unreachable/restricted reports are *private to the reporting user*
  until an explicit moderated sharing policy exists.

## Frontends and migration

- GTK/TUI/Web all consume the same server directory protocol. GTK retains
  the existing table and search UI; moving data ownership does not solve
  GtkTreeModel row population costs, so keep the bulk-sort optimization.
- Retain client SQLite for offline operation and migration; client direct HTTP
  fetching is retired **only after** server snapshots are received and
  validated end-to-end. A mixed-version client/server remains functional.
- Linked SDRs that are genuinely attached continue appearing in Resource
  Explorer as rig/VFO objects. Directory listings are browsed in the SDR
  Directory, not invented rig nodes.
- Cover cache expiry across restart, bad JSON, incomplete snapshot, duplicate
  URL, source change, lost server link, no permission, and forced refresh in
  component tests before removing the existing client fetcher.

## Unified public provider cache (December 2026)

The global rrserver catalog now includes `fmdx`, `ubersdr`, and
`sdrlist` alongside the existing Kiwi, OpenWebRX and SpyServer
services. A single `rrserver/receiver.public.c` service handles all
three new providers through one implementation with independent source
identities, fetch deadlines and SQLite records in
`$XDG_CACHE_HOME/rustyrig/server-public-sdrs.sqlite3`.

The server performs bounded HTTPS metadata downloads in workers, normalizes
public listings to the same versioned receiver schema as the client,
persists last-good snapshots, and refreshes the upstream on its own
24-hour schedule (one-hour retry after error). Receiver endpoints are
never contacted by the catalog fetcher. Authenticated rrclients request
per-provider chunks, verify the SHA-256 digest, and merge the snapshot
into their normal local SQLite receiver records. The import advances
the matching client's provider deadline, avoiding a redundant download
immediately after receiving a server snapshot. A disconnected client
can continue from its existing local cache and independently refresh
when due.

The supported shared providers are KiwiSDR, OpenWebRX/OpenWebRX+,
SpyServer, FM-DX, UberSDR, and SDR List. Browser-only entries (including
PhantomSDR+ installations without an explicitly enabled native endpoint)
remain metadata-only. WebSDR/Web-888 are source presets, not additional
native scraper/decoder implementations. All manual entries and their
User SDRs folders remain client-owned; servers do not publish a user's
private receiver entries or credentials to other listeners.

The `refresh` command is still privileged, rate limited, and operates
per provider. An opening Directory view uses snapshots; it is not a
reason for each client to fetch every upstream feed.
