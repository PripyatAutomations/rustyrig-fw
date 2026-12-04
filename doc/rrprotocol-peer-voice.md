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

## Optional canvas and webcam sharing (later milestone)

**Priority update:** Finish and test two-way call audio, including its
network transport fallback and cleanup, before working on video.
Canvas/screen sharing is explicitly deferred. Private call webcam may
follow as a smaller second milestone because fwdsp already has capture
and GTK already has a decoder/viewer. Do not enable either capture source
automatically on accepting a voice call. Neither source is implemented
for call sessions yet. The station webcam remains independent.


A call is **full-duplex audio** by default: Alice's microphone goes to Bob,
and Bob's microphone goes to Alice simultaneously, with independent mute,
gain, buffering, sequence counters, codec state, and transport selection.
Neither direction depends on rig PTT or whether a video viewer is open.

### Per-participant, per-source consent

Video transmission is a distinct opt-in action **after** a voice call has
been accepted. Each client owns its own `send_video` permission for the
specific call ID. The initial value is **off**, regardless of prior settings,
incoming offers, the remote peer's sharing state, or whether a call was
reconnected. There is no reciprocal consent: accepting a remote video
subscription/view must not enable local capture.

Supported sources should be:

* **RustyRig canvas**: capture the selected client workspace/canvas itself,
  not the entire desktop by default. Do not inadvertently include password
  dialogs, certificates, credential inputs, unrelated windows, or desktop
  notifications. Explicitly choose which canvas/window to capture when more
  than one is available. The participant may switch the selected canvas during
  a call by making a new explicit selection.
* **Webcam**: select a local capture device from the client-side camera
  inventory, rather than assuming `/dev/video0`. Show a preview before
  enabling transmission. Webcam and canvas are distinct source types.
* **None / Stop sharing**: immediately revoke the outbound video attachment
  and stop its local capture/encoder; inbound video and bidirectional audio
  remain active.

If both canvas and webcam tracks are wanted at once, expose two independent
sharing toggles (each **off** by default) and allow the remote viewer to
display both in separate panes or picture-in-picture. Never silently replace
one source with the other.

The existing station webcam path (`rrclient/webcam.c`,
`client.role=video-source`, `rrclient/gtk/gtk.webcam.c`) is a
**station-wide** video publisher/viewer, not an authorized call-scoped peer
stream. Reuse its fwdsp video encoding/decoding and display components, but
**do not** register the camera as a globally discoverable media source and do
not call its auto-start-on-auth behavior for a private call.

### Call media and authorization

After a local user chooses **Share canvas** or **Share webcam**, a call
control request should include `voice.call-id`, a server-allocated
`voice.track-id`, source kind (`canvas` or `webcam`), negotiated
codec/profile, and a new authenticated media attachment. The server must:

1. Verify the call is accepted and the sender is one of its two authenticated
   participants; never trust a client-provided sender identity.
2. Bind this **outbound-only** attachment to the requesting participant and
   call ID, and publish it only to the other participant. No general
   `media.available` broadcast or room subscription.
3. Require an independently authorized client action before sending *each*
   local video track; the remote peer can subscribe or stop viewing without
   authorizing local capture.
4. Issue independent per-track SRTP grants and route attempts using the rig
   manager's `direct-rtp -> proxy-rtp -> proxy-media` preference. Audio and
   individual video tracks can take different paths as necessary.
5. Reject wrong-call, wrong-track, wrong-actor, expired, or replayed
   attachments; revoke tracks at hangup, source stop, disconnect, or server
   link loss. Stop all outbound video on reconnection until explicitly
   re-enabled.
6. Keep frame size, FPS, encoder CPU, bitrate, and queued realtime bytes
   bounded. Drop old video frames under congestion; never starve voice audio.
   Prefer audio when congestion requires reducing or suspending video.

A screen share is **view-only**. No remote clicks, keyboard input, clipboard,
file transfer, or remote-control privileges are implied by watching a canvas.

### Suggested UI

A single resizable **Call** panel can show the participant, duration, audio
route, separate microphone/speaker meters, mute, speaker volume and hang up.
Below that are two local outbound sections:

- **Share RustyRig canvas**: Off by default; canvas/window selector,
  local preview, Start/Stop sharing and a conspicuous **Sharing** indication.
- **Share webcam**: Off by default; device selector, local preview and its
  own Start/Stop sharing control.

An incoming video track opens a viewer/notification with **View** and
**Dismiss**, without affecting local share settings. An incoming call prompt
asks only to join the **audio** call, not for webcam/screen permission.

### Acceptance tests

* Both microphones carry independent PCM concurrently, including when one
  participant mutes, stops video, or switches video sources.
* Accepting a call does not open the local webcam, capture the canvas, or
  authorize either outbound video track. Viewing a peer's screen never starts
  local screen or camera capture.
* Either peer can share canvas while the other shares webcam, share both,
  stop either, and resume without disturbing the call.
* Reconnecting, call renegotiation, hangup, authorization loss, and server
  restart turn **both outbound video controls off** and release capture.
* Media ACLs, track IDs, and recipient checks prevent a third-party client
  or another call from receiving screen or webcam frames.
* Window resizing, canvas changes, multiple monitors, high DPI, and panels
  being minimized do not accidentally expose the full desktop or stale images.
* Under adverse links, video drops/lowers its rate before audio, and
  transports fall back independently.

**Implementation status:** These are protocol/UI requirements, not a claim
that per-call canvas capture, private webcam tracks, or per-track RTP grants
are currently implemented. The existing rrprotocol call work provides a
same-server WebSocket audio prototype; live build and end-to-end verification
are still needed. Do not describe call video as available until private
capture, permission, transport, teardown, and tests are wired together.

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
