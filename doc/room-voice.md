# Room voice (ordinary chat rooms)

Room voice is separate from radio TX, private one-to-one calls, and
#*-rig* / #*-sdr* receiver media. The **server** checks room membership,
account mute state, and authoritative VFO presence for every room voice
control request and every transmitted audio frame. A room with VFOs, a rig
namespace, or an SDR namespace cannot host room voice. Joining a regular
chat room automatically subscribes to **receive only**, never microphone TX.

## Using it

- Join `#chat` as usual; rrclient requests room voice listening.
- `/roomvoice status [#room]` shows the current session.
- `/roomvoice talk on [#room]` enables **room speech only**.
- `/roomvoice talk off [#room]` mutes room transmission.
- `/roomvoice leave [#room]` exits the voice bus while retaining chat.
- `/roomvoice join [#room]` rejoins voice listening if previously left.

The client setting `roomvoice.audio.mute=true` overrides transmit even
when TALK is on. Radio PTT cannot be keyed by these commands. If a chat
room acquires VFOs or is left, room voice is disabled. The legacy
WebSocket PCM room-voice transport has been disabled. Room-voice join
and talk cannot be enabled until compressed media adapters are connected;
no remote microphone or rig PTT endpoint is opened by joining a room.

## Per-room graph

There is exactly one named **Room Voice** duplex block per eligible
joined chat room in the client Routing graph. Its typed sockets are
`MIC IN` (PCM), `VOICE OUT` (PCM), `MUTE` (boolean) and `ACTIVE`
(boolean). A corresponding server **room mixer** is included in the
global server graph snapshot. The runtime mixer has a separate 20 ms
clock for each room and performs saturating signed-PCM mixing with the
recipient's own microphone removed. It never shares radio PCM channels.

**Editor limitation:** The control sockets and generic drag-to-connect
operation are not yet wired end-to-end to the room voice executor. The
functional microphone source remains the client's configured voice
capture, guarded by room TALK. Existing PCM listeners use the audio
engine; no new physical sound card is created by a Room Voice block.
The SrvRouting projection currently shows the mixer but does not yet
offer interactive per-room topology edits.

## Default template

The server copies these settings once, when the first participant
creates a new room mixer:

- `roomvoice.template.gain-percent=100` (1..400)
- `roomvoice.template.max-speakers=8` (1..32 simultaneously mixed)

These are the initial *server template parameters*, not a complete
editable graph template yet. Changing them affects **newly instantiated**
room voice mixers; existing room instances keep their copied settings
until the room becomes empty and is recreated. Graph template cloning
with editable arbitrary DSP chains, per-room overrides, and template
version management is a follow-on change.

## Codec selection and zero-transcode policy

Room voice has **no manual codec selector**. Each listener advertises
the codecs its room-voice implementation can actually encode and decode,
plus an optional budget from `roomvoice.bandwidth-kbps` (default 512).
The server chooses the highest-ranked format common to all participants
with a minimum 20% bandwidth margin. On member changes it recomputes
the result and may switch up or down. A transition briefly silences
room voice for 300 ms, resets sequence continuity, sends a `roomvoice.changed`
control notice and posts a human-readable codec-and-reason message to
the text room.

**Compressed-only network policy:** `opus` first, `aacv`
(AAC-LC/ADTS) second and `oggv` (Ogg/Vorbis) third, subject to
each participant's capabilities and bandwidth. `pc16`, G.722 and
mu-law are deliberately excluded from the room-voice negotiation.

**Runtime status:** existing room-voice sender, server mixer and receiver
are written around raw 16 kHz PCM and do not yet execute these compressed
formats. Rather than silently transmitting uncompressed samples, raw PCM
TX/RX and automatic room-voice joining are **disabled** until actual
compressed encode/decode adapters and per-speaker framing are integrated.
Consequently voice chat is not yet usable on this branch. An incompatible
listener will be rejected rather than admitted into a silent or broken
session.

The intended no-recompression option is per-speaker compressed streams
forwarded unchanged by the server, with each listener decoding and mixing
locally inside its single Room Voice block. This avoids a server decode/
re-encode cycle while permitting simultaneous speakers. Ogg/Vorbis needs
stream setup/header replay and per-speaker decoder identity; AAC uses
ADTS access units; Opus offers short voice frames and is the first
integration target.

Encoded packet pass-through will be possible for one active talker,
when all listeners accept the exact same codec, with no DSP or mixing.
For simultaneous speakers the server must decode, mix and encode the
room audio or deliver separate independently decoded streams. It must
not pretend multiple compressed payloads can simply be byte-mixed.

## Resource bounds and security

The disabled legacy PCM implementation bounds room buses (64), subscriptions
(256), subscriptions per client (8), PCM framing (20 ms, 640 bytes),
speakers per room (template default 8), and per-speaker / room input
rates (64 / 256 frames per second). Missing membership, disabled
accounts, server-muted users, stale streams and ineligible rooms cannot
write PCM. The mixer clears stale participants after disconnection,
suppresses the local user's own voice, and bounds each recipient's
send queue at 8 KiB. A microphone must be opted in with TALK.

No end-to-end voice hardware test or clean full-package CI build has
been established for this feature yet.
