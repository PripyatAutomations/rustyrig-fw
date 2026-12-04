# rrprotocol peer voice calls: transport and authorization contract

## Scope

One-to-one client voice calls are *not* a rig channel. They must not require
radio PTT, room membership, or `tx` privilege. Calls use authenticated
rrprotocol connections, with a separate invitation/consent lifecycle and
per-call media grants. Existing IRC DCC AUDIO v2 remains a separate, legacy
peer-to-peer facility and must not be mistaken for the rrprotocol fallback.

## Required transport ordering

For each accepted directional media attachment use the existing native media
route manager, with the same route labels as radio streams:

1. `direct-rtp`: owner endpoint over authenticated SRTP; attempt reachable
   candidates with handshake timeout.
2. `proxy-rtp`: home-server RTP attachment with media forwarded over
   authenticated server links to the call's owning server.
3. `proxy-media`: existing bounded WebSocket binary media path, supporting
   clients and builds without RTP support.

Do not advertise proxy-rtp unless a real authenticated RTP home-side endpoint
is available. Do not fall back to plain IRC PRIVMSG, CTCP, base64 in JSON, or
unbounded WebSocket queues. Distinguish the accepted audio transport from the
control transport. A direct-only selection may fail rather than falling back;
automatic selection must follow the complete priority order.

## Protocol lifecycle

Control: `msg.type=voice` with `voice.cmd` set to `offer`, `ring`,
`accept`, `decline`, `hangup`, or `state`. Requests carry a bounded
`voice.call-id` (random opaque identifier) and an exact `voice.target`.
The server derives `voice.from` from the authenticated connection instead
of trusting an asserted sender. A second active call from the same account
requires explicit handling, not nickname-only wildcard matching.

* `offer` targets exactly one online authenticated account (possibly on a
  linked server). The target sees a ring UI but no media is provisioned.
* `accept` from that target is necessary before either direction is granted.
  The server allocates two ephemeral independent 16 kHz microphone audio
  channels under a call-specific scope, with a distinct RX/TX view per
  participant and no public catalog listing.
* `decline`, `hangup`, authentication loss, account disablement, link loss,
  or idle timeout revoke **both** directions, including all direct RTP keys.
* Retransmission is idempotent; delayed offers and frames from an older
  call-id cannot join a newer call. Sender and recipient identities must not
  be supplied through client-writable media names.
* An accepted call's subscriber ACL is strictly its two authenticated
  participants. It must bypass *rig* PTT only, not the media attachment ACL,
  codec checks, RTP authentication, account authorization, or queue bounds.

The existing `media.available/subscribed` channel lifecycle, independent
RX/TX stream IDs, authenticated RTP grants, candidate retries, and
`rrclient_direct_poll()` route fallback must be reused wherever possible.
Call media should not use `media_chan_add()` as presently written without
changing its key: it deduplicates channels by (subsystem, direction, VFO, rig),
which is not unique per call. The media registry and access checks must also
support private non-room channels; a fake room alone would break authorization
and leak discoverability.

## UI

From a user's context menu: **Call**, **Hang up**. Incoming call notification:
**Accept**, **Decline**. Status must show **Ringing**, **Connecting**,
**Direct RTP**, **Proxy RTP**, **WebSocket audio**, or **Ended**, and must
distinguish microphone mute from radio PTT.

The existing GTK DCC AUDIO offer prompt is for IRC; an rrprotocol voice offer
must not auto-accept and must not be dispatched through `/dcc audio`.

## Verification gates

* Offer to another authenticated user succeeds only with explicit consent.
* Unauthenticated, wrong-account, wrong-call-id, and expired/replayed messages
  cannot create or attach media.
* Two concurrent calls never cross-feed PCM and cannot reuse another call's
  stream/key.
* Forced UDP failure moves to home-server RTP and then WebSocket on automatic
  mode; a native build with RTP disabled still completes via WebSocket.
* Degraded/stalled relay drops stale audio rather than accumulating it.
* Hangs up, disconnects, and server link loss revoke media even if no traffic
  is flowing; never leave microphone running.
* Regression tests use two native clients and one/two rrservers, with network
  isolation and no physical microphone required.

## Current code gap (as of this design)

`rrclient/media.direct.c` implements the desired route selection for **rig
media channels**. `rrclient/irc.audio.session.c` implements **IRC-only** DCC
AUDIO with peer RTP, not rrprotocol peer-call media. The server now has a bounded same-server `msg.type=voice` invitation
handler (`offer/ringing/accept/decline/hangup`) that derives identity
from its authenticated connection. Client `/voice call NICK`,
`/voice accept|decline|hangup CALL-ID`, and `/voice status` use it,
and the GTK roster chooses rrprotocol voice on WS connections or legacy
DCC AUDIO on IRC. Incoming GTK prompts always require explicit consent.

**Implemented transport:** the `proxy-media` WebSocket fallback is wired
end to end for **same-server native clients**. Accepted calls receive
two reserved 16 kHz PCM `v0s1` streams (192..255), whose payload is mono S16LE, routed independently
from the rig paths. Both endpoints validate stream identity, sender,
codec, frame size and consent; the server caps frames at 64/s/direction
and drops audio when the realtime WS queue is over 8 KiB. A bounded
12-frame client capture queue carries microphone audio to the core event
domain. Call voice capture can start without an active radio TX graph,
and `voice.audio.mute` is independent of `dcc.audio.mute`.

**Still missing:** actual `direct-rtp` and `proxy-rtp` grants for
call-scoped channels, cross-server call signaling/authorization,
transport negotiation/recovery events, and integration test coverage.
High stream IDs may also be used by linked rig media; the separate
`v0s1` codec and call-specific validation avoid intercepting normal rig
codecs, but final call routing should use authenticated call-scoped
channel identity rather than relying on reserved stream IDs alone. **Do not claim the requested
three-path automatic fallback has been completed or validated yet.**
