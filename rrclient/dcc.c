//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/irc.dcc.h>
#include <rrclient/irc.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
/* Native commands/devices consume the reusable IRC DCC session API. */
#include <rrclient/dcc.h>
#include <rrclient/cmd.h>
#include <rrclient/connman.h>
#include <rrclient/ui.h>
#include <rrclient/irc.audio.session.h>
#include <rrclient/voice.h>
#include <rrclient/rooms.h>
#include <rrclient/room.voice.policy.h>
#include <rrclient/room.voice.codec.h>
#include <rrclient/room.voice.opus.h>
#include <rrclient/audio.h>
#include <librrprotocol/ws.binframe.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/rtp.h>
#include <string.h>

/* rrprotocol one-to-one calls use authenticated control sessions and private
 * streams 192..255. Unlike rig media, these never key PTT. WebSocket audio is
 * the initial fallback: future direct/home RTP grants use the same call ID. */
#define VOICE_CLIENT_MAX 16
typedef struct {
   rrconn_t *control;
   char id[33], peer[128];
   unsigned tx_stream, rx_stream;
   uint32_t sequence;
   bool accepted, incoming;
} voice_call_t;
static voice_call_t voice_calls[VOICE_CLIENT_MAX];
#define RR_ROOM_VOICE_MAX 64
typedef struct {
   rrconn_t *connection;
   char room[128], source[64], codec[5];
   uint8_t stream;
   uint32_t sequence;
   uint64_t muted_until;
   bool talk;
   void *encoder;
   int16_t pending[320];
   size_t pending_count;
   struct { void *decoder; char source[64]; uint32_t last_sequence; bool seen; } speakers[256];
} room_voice_session_t;
static room_voice_session_t room_sessions[RR_ROOM_VOICE_MAX];
static room_voice_session_t *room_voice_find(rrconn_t *connection, const char *room) {
   for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
      room_voice_session_t *session = &room_sessions[i];
      if (session->connection == connection &&
          !strcasecmp(session->room, room)) {
         return session;
      }
   }
   return NULL;
}
bool rrclient_room_voice_active(const char *room) {
   if (!room) return false;
   rrconn_t *connection = rrclient_connection_context();
   return room_voice_find(connection, room) != NULL;
}
bool rrclient_room_voice_talking(const char *room) {
   if (!room) return false;
   rrconn_t *connection = rrclient_connection_context();
   room_voice_session_t *session = room_voice_find(connection, room);
   return session && session->talk;
}
bool rrclient_room_voice_available(void) {
   return rr_voice_opus_api() != NULL;
}
static void room_voice_reset_speakers(room_voice_session_t *s) {
   rr_voice_opus_api_t *opus = rr_voice_opus_api();
   for (unsigned j = 0; j < 256; ++j) {
      if (s->speakers[j].decoder && opus) opus->decoder_destroy(s->speakers[j].decoder);
      if (s->speakers[j].source[0]) audio_local_rx_stop(s->speakers[j].source);
   }
   memset(s->speakers, 0, sizeof(s->speakers));
}
static void room_voice_stop(room_voice_session_t *s) {
   if (!s || !s->connection) return;
   rr_voice_opus_api_t *opus = rr_voice_opus_api();
   if (s->encoder && opus) opus->encoder_destroy(s->encoder);
   room_voice_reset_speakers(s);
   memset(s, 0, sizeof(*s));
   event_emit("client.audio.route.changed", NULL, NULL);
}
static bool room_voice_request(rrconn_t *connection, const char *cmd,
                               const char *room, bool talk) {
   if (!connection || !connection->authenticated || !connection->is_ws) return false;
   dict *d = dict_new();
   if (!d) return false;
   dict_add(d, "msg.type", "roomvoice");
   dict_add(d, "roomvoice.cmd", cmd);
   dict_add(d, "roomvoice.room", room);
   if (!strcmp(cmd, "talk")) {
      dict_add_bool(d, "roomvoice.talk", talk);
   }
   if (!strcmp(cmd, "join")) {
      /* The room voice network format is compressed-only. The existing
       * fwdsp radio codecs are NOT yet connected to the room voice bus.
       * Advertise nothing until an actual TX/RX adapter is operational;
       * a server must reject the join instead of falling back to PCM. */
      dict_add(d, "roomvoice.codecs", rrclient_room_voice_available() ? "opus" : "");
      unsigned bandwidth = (unsigned)cfg_get_int("roomvoice.bandwidth-kbps", 512);
      if (bandwidth < 16 || bandwidth > 100000) bandwidth = 512;
      dict_add_uint(d, "roomvoice.bandwidth-kbps", bandwidth);
   }
   bool sent = ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
   return sent;
}

static volatile gint voice_capture_armed;
static volatile gint voice_pending_frames;
#define RR_VOICE_PCM_EVENT "client.voice.pcm"
typedef struct {
   size_t length;
   uint8_t samples[640];
} rr_voice_pcm_t;
static void voice_capture_reconcile(void) {
   bool active = false;
   for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
      if (voice_calls[i].control && voice_calls[i].accepted && voice_calls[i].tx_stream) {
         active = true;
         break;
      }
   }
   for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
      const room_voice_session_t *room = &room_sessions[i];
      if (room->connection && room->talk &&
          !cfg_get_bool("roomvoice.audio.mute", false)) {
         active = true;
         break;
      }
   }
   g_atomic_int_set(&voice_capture_armed, active ? 1 : 0);
   event_emit("client.audio.voice.changed", NULL, active ? "on" : "off");
}
static voice_call_t *voice_find(rrconn_t *c, const char *id, bool create) {
   voice_call_t *free_slot = NULL;
   for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
      voice_call_t *call = &voice_calls[i];
      if (call->control == c && id && !strcmp(call->id, id)) {
         return call;
      }
      if (!call->control && !free_slot) {
         free_slot = call;
      }
   }
   if (!create || !free_slot || !id || strlen(id) != 32) {
      return NULL;
   }
   free_slot->control = c;
   snprintf(free_slot->id, sizeof(free_slot->id), "%s", id);
   return free_slot;
}
static void voice_release(voice_call_t *call) {
   if (!call || !call->control) {
      return;
   }
   if (call->accepted && call->rx_stream) {
      event_emit(IRC_AUDIO_CLOSED_EVENT, call->control, call->id);
   }
   memset(call, 0, sizeof(*call));
   voice_capture_reconcile();
}
bool rrclient_voice_send(rrconn_t *connection, const char *cmd, const char *target, const char *id) {
   if (!connection || !connection->authenticated || !connection->is_ws || !cmd || !*cmd) {
      return false;
   }
   dict *d = dict_new();
   if (!d) {
      return false;
   }
   dict_add(d, "msg.type", "voice");
   dict_add(d, "voice.cmd", cmd);
   if (target && *target) {
      dict_add(d, "voice.target", target);
   }
   if (id && *id) {
      dict_add(d, "voice.call-id", id);
   }
   bool sent = ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
   return sent;
}
void rrclient_room_voice_auto_listen(const char *room) {
   /* Codec workers must be attached before automatic subscriptions.
    * Unimplemented compressed formats are never emulated with PCM16. */
   if (!rrclient_room_voice_available()) {
      return;
   }
   rrconn_t *connection = rrclient_connection_context();
   if (!connection || !connection->authenticated || !connection->is_ws ||
       !rrclient_room_is_joined(room) || rrclient_room_offline(room) ||
       !rr_room_voice_eligible(room, rrclient_room_has_vfos(room)) ||
       room_voice_find(connection, room)) {
      return;
   }
   room_voice_request(connection, "join", room, false);
}
void rrclient_room_voice_auto_leave(const char *room) {
   rrconn_t *connection = rrclient_connection_context();
   if (!connection || !room) return;
   room_voice_session_t *session = room_voice_find(connection, room);
   if (session) {
      room_voice_request(connection, "leave", room, false);
      room_voice_stop(session);
      voice_capture_reconcile();
   }
}
static void room_voice_message(const char *event, const char *json,
                               rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;
   if (!connection || !connection->authenticated || !json) return;
   dict *d = json2dict(json);
   if (!d) return;
   const char *room = dict_get(d, "roomvoice.room", "");
   const char *cmd = dict_get(d, "roomvoice.cmd", "");
   unsigned stream = dict_get_uint(d, "roomvoice.stream", 0);
   const char *codec = dict_get(d, "roomvoice.codec", "");
   if (!rr_room_voice_eligible(room, rrclient_room_has_vfos(room)) ||
       stream < 128 || stream >= 192 ||
       (strcmp(codec, "opus") && *codec)) {
      dict_free(d);
      return;
   }
   room_voice_session_t *session = room_voice_find(connection, room);
   if (!strcmp(cmd, "left")) {
      if (session) room_voice_stop(session);
      voice_capture_reconcile();
      ui_print(ui_active_window_name(), "Room voice left %s", room);
      dict_free(d);
      return;
   }
   if (!strcmp(cmd, "changed")) {
      if (session) {
         /* A codec boundary is a discontinuity even when the new frame
          * duration is identical: do not play or transmit stale packets. */
         session->muted_until = mono_us() + UINT64_C(300000);
         session->sequence++;
         session->pending_count = 0;
         if (session->encoder) {
            rr_voice_opus_api()->encoder_destroy(session->encoder);
            session->encoder = NULL;
         }
         room_voice_reset_speakers(session);
         g_strlcpy(session->codec, codec, sizeof(session->codec));
         ui_print(session->room, "Room voice codec now %s (%s); briefly muted",
                  codec, dict_get(d, "roomvoice.reason", "capability change"));
      }
      dict_free(d);
      return;
   }
   if (strcmp(cmd, "joined") && strcmp(cmd, "status")) {
      dict_free(d);
      return;
   }
   if (!session) {
      for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
         if (!room_sessions[i].connection) {
            session = &room_sessions[i];
            break;
         }
      }
   }
   if (!session) {
      dict_free(d);
      return;
   }
   if (session->connection && session->stream != stream) {
      room_voice_stop(session);
   }
   session->connection = connection;
   session->stream = (uint8_t)stream;
   session->talk = dict_get_bool(d, "roomvoice.talk", false);
   g_strlcpy(session->codec, codec, sizeof(session->codec));
   g_strlcpy(session->room, room, sizeof(session->room));
   const char *profile = rrclient_connection_name(connection);
   if (!rr_room_voice_node_id(session->source, profile ? profile : "", room)) {
      room_voice_stop(session);
      dict_free(d);
      return;
   }
   voice_capture_reconcile();
   event_emit("client.audio.route.changed", NULL, NULL);
   ui_print(ui_active_window_name(), "Room voice %s: listening; microphone %s",
            room, session->talk ? "enabled" : "muted");
   dict_free(d);
}
static void room_voice_frame(const char *event, const void *data, size_t len,
                             rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;
   struct rr_binframe f;
   if (!rrclient_room_voice_available() || !connection || !connection->authenticated ||
       !data || rr_binframe_parse(data, len, &f) ||
       f.hdr.direction != RR_BINFRAME_DIR_RX ||
       f.hdr.stream < 128 || f.hdr.stream >= 192 ||
       f.hdr.subsystem != RR_BINFRAME_SUBSYS_AUDIO ||
       memcmp(f.hdr.codec, "opus", 4) ||
       f.hdr.vfo != RR_BINFRAME_VFO_NA || f.hdr.rig == RR_BINFRAME_RIG_NA ||
       !f.len || f.len > 1275 || len != RR_BINFRAME_HDR_LEN + f.len) return;
   for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
      room_voice_session_t *s = &room_sessions[i];
      if (s->connection != connection || s->stream != f.hdr.stream) continue;
      if (!rrclient_room_is_joined(s->room) || rrclient_room_offline(s->room) ||
          rrclient_room_has_vfos(s->room) || strcmp(s->codec, "opus") ||
          mono_us() < s->muted_until) return;
      unsigned j = f.hdr.rig;
      rr_voice_opus_api_t *opus = rr_voice_opus_api();
      if (!s->speakers[j].decoder) {
         int error = -1;
         s->speakers[j].decoder = opus->decoder_create(16000, 1, &error);
         if (error || !s->speakers[j].decoder) return;
         snprintf(s->speakers[j].source, sizeof(s->speakers[j].source),
                  "%s.%02x", s->source, j);
         const rr_pcm_stream_format_t format = {16000, 1, RR_PCM_S16LE};
         if (!audio_local_rx_start_format(s->speakers[j].source, &format)) {
            opus->decoder_destroy(s->speakers[j].decoder);
            memset(&s->speakers[j], 0, sizeof(s->speakers[j]));
            return;
         }
         event_emit("client.audio.route.changed", NULL, NULL);
      }
      if (s->speakers[j].seen &&
          (int32_t)(f.hdr.sequence - s->speakers[j].last_sequence) <= 0) return;
      int16_t decoded[320];
      int count = opus->decode(s->speakers[j].decoder, f.data,
                               (int)f.len, decoded, 320, 0);
      if (count > 0) {
         s->speakers[j].last_sequence = f.hdr.sequence;
         s->speakers[j].seen = true;
         audio_local_rx_push(s->speakers[j].source, decoded, (size_t)count);
      }
      return;
   }
}
bool cmd_roomvoice(int argc, char **args) {
   const char *usage = "Usage: /roomvoice join|leave|status [#room] | talk on|off [#room]";
   if (argc < 2 || argc > 4) {
      ui_print(ui_active_window_name(), "%s", usage);
      return true;
   }
   rrconn_t *connection = rrclient_connection_context();
   if (!connection || !connection->authenticated || !connection->is_ws) {
      ui_print(ui_active_window_name(), "Room voice requires an authenticated RustyRig WebSocket server");
      return true;
   }
   const char *cmd = args[1];
   if (!rrclient_room_voice_available() &&
       (!strcasecmp(cmd, "join") || !strcasecmp(cmd, "talk"))) {
      ui_print(ui_active_window_name(),
         "Room voice is compressed-only (Opus/AAC/Vorbis). "
         "Live codec adapters are not connected yet; raw PCM is disabled.");
      return true;
   }
   bool talk = !strcasecmp(cmd, "talk");
   const char *room = talk ? (argc >= 4 ? args[3] : rrclient_current_room()) :
                       (argc >= 3 ? args[2] : rrclient_current_room());
   if (!room || !rr_room_voice_eligible(room, rrclient_room_has_vfos(room))) {
      ui_print(ui_active_window_name(), "Room voice is unavailable for VFO, rig or SDR rooms");
      return true;
   }
   if (!rrclient_room_is_joined(room) || rrclient_room_offline(room)) {
      ui_print(ui_active_window_name(), "Join %s before enabling room voice", room);
      return true;
   }
   bool enable = talk && argc >= 3 && !strcasecmp(args[2], "on");
   if (talk && (argc < 3 || (strcasecmp(args[2], "on") && strcasecmp(args[2], "off")))) {
      ui_print(ui_active_window_name(), "%s", usage);
      return true;
   }
   const char *operation = talk ? "talk" : !strcasecmp(cmd, "join") ? "join" :
                           !strcasecmp(cmd, "leave") ? "leave" :
                           !strcasecmp(cmd, "status") ? "status" : NULL;
   if (!operation || !room_voice_request(connection, operation, room, enable)) {
      ui_print(ui_active_window_name(), "Unable to request room voice %s", cmd);
      return true;
   }
   return false;
}
static void voice_message(const char *event, const char *json, rrconn_t *control, void *unused) {
   (void)event;
   (void)unused;
   if (!control || !control->authenticated || !control->is_ws || !json) {
      return;
   }
   dict *d = json2dict(json);
   if (!d) {
      return;
   }
   const char *cmd = dict_get(d, "voice.cmd", "");
   const char *id = dict_get(d, "voice.call-id", "");
   const char *peer = dict_get(d, "voice.peer", "");
   if (strlen(id) != 32 || strlen(peer) >= 128) {
      dict_free(d);
      return;
   }
   if (!strcmp(cmd, "ringing") || !strcmp(cmd, "offer") || !strcmp(cmd, "accepted")) {
      voice_call_t *call = voice_find(control, id, true);
      if (!call) {
         dict_free(d);
         return;
      }
      snprintf(call->peer, sizeof(call->peer), "%s", peer);
      if (!strcmp(cmd, "offer")) {
         call->incoming = true;
         rr_voice_offer_ui_t notice = {0};
         const char *profile = rrclient_connection_name(control);
         snprintf(notice.profile, sizeof(notice.profile), "%s", profile ? profile : "");
         snprintf(notice.peer, sizeof(notice.peer), "%s", peer);
         snprintf(notice.id, sizeof(notice.id), "%s", id);
         notice.rrprotocol = true;
         event_emit_message(&(rr_event_message_t){.name = RR_VOICE_OFFER_UI_EVENT, .sender = "voice", .payload = &notice, .length = sizeof(notice)});
         ui_print(ui_active_window_name(), "Voice call from %s: /voice accept %s or /voice decline %s", peer, id, id);
      } else if (!strcmp(cmd, "accepted")) {
         unsigned tx = dict_get_uint(d, "voice.tx-stream", 0);
         unsigned rx = dict_get_uint(d, "voice.rx-stream", 0);
         if (tx >= 192 && tx <= 255 && rx >= 192 && rx <= 255 && tx != rx) {
            call->tx_stream = tx;
            call->rx_stream = rx;
            call->accepted = true;
            voice_capture_reconcile();
            ui_print(ui_active_window_name(), "Voice call with %s connected via WebSocket audio", peer);
         }
      } else {
         ui_print(ui_active_window_name(), "Ringing %s (voice call %s)", peer, id);
      }
   } else if (!strcmp(cmd, "declined") || !strcmp(cmd, "ended")) {
      voice_call_t *call = voice_find(control, id, false);
      if (call) {
         voice_release(call);
      }
      ui_print(ui_active_window_name(), "Voice call %s: %s", id, cmd);
   }
   dict_free(d);
}
static void voice_frame(const char *event, const void *data, size_t len, rrconn_t *control, void *unused) {
   (void)event;
   (void)unused;
   struct rr_binframe f;
   if (!control || !control->authenticated || !data || rr_binframe_parse(data, len, &f) || f.hdr.direction != RR_BINFRAME_DIR_RX ||
       f.hdr.subsystem != RR_BINFRAME_SUBSYS_AUDIO || f.hdr.rig != RR_BINFRAME_RIG_NA || f.hdr.vfo != RR_BINFRAME_VFO_NA || memcmp(f.hdr.codec, "v0s1", 4) ||
       f.len == 0 || f.len > 640 || (f.len & 1u) || len != RR_BINFRAME_HDR_LEN + f.len) {
      return;
   }
   for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
      voice_call_t *call = &voice_calls[i];
      if (call->control != control || !call->accepted || call->rx_stream != f.hdr.stream) {
         continue;
      }
      irc_audio_pcm_t received = {.attachment = call->id, .samples = f.data, .length = f.len};
      event_emit_binary(IRC_AUDIO_PCM_EVENT, control, &received, sizeof(received));
      return;
   }
}
static void voice_disconnected(const char *event, const char *data, rrconn_t *control, void *unused) {
   for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
      if (room_sessions[i].connection == control) {
         room_voice_stop(&room_sessions[i]);
      }
   }
   (void)event;
   (void)data;
   (void)unused;
   for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
      if (voice_calls[i].control == control) {
         voice_release(&voice_calls[i]);
      }
   }
}
/* Core-only sender: packet framing and connection writes must not run in
 * the fwdsp microphone callback thread. */
static void voice_pcm_core(const rr_event_message_t *message, void *unused) {
   (void)unused;
   g_atomic_int_add(&voice_pending_frames, -1);
   if (!message || !message->payload || message->length != sizeof(rr_voice_pcm_t)) {
      return;
   }
   const rr_voice_pcm_t *pcm = message->payload;
   if (!pcm->length || pcm->length > sizeof(pcm->samples) || (pcm->length & 1u)) {
      return;
   }
   /* Room speech travels as Opus; never raw PCM or radio PTT. */
   rr_voice_opus_api_t *opus = rr_voice_opus_api();
   if (opus && !cfg_get_bool("roomvoice.audio.mute", false)) {
      for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; ++i) {
         room_voice_session_t *s = &room_sessions[i];
         if (!s->connection || !s->connection->authenticated || !s->talk ||
             strcmp(s->codec, "opus") || mono_us() < s->muted_until ||
             !rrclient_room_is_joined(s->room) || rrclient_room_offline(s->room))
             continue;
         if (!s->encoder) {
            int error = -1;
            s->encoder = opus->encoder_create(16000, 1, 2048, &error);
            if (error || !s->encoder) {
               s->encoder = NULL;
               continue;
            }
         }
         for (size_t off = 0; off + 1 < pcm->length;) {
            size_t take = MIN(320 - s->pending_count, (pcm->length - off) / 2);
            for (size_t j = 0; j < take; j++) {
               size_t n = off + j * 2;
               s->pending[s->pending_count + j] =
                   (int16_t)((uint16_t)pcm->samples[n] |
                             ((uint16_t)pcm->samples[n + 1] << 8));
            }
            off += take * 2;
            s->pending_count += take;
            if (s->pending_count != 320) break;
            s->pending_count = 0;
            unsigned char encoded[1275];
            int bytes = opus->encode(s->encoder, s->pending, 320,
                                     encoded, sizeof(encoded));
            if (bytes <= 0) continue;
            uint8_t *frame = NULL;
            int size = rr_binframe_frame(&frame, RR_BINFRAME_SUBSYS_AUDIO, "opus",
                       RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA,
                       s->stream, s->sequence++, mono_us(), encoded, (size_t)bytes);
            if (size > 0 && frame)
               rrclient_send_tx_audio_frame(s->connection, frame, (size_t)size, false);
            free(frame);
         }
      }
   }
   for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
      voice_call_t *call = &voice_calls[i];
      if (!call->accepted || !call->control || !call->control->authenticated ||
          !call->tx_stream || cfg_get_bool("voice.audio.mute", false)) {
         continue;
      }
      uint8_t *packet = NULL;
      int size = rr_binframe_frame(&packet, RR_BINFRAME_SUBSYS_AUDIO, "v0s1", RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA,
                                   (uint8_t)call->tx_stream, call->sequence++, mono_us(), pcm->samples, pcm->length);
      if (size > 0 && packet) {
         rrclient_send_tx_audio_frame(call->control, packet, (size_t)size, false);
      }
      free(packet);
   }
}
void rrclient_voice_capture(const void *pcm, size_t len) {
   if (!pcm || !len || (len & 1u) || !g_atomic_int_get(&voice_capture_armed)) {
      return;
   }
   const uint8_t *p = pcm;
   for (size_t off = 0; off < len; off += 640) {
      rr_voice_pcm_t chunk = {0};
      chunk.length = MIN(len - off, sizeof(chunk.samples));
      memcpy(chunk.samples, p + off, chunk.length);
      /* Bounded 12-frame (240 ms) queue: drop stale microphone audio
       * rather than replaying speech after the UI or network stalls. */
      if (g_atomic_int_add(&voice_pending_frames, 1) >= 12) {
         g_atomic_int_add(&voice_pending_frames, -1);
         continue;
      }
      event_emit_message(&(rr_event_message_t){.name = RR_VOICE_PCM_EVENT, .sender = "capture", .payload = &chunk, .length = sizeof(chunk)});
   }
}
bool cmd_voice(int argc, char **args) {
   if (argc < 2 || argc > 3) {
      ui_print(ui_active_window_name(), "Usage: /voice call NICK | accept|decline|hangup ID | status");
      return true;
   }
   rrconn_t *c = rrclient_connection_context();
   if (!c || !c->authenticated || !c->is_ws) {
      ui_print(ui_active_window_name(), "rrprotocol voice requires an authenticated RustyRig server");
      return true;
   }
   if (!strcasecmp(args[1], "status") && argc == 2) {
      for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
         if (voice_calls[i].control == c) {
            ui_print(ui_active_window_name(), "%s: %s (%s) %s", voice_calls[i].peer, voice_calls[i].id, voice_calls[i].accepted ? "WebSocket audio" : "ringing",
                     voice_calls[i].incoming ? "incoming" : "outgoing");
         }
      }
      return false;
   }
   if (argc != 3 || !*args[2]) {
      return true;
   }
   const char *cmd = !strcasecmp(args[1], "call")      ? "offer"
                     : !strcasecmp(args[1], "accept")  ? "accept"
                     : !strcasecmp(args[1], "decline") ? "decline"
                     : !strcasecmp(args[1], "hangup")  ? "hangup"
                                                       : NULL;
   if (!cmd) {
      return true;
   }
   const char *id = args[2];
   voice_call_t *call = NULL;
   if (strcmp(cmd, "offer")) {
      call = voice_find(c, id, false);
      if (!call) {
         for (unsigned i = 0; i < VOICE_CLIENT_MAX; i++) {
            if (voice_calls[i].control == c && !strcasecmp(voice_calls[i].peer, id)) {
               call = &voice_calls[i];
               break;
            }
         }
      }
      if (!call) {
         ui_print(ui_active_window_name(), "Unknown call %s", id);
         return true;
      }
      id = call->id;
      /* A ringing caller cannot accept their own invitation. */
      if (!strcmp(cmd, "accept") && !call->incoming) {
         return true;
      }
   }
   bool sent = rrclient_voice_send(c, cmd, !strcmp(cmd, "offer") ? args[2] : NULL, strcmp(cmd, "offer") ? id : NULL);
   if (sent && !strcmp(cmd, "hangup")) {
      voice_release(call);
   }
   if (!sent) {
      ui_print(ui_active_window_name(), "Unable to send voice %s", cmd);
   }
   return !sent;
}
/* Only window routing is client state; the library owns every DCC session. */
static struct {
   rrconn_t *client;
   unsigned id;
   char window[512];
} dcc_windows[IRC_DCC_MAX_SESSIONS];
static const char *dcc_window(rrconn_t *client, unsigned id, bool bind_current) {
   unsigned empty = IRC_DCC_MAX_SESSIONS;

   for (unsigned i = 0; i < IRC_DCC_MAX_SESSIONS; i++) {
      if (dcc_windows[i].id == id && dcc_windows[i].client == client) {
         if (bind_current) {
            snprintf(dcc_windows[i].window, sizeof(dcc_windows[i].window), "%s", ui_active_window_name() ? ui_active_window_name() : "STATUS");
         }

         return dcc_windows[i].window;
      }

      if (!dcc_windows[i].id && empty == IRC_DCC_MAX_SESSIONS) {
         empty = i;
      }
   }

   const char *active = ui_active_window_name();
   const char *window = active ? active : "STATUS";

   if (empty == IRC_DCC_MAX_SESSIONS) {
      return window;
   }
   dcc_windows[empty].client = client;
   dcc_windows[empty].id = id;
   snprintf(dcc_windows[empty].window, sizeof(dcc_windows[empty].window), "%s", window);

   return dcc_windows[empty].window;
}

static void offered(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)user;
   dict *notice = data ? json2dict(data) : NULL;

   if (!notice) {
      return;
   }
   const char *nick = dict_get(notice, "dcc.nick", "");
   const char *profile = rrclient_connection_name(client);
   ui_print(ui_active_window_name(), "DCC AUDIO %s offer from %s on %s; /dcc audio accept %s to connect", dict_get_bool(notice, "dcc.tx", false) ? "TX" : "RX",
            nick, profile ? profile : "IRC", nick);
   /* GTK receives an ordinary bounded UI event instead of raw CTCP data.
    * It must still ask for explicit acceptance; nothing transmits here. */
   if (*nick && strlen(nick) <= NICKLEN) {
      rr_voice_offer_ui_t offer = {0};
      snprintf(offer.peer, sizeof(offer.peer), "%s", nick);
      snprintf(offer.profile, sizeof(offer.profile), "%s", profile ? profile : "");
      event_emit_message(&(rr_event_message_t){.name = RR_VOICE_OFFER_UI_EVENT, .sender = "dcc", .payload = &offer, .length = sizeof(offer)});
   }
   dict_free(notice);
}

static unsigned list_audio(void) {
   unsigned count = 0;
   irc_audio_session_t session;

   for (unsigned i = 0; irc_audio_session_get(i, &session); i++) {
      const char *profile = rrclient_connection_name(session.control);
      ui_print(ui_active_window_name(), "DCC AUDIO %s %s (%s, %s): %s [%s]", session.nick, session.tx ? "TX" : "RX", session.outgoing ? "outgoing" : "incoming",
               session.active     ? "active"
               : session.accepted ? "waiting for peer"
                                  : "awaiting acceptance",
               session.endpoint, profile ? profile : "IRC");
      count++;
   }

   return count;
}

static bool cmd_audio(int argc, char **args) {
   if (argc < 1 || !args) {
      return true;
   }
   bool action = argc > 2 && (!strcasecmp(args[2], "accept") || !strcasecmp(args[2], "close"));
   int nick_arg = action ? 3 : 2;

   if (strcasecmp(args[1], "audio") || argc < nick_arg + 1 || argc > nick_arg + 2 ||
       (argc == nick_arg + 2 && strcasecmp(args[nick_arg + 1], "tx") && strcasecmp(args[nick_arg + 1], "rx"))) {
      ui_print(ui_active_window_name(), "Usage: /dcc | /dcc audio [accept|close] NICK [tx|rx]");

      return true;
   }

   if (!rrclient_connection_context() || rrclient_connection_context()->is_ws || !rrclient_connection_context()->authenticated) {
      ui_print(ui_active_window_name(), "DCC voice requires a connected IRC server");

      return true;
   }
   unsigned directions = argc == nick_arg + 1 ? IRC_AUDIO_BOTH : !strcasecmp(args[nick_arg + 1], "tx") ? IRC_AUDIO_TX : IRC_AUDIO_RX;
   const char *nick = args[nick_arg];
   bool result;

   if (action && !strcasecmp(args[2], "accept")) {
      result = irc_audio_accept(rrclient_connection_context(), nick, directions);
   } else if (action) {
      result = irc_audio_close(rrclient_connection_context(), nick, directions) != 0;
   } else {
      irc_audio_options_t options = {.bind = dict_get(cfg, "dcc.audio.bind", "0.0.0.0"),
                                     .host = dict_get(cfg, "dcc.audio.host", ""),
                                     .port_min = cfg_get_int("dcc.audio.port-min", 10000),
                                     .port_max = cfg_get_int("dcc.audio.port-max", 10099),
                                     .encrypt = cfg_get_bool("dcc.audio.encrypt", false)};

      if (!rr_rtp_supported(options.encrypt)) {
         ui_print(ui_active_window_name(), "DCC RTP transport is unavailable in this build");

         return true;
      }
      result = irc_audio_offer(rrclient_connection_context(), nick, directions, &options);
   }

   if (result) {
      ui_print(ui_active_window_name(), "DCC AUDIO %s: %s", nick, action ? args[2] : "offer sent");
   } else {
      ui_print(ui_active_window_name(),
               action ? "No usable DCC AUDIO session for %s" : "Unable to offer DCC AUDIO to %s; check the advertised IP and UDP port range", nick);
   }

   return !result;
}

static unsigned list_sessions(void) {
   unsigned count = list_audio();
   irc_dcc_session_t session;

   for (unsigned i = 0; irc_dcc_session_get(i, &session); i++) {
      const char *profile = rrclient_connection_name(session.control);
      const char *state = session.state == IRC_DCC_PENDING      ? "awaiting acceptance"
                          : session.state == IRC_DCC_LISTENING  ? "waiting for peer"
                          : session.state == IRC_DCC_CONNECTING ? "connecting"
                                                                : "active";
      ui_print(ui_active_window_name(), "DCC #%u %s %s (%s, %s) %s: %llu/%s [%s]", session.id, session.type == IRC_DCC_CHAT ? "CHAT" : "SEND", session.nick,
               session.outgoing ? "outgoing" : "incoming", state, session.filename, (unsigned long long)session.transferred,
               session.size_known ? "known size" : "unknown size", profile ? profile : "IRC");

      if (session.type == IRC_DCC_SEND && session.size_known) {
         ui_print(ui_active_window_name(), "  Total: %llu bytes; acknowledged: %llu", (unsigned long long)session.size,
                  (unsigned long long)session.acknowledged);
      }
      count++;
   }

   if (!count) {
      ui_print(ui_active_window_name(), "No active or pending DCC sessions");
   }

   return count;
}

static char *command_rest(int argc, char **args, int first) {
   size_t size = 1;

   for (int i = first; i < argc; i++) {
      if (!args[i]) {
         return NULL;
      }
      size_t length = strlen(args[i]);

      /* Include one separator per argument, with room for the NUL.
       * Never let untrusted command arguments wrap the allocation size. */
      if (size >= SIZE_MAX || length > SIZE_MAX - size - 1) {
         return NULL;
      }
      size += length + 1;
   }

   char *result = malloc(size);

   if (!result) {
      return NULL;
   }
   size_t length = 0;

   for (int i = first; i < argc; i++) {
      if (i != first) {
         result[length++] = ' ';
      }
      size_t n = strlen(args[i]);
      memcpy(result + length, args[i], n);
      length += n;
   }
   result[length] = '\0';

   if (length >= 2 && result[0] == '"' && result[length - 1] == '"') {
      memmove(result, result + 1, length - 2);
      result[length - 2] = 0;
   }

   return result;
}

static bool session_id(const char *text, unsigned *id) {
   if (!text || !*text) {
      return false;
   }

   if (*text == '#') {
      text++;
   }
   unsigned result = 0;

   for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
      if (*p < '0' || *p > '9' || result > (UINT_MAX - (*p - '0')) / 10) {
         return false;
      }
      result = result * 10 + *p - '0';
   }

   *id = result;

   return result != 0;
}

static bool matching_session(unsigned id, irc_dcc_type_t type, bool pending) {
   irc_dcc_session_t session;

   for (unsigned i = 0; irc_dcc_session_get(i, &session); i++) {
      if (session.control == rrclient_connection_context() && session.id == id && session.type == type && (!pending || session.state == IRC_DCC_PENDING)) {
         return true;
      }
   }

   return false;
}

static bool receive_file(unsigned id, int argc, char **args, int first, bool download) {
   irc_dcc_session_t session;
   bool found = false;

   for (unsigned i = 0; irc_dcc_session_get(i, &session); i++) {
      if (session.control == rrclient_connection_context() && session.id == id && session.type == IRC_DCC_SEND && !session.outgoing &&
          session.state == IRC_DCC_PENDING) {
         found = true;
         break;
      }
   }

   if (!found) {
      return false;
   }

   char *path = NULL;
   char *input = argc > first ? command_rest(argc, args, first) : NULL;

   if (argc > first && !input) {
      return false;
   }

   if (input && (!download || strchr(input, '/') || strchr(input, '\\'))) {
      path = expand_path(input);
      free(input);
   } else {
      /* An offered path is metadata, never permission to write outside the download directory. Accept only its final Unix/Windows component. */
      const char *name = input ? input : session.filename;

      for (const char *p = name; *p; p++) {
         if (*p == '/' || *p == '\\') {
            name = p + 1;
         }
      }

      if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) {
         free(input);

         return false;
      }

      for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
         if (*p < 32 || *p == 127) {
            free(input);

            return false;
         }
      }

      char *directory = expand_path("~/rrfiles/Downloads/DCC");

      if (!directory || !mkdir_p(directory)) {
         ui_print(ui_active_window_name(), "Cannot create the DCC download directory");
         free(directory);
         free(input);

         return false;
      }
      size_t size = strlen(directory) + strlen(name) + 2;
      path = malloc(size);

      if (path) {
         snprintf(path, size, "%s/%s", directory, name);
      }
      free(directory);
      free(input);
   }

   if (!path) {
      return false;
   }
   bool result = false;
#ifdef HOST_POSIX
   int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);

   if (fd < 0) {
      ui_print(ui_active_window_name(), "Cannot create %s; choose a new destination file", path);
   } else {
      result = irc_dcc_accept(rrclient_connection_context(), id, fd);
      close(fd);

      if (!result) {
         unlink(path);
      }
   }
#endif

   if (result) {
      (void)dcc_window(rrclient_connection_context(), id, true);
      ui_print(ui_active_window_name(), "DCC #%u receiving into %s", id, path);
   }
   free(path);

   return result;
}

bool cmd_dcc(int argc, char **args) {
   if (argc < 1 || !args) {
      return true;
   }

   if (argc == 1) {
      list_sessions();

      return false;
   }

   if (!strcasecmp(args[1], "audio")) {
      return cmd_audio(argc, args);
   }
   bool getting = !strcasecmp(args[1], "get");
   bool chat = !strcasecmp(args[1], "chat"), file = !strcasecmp(args[1], "send");

   if (!chat && !file && !getting) {
      goto usage;
   }

   if (!rrclient_connection_context() || rrclient_connection_context()->is_ws || !rrclient_connection_context()->authenticated) {
      ui_print(ui_active_window_name(), "DCC requires a connected IRC server");

      return true;
   }

   if (argc < 3) {
      goto usage;
   }

   if (getting) {
      unsigned id;

      if (!session_id(args[2], &id) || !matching_session(id, IRC_DCC_SEND, true)) {
         ui_print(ui_active_window_name(), "No matching SEND session on this IRC connection");

         return true;
      }

      return !receive_file(id, argc, args, 3, true);
   }
   bool accepting = !strcasecmp(args[2], "accept"), closing = !strcasecmp(args[2], "close"), message = chat && !strcasecmp(args[2], "msg");
   irc_dcc_type_t type = chat ? IRC_DCC_CHAT : IRC_DCC_SEND;

   if (accepting || closing || message) {
      unsigned id;

      if (argc < 4 || !session_id(args[3], &id) || !matching_session(id, type, accepting)) {
         ui_print(ui_active_window_name(), "No matching %s session on this IRC connection", chat ? "CHAT" : "SEND");

         return true;
      }
      bool result = false;

      if (closing && argc == 4) {
         result = irc_dcc_close(rrclient_connection_context(), id);
      } else if (message && argc >= 5) {
         char *text = command_rest(argc, args, 4);

         if (text) {
            result = irc_dcc_chat_send(rrclient_connection_context(), id, text);

            if (result) {
               ui_print(ui_active_window_name(), "DCC #%u <you> %s", id, text);
            }
            free(text);
         }
      } else if (accepting && chat && argc == 4) {
         result = irc_dcc_accept(rrclient_connection_context(), id, -1);
      } else if (accepting && file && argc >= 5) {
         result = receive_file(id, argc, args, 4, false);
      } else {
         goto usage;
      }

      if (result && accepting) {
         (void)dcc_window(rrclient_connection_context(), id, true);
      }

      if (!result) {
         ui_print(ui_active_window_name(), "DCC operation failed; the session may be inactive or its output queue busy");
      }

      return !result;
   }
   irc_dcc_options_t options = {.bind = dict_get(cfg, "dcc.bind", "0.0.0.0"),
                                .host = dict_get(cfg, "dcc.host", ""),
                                .port_min = cfg_get_int("dcc.port-min", 10000),
                                .port_max = cfg_get_int("dcc.port-max", 10099)};
   unsigned id = 0;

   if (chat && argc == 3) {
      id = irc_dcc_offer_chat(rrclient_connection_context(), args[2], &options);
   } else if (file && argc >= 4) {
      char *input = command_rest(argc, args, 3), *path = input ? expand_path(input) : NULL;
      free(input);

      if (!path) {
         return true;
      }
#ifdef HOST_POSIX
      int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);

      if (fd >= 0) {
         const char *name = strrchr(path, '/');
         id = irc_dcc_offer_file(rrclient_connection_context(), args[2], name ? name + 1 : path, fd, &options);
         close(fd);
      }
#endif
      free(path);
   } else {
      goto usage;
   }

   if (!id) {
      ui_print(ui_active_window_name(), "Unable to offer DCC; check the file, advertised IP and TCP port range");
   }

   return id == 0;
usage:
   ui_print(ui_active_window_name(), "Usage: /dcc | /dcc audio [accept|close] NICK [tx|rx] | /dcc chat NICK | /dcc chat accept|close ID | /dcc chat msg ID "
                                     "TEXT | /dcc send NICK PATH | /dcc get ID [FILENAME] | /dcc send close ID");

   return true;
}

static void dcc_notice(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)user;
   dict *d = data ? json2dict(data) : NULL;

   if (!d) {
      return;
   }
   const char *status = dict_get(d, "dcc.status", ""), *type = dict_get(d, "dcc.type", "CHAT"), *nick = dict_get(d, "dcc.nick", "");
   unsigned id = dict_get_uint(d, "dcc.id", 0);
   const char *profile = rrclient_connection_name(client);
   const char *window = dcc_window(client, id, false);

   if (!strcmp(status, "offer")) {
      if (!strcmp(type, "SEND")) {
         ui_print(window, "DCC #%u SEND offer from %s on %s: %s (%llu bytes); /dcc get %u [optional-filename]", id, nick, profile ? profile : "IRC",
                  dict_get(d, "dcc.filename", ""), dict_get_ullong(d, "dcc.size", 0), id);
      } else {
         ui_print(window, "DCC #%u CHAT offer from %s on %s; /dcc chat accept %u", id, nick, profile ? profile : "IRC", id);
      }
   } else {
      ui_print(window, "DCC #%u %s %s: %s %s (%llu bytes)", id, type, nick, status, dict_get(d, "dcc.text", ""), dict_get_ullong(d, "dcc.transferred", 0));
   }

   if (!strcmp(status, "closed") || !strcmp(status, "complete") || !strcmp(status, "error")) {
      for (unsigned i = 0; i < IRC_DCC_MAX_SESSIONS; i++) {
         if (dcc_windows[i].client == client && dcc_windows[i].id == id) {
            memset(&dcc_windows[i], 0, sizeof(dcc_windows[i]));
         }
      }
   }
   dict_free(d);
}

static void dcc_chat(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)client;
   (void)user;
   dict *d = data ? json2dict(data) : NULL;

   if (!d) {
      return;
   }
   const char *text = dict_get(d, "dcc.text", "");
   const char *window = dcc_window(client, dict_get_uint(d, "dcc.id", 0), false);

   if (!strncmp(text, "\001ACTION ", 8)) {
      char *action = strdup(text + 8);

      if (action) {
         size_t length = strlen(action);

         if (length && action[length - 1] == '\001') {
            action[length - 1] = 0;
         }
         ui_print(window, "DCC #%u * %s %s", dict_get_uint(d, "dcc.id", 0), dict_get(d, "dcc.nick", ""), action);
         free(action);
      }
   } else {
      ui_print(window, "DCC #%u <%s> %s", dict_get_uint(d, "dcc.id", 0), dict_get(d, "dcc.nick", ""), text);
   }
   dict_free(d);
}

struct dcc_output {
   const char *event, *data;
   rrconn_t *client;
   event_cb_t callback;
};
static void dcc_output_deliver(void *data) {
   struct dcc_output *output = data;
   output->callback(output->event, output->data, output->client, NULL);
}

static void dcc_output_event(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)user;
   struct dcc_output output = {.event = event,
                               .data = data,
                               .client = client,
                               .callback = !strcmp(event, IRC_AUDIO_OFFER_EVENT) ? offered
                                           : !strcmp(event, IRC_DCC_CHAT_EVENT)  ? dcc_chat
                                                                                 : dcc_notice};
   rrclient_connection_dispatch(client, dcc_output_deliver, &output);
}

void rrclient_dcc_register_events(void) {
   irc_audio_sessions_init();
   irc_dcc_init();
   event_on(IRC_DCC_EVENT, dcc_output_event, NULL);
   event_on(IRC_DCC_CHAT_EVENT, dcc_output_event, NULL);
   event_on(IRC_AUDIO_OFFER_EVENT, dcc_output_event, NULL);
   event_on("ws.msg.voice", voice_message, NULL);
   event_on("ws.msg.roomvoice", room_voice_message, NULL);
   event_on_binary("roomvoice.frame", room_voice_frame, NULL);
   event_on_message_domain_token(RR_VOICE_PCM_EVENT, voice_pcm_core, NULL, "core");
   event_on_binary("voice.frame", voice_frame, NULL);
   event_on("disconnected", voice_disconnected, NULL);
}

void rrclient_dcc_poll(void) {
   irc_audio_sessions_poll();
   irc_dcc_poll();
}

void rrclient_dcc_capture(const void *pcm, size_t length) {
   if (!cfg_get_bool("dcc.audio.mute", false)) {
      irc_audio_send_pcm(NULL, pcm, length);
   }
   if (!cfg_get_bool("voice.audio.mute", false) ||
       !cfg_get_bool("roomvoice.audio.mute", false)) {
      rrclient_voice_capture(pcm, length);
   }
}
