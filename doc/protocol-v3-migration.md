# Protocol v3 / RustyRig 1.1 migration tracker

**Status: in-progress breaking branch `protocol-v3`; do not merge for release yet.**

The authoritative schema, generated registry, CAP baseline, binary frame format, and link protocol live in the sibling `PripyatAutomations/librrprotocol` repository's `protocol-v3` branch. Build that branch alongside this one. No v2 wire fallback is permitted.

## Migrated application paths

- `admin.request` and `admin.result`: GTK, core admin queue, CLI, rrserver privilege checks, SrvRouting snapshot, destination mesh relay and signed result correlation
- `link.request`: CLI and authenticated server mesh admin dispatcher
- `supervision.request/result`: Elmer requests and status notifications
- `quota.request`: quota UI command and SQLite quota handler
- `user.request`: account admin and own-password-change request with server-side restrictions
- `server.shutdown/restart/syslog`: explicit server commands, no longer part of chat

The former `talk.admin`, `talk.link`, `talk.supervise`, `talk.quota`, `talk.user`, `talk.die`, `talk.restart`, and `talk.syslog` operations have been removed from the v3 wire registry. Their server-side chat dispatchers were deleted, not maintained as backward-compatibility aliases.

## Outstanding namespace cleanup (release blockers)

These still require classification and source-wide migration in the v3 branch. They are not made v3-compliant merely by changing `op` names.

- Room administration and inventory: `talk.room`, `talk.room-added`, `talk.room-removed`, `talk.room-vfo`, `talk.room-vfo-list`, `talk.room-list`, `talk.room-state`, `talk.list`; use a dedicated `room.*` family and update all consumers
- Callsign and grid requests: `talk.qrz`, `talk.grid`; move to dedicated lookup operations, keeping the already separate callsign results
- Media control: `talk.media`; use typed `media.*` operations, not parsed chat tails
- Generic command discovery: `talk.help` if it applies beyond chat; decide on `command.*` or capability-described actions
- Review `talk.usage.*` fields and any other quota/profile fields emitted as chat metadata
- Existing room membership, text chat, presence, topics, replay and chat moderation may remain under `talk.*` only where they are actually chat operations

## Testing / rollout gates

- [ ] `librrprotocol/tests/generate_wire.py --check` and compact-wire C test vectors
- [ ] Native rrserver, rrclient GTK/TUI and mesh-link builds against the same v3 library
- [ ] Loopback authenticated admin.request/result graph GET: expect `sent=1`, a parsed graph and enabled Add controls for owners
- [ ] Multi-node signed response correlation; reject forged/mismatched/late graph results
- [ ] Remote-admin grant checks and `remote-admin.next-hop-only` policy, with writes denied for read-only users
- [ ] `/link`, `/supervise`, `/quota`, `/user pass`, `/restart`, `/die` and `/syslog` tests
- [ ] Browser WebUI v3 codec + CAP, admin, object, audio and room parity; it was not v2-compatible and is **not yet v3-compatible**
- [ ] Migrate Python integration fixtures and test vectors hardcoding v2, and update reference documentation
- [ ] Verify no v2 JSON, CAP, binary, or mesh-link downgrade path
- [ ] Reconcile the packaging repository and release 1.1 only after the above gates pass

This tracker deliberately distinguishes **source changes committed** from **end-to-end tested**. No runtime build has been executed from these GitHub-only edits.
