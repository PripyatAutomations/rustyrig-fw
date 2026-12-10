// librrprotocol/srv.http.c
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// Do not pay money for this, except donations to the project, if you wish to.
// The software is not for sale. It is freely available, always.
//
// Licensed under MIT license, if built without mongoose or GPL if built with.
// Here we deal with http requests using mongoose
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <limits.h>
#include <arpa/inet.h>
#include <time.h>
#ifdef HOST_POSIX
#include <fcntl.h>
#include <errno.h>
#endif
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <librustyaxe/transport.mongoose.h>
#include <librrprotocol/server.events.h>
#include <librrprotocol/traffic.h>
#include <librrprotocol/media.health.h>
#include <librrprotocol/wire.h>
#include <librrprotocol/wire-version.h>
#include <librrprotocol/ws.serial.h>
#include <rrclient/room.voice.policy.h>
#include <rrclient/room.voice.codec.h>
#include <rrclient/room.voice.mix.h>
#include <rrclient/audio.graph.h>
#include <rrclient/signal.gate.h>

extern time_t now;

// This defines a hard-coded fallback path for httpd root, if not set in config
#ifdef HOST_POSIX
#ifndef INSTALL_PREFIX
#define WWW_ROOT_FALLBACK "./www"
#define WWW_404_FALLBACK "./www/404.html"
#endif // !INSTALL_PREFIX
#else
#define WWW_ROOT_FALLBACK "fs:www/"
#define WWW_404_FALLBACK "fs:www/404.html"
#endif // HOST_POSIX.else

char www_root[PATH_MAX];
char www_fw_ver[128];
char www_headers[32768];
char www_404_path[PATH_MAX];
rrconn_t *http_client_list = NULL;

#if defined(USE_MONGOOSE)
extern struct mg_mgr mg_mgr;
extern struct mg_tls_opts tls_opts;
#endif // USE_MONGOOSE

static const char s_content_type[] = "Content-Type: ";
static const struct {
   const char *shortname;
   const char *msg;
} http_res_types[] = {{"7z", "application/x-7z-compressed\r\n"},
                      {"css", "text/css\r\n"},
                      {"htm", "text/html\r\n"},
                      {"html", "text/html\r\n"},
                      {"ico", "image/x-icon\r\n"},
                      {"js", "application/javascript\r\n"},
                      {"json", "application/json\r\n"},
                      {"jpg", "image/jpeg\r\n"},
                      {"mp3", "audio/mpeg\r\n"},
                      {"ogg", "audio/ogg\r\n"},
                      {"otf", "font/otf\r\n"},
                      {"png", "image/png\r\n"},
                      {"svg", "image/svg\r\n"},
                      {"tar", "application/x-tar\r\n"},
                      {"ttf", "font/ttf\r\n"},
                      {"txt", "text/plain\r\n"},
                      {"wasm", "application/wasm\r\n"},
                      {"webp", "image/webp\r\n"},
                      {"woff", "font/woff\r\n"},
                      {"woff2", "font/woff2\r\n"},
                      {"zip", "application/zip\r\n"},
                      {NULL, NULL}};

// Perform various checks on synthesized URLs to make sure the user isn't up to
// anything shady...
bool check_url(const char *path) {
   if (!path) {
      return true;
   }

   for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
      if (*p < 32 || *p == 127 || *p == '\\' || (*p == '.' && (p == (const unsigned char *)path || p[-1] == '/'))) {
         return true;
      }
   }

   return false;
}

// Returns HTTP Content-Type for the chosen short name (save some memory)
const char *http_content_type(const char *type) {
   if (!type) {
      return NULL;
   }

   int items = (sizeof(http_res_types) / sizeof(http_res_types[0]));

   for (int i = 0; i < items; i++) {
      // end of table marker?
      if (!http_res_types[i].shortname && !http_res_types[i].msg) {
         break;
      }

      if (!http_res_types[i].shortname || !http_res_types[i].msg) {
         continue;
      }

      // compare the short name
      if (strcasecmp(http_res_types[i].shortname, type) == 0) {
         return http_res_types[i].msg;
      }
   }

   return "text/plain\r\n";
}

#ifdef USE_MONGOOSE
// Filesystem bindings are local configuration; clients cannot escape their root
// through encoded traversal, hidden metadata, or a symlink to another directory.
static bool http_static_contained(const char *path) {
#ifdef HOST_POSIX
   char root[PATH_MAX], resolved[PATH_MAX];

   if (!realpath(www_root, root) || !realpath(path, resolved)) {
      return false;
   }
   size_t n = strlen(root);

   return !strcmp(root, "/") || (!strncmp(root, resolved, n) && (!resolved[n] || resolved[n] == '/'));
#else

   return true;
#endif
}

bool http_static(struct mg_http_message *msg, rrconn_t *cptr) {
   struct mg_http_serve_opts opts = http_opts;

   if (!msg || !cptr || !cptr->conn || !msg->uri.buf) {
      return true;
   }
   char path[4096], real_path[8192];
   int path_len = msg->uri.len < sizeof(path) ? mg_url_decode(msg->uri.buf, msg->uri.len, path, sizeof(path), 0) : -1;

   if (path_len <= 0 || (size_t)path_len >= sizeof(path) || memchr(path, '\0', (size_t)path_len) || path[0] != '/' || check_url(path)) {
      mg_http_reply(cptr->conn, 400, "Content-Type: text/plain\r\n", "Invalid path\n");

      return true;
   }

   if (!www_root[0]) {
      mg_http_reply(cptr->conn, 503, "", "Static content unavailable\n");

      return true;
   }
   int n = snprintf(real_path, sizeof(real_path), "%s%s", www_root, path);

   if (n < 0 || (size_t)n >= sizeof(real_path)) {
      mg_http_reply(cptr->conn, 400, "", "Invalid path\n");

      return true;
   }

   if (file_exists(real_path) || is_dir(real_path)) {
      if (!http_static_contained(real_path)) {
         mg_http_reply(cptr->conn, 403, "", "Forbidden\n");

         return true;
      }
   }
   // Mongoose may select these index/gzip alternatives when serving a
   // directory or compressed resource. Check those symlinks as well.
   const char *suffixes[] = {".gz", "/index.html", "/index.shtml", "/index.html.gz"};

   for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
      char candidate[8192];
      int length = snprintf(candidate, sizeof(candidate), "%s%s", real_path, suffixes[i]);

      if (length < 0 || (size_t)length >= sizeof(candidate)) {
         continue;
      }

      if (file_exists(candidate) && !http_static_contained(candidate)) {
         mg_http_reply(cptr->conn, 403, "", "Forbidden\n");

         return true;
      }
   }

   // Use Mongoose's MIME mapping and 404 handling.
   // Uploads, deletion, directory listing or SSI processing are NOT enabled by our serve options.
   mg_http_serve_dir(cptr->conn, msg, &opts);

   return true;
}

#endif /* USE_MONGOOSE: static HTTP serving */

static bool ws_handle_pong(rrconn_t *cptr, dict *d) {
   bool rv = true;

   if (!cptr || !d) {
      Log(LOG_CRAZY, "http.ws", "ws_handle_pong got cptr:<%p> dict<%p>", cptr, d);
      rv = false;
      goto cleanup;
   }
   char *ip = cptr->user_ip;
   int port = cptr->user_port;

   time_t msg_ts = dict_get_ulong(d, "msg.ts", 0);

   if (!msg_ts) {
      Log(LOG_WARN, "http.ws", "ws_handle_pong: PONG from user with no timestamp");
      rv = false;
      goto cleanup;
   } else {
      Log(LOG_CRAZY, "http.ws", "ws_handle_pong: PONG from user %s with ts:|%lu|", (*cptr->chatname ? cptr->chatname : "<UNAUTHENTICATED>"), msg_ts);
   }

   // RTT measurement: echo the monotonic ping.ts (real microseconds) back and diff it here
   long long ping_mono = dict_get_llong(d, "ping.ts", 0);
   long long current_mono = mono_us();

   if (ping_mono > 0 && ping_mono <= current_mono) {
      long long rtt_us = current_mono - ping_mono;

      if (rtt_us < 0) {
         rtt_us = 0; // shouldn't happen on a monotonic clock
      }
      long long rtt = rtt_us / 1000;
      cptr->latency_ms = rtt > INT_MAX ? INT_MAX : (int)rtt;
      last_ping_rtt_ms = rtt;
      cptr->ping_rtt_ms = rtt;
      rr_media_rtt_sample(cptr, rtt_us);
      Log(LOG_INFO, "ping", "RTT to user %s: %lld ms (%lld us) (global last_ping_rtt_ms=%lld)", cptr->chatname, rtt, rtt_us, last_ping_rtt_ms);

      // Let higher layers (audio/etc) track latency
      dict *lat = dict_new();
      dict_add_llong(lat, "latency.rtt", rtt);
      dict_add_llong(lat, "latency.rtt_us", rtt_us);
      event_emit_dict("latency", cptr, lat);
      dict_free(lat);
   }

   if (msg_ts <= 0 || msg_ts > now || now - msg_ts > HTTP_PING_TIME) {
      Log(LOG_DEBUG, "http.pong", "Late ping for cptr:<%p> from %s:%d ts: %li + %li (timeout) < now %li", cptr, ip, port, msg_ts, HTTP_PING_TIMEOUT, now);
      ws_kick_client(cptr, "Network Error: PING expired");
      rv = false;
      goto cleanup;
   } else {
      cptr->last_heard = now;
      // The pong response is valid, update the client's data
      cptr->last_ping = 0;
      cptr->ping_attempts = 0;
      Log(LOG_CRAZY, "http.pong", "Reset user %s last_heard to now:[%li] and last_ping to 0", (*cptr->chatname ? cptr->chatname : "<UNAUTHENTICATED>"), now);
   }

cleanup:

   return rv;
}

/* Private rrprotocol peer-call signaling. This does not grant media:
 * an accepted call must subsequently obtain call-scoped media attachments
 * (not the shared rig channel registry). No client-supplied from/identity. */
#ifdef HOST_POSIX
/* Each room is one authorized, non-rig, WebSocket voice bus. Stream
 * numbers 128..191 are reserved within codec r0s1; the distinct codec
 * prevents collision with linked rig streams that share this number range.
 * All receive copies are strictly limited to explicitly joined listeners. */
#define RR_ROOM_VOICE_MAX 64
#define RR_ROOM_VOICE_PARTICIPANTS 256
typedef struct {
   char name[128];
   char codec[5];
   uint32_t next_sequence;
   uint64_t muted_until;
   unsigned mixer_gain_percent;
   unsigned max_speakers;
   uint64_t window_started;
   unsigned window_frames;
} rr_room_voice_bus_t;
typedef struct {
   rrconn_t *client;
   unsigned bus;
   char codecs[128];
   unsigned budget_kbps;
   uint64_t pcm_window_start;
   unsigned pcm_window_frames;
   int16_t pcm[RR_ROOM_VOICE_SAMPLES];
   bool pcm_ready;
   bool talk;
} rr_room_voice_participant_t;
/* Fail closed until a compressed encoder AND decoder are connected to
 * the room voice bus. Never advertise raw PCM as a fallback, and never
 * negotiate a compressed codec while the server still expects PCM frames.
 * Only populate this list after the corresponding live media path works. */
#define RR_ROOM_VOICE_EXECUTABLE_CODECS ""
static rr_room_voice_bus_t room_voice_buses[RR_ROOM_VOICE_MAX];
static rr_room_voice_participant_t room_voice_members[RR_ROOM_VOICE_PARTICIPANTS];
static guint room_voice_mixer_source;
static gboolean room_voice_mix_clock(gpointer unused);
extern bool ws_client_in_room(const rrconn_t *client, const char *room);
extern bool ws_room_has_vfos(const char *room);
extern void ws_broadcast_room_dict(rrconn_t *sender, dict *message, const char *room);
static void room_voice_reconcile(unsigned bus, const char *reason);
static bool room_voice_allowed(rrconn_t *client, const char *room) {
   /* A queued session can outlive its socket. Verify that the pointer
    * still belongs to the live client list BEFORE dereferencing it. */
   bool present = false;
   for (rrconn_t *current = http_client_list; current; current = current->next) {
      if (current == client) {
         present = true;
         break;
      }
   }
   return present && client->is_ws && client->authenticated &&
          client->user && client->user->enabled &&
          rr_room_voice_eligible(room, ws_room_has_vfos(room)) &&
          ws_client_in_room(client, room);
}
static void room_voice_reap(void) {
   bool removed[RR_ROOM_VOICE_MAX] = {0};
   for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
      rr_room_voice_participant_t *p = &room_voice_members[i];
      if (!p->client) {
         continue;
      }
      if (p->bus >= RR_ROOM_VOICE_MAX ||
          !room_voice_allowed(p->client, room_voice_buses[p->bus].name)) {
         if (p->bus < RR_ROOM_VOICE_MAX) {
            removed[p->bus] = true;
         }
         memset(p, 0, sizeof(*p));
      }
   }
   for (unsigned bus = 0; bus < RR_ROOM_VOICE_MAX; bus++) {
      bool occupied = false;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         if (room_voice_members[i].client && room_voice_members[i].bus == bus) {
            occupied = true;
            break;
         }
      }
      if (!occupied) {
         memset(&room_voice_buses[bus], 0, sizeof(room_voice_buses[bus]));
      } else if (removed[bus]) {
         room_voice_reconcile(bus, "listener disconnected or left the room");
      }
   }
}
static void room_voice_reply(rrconn_t *client, const char *cmd,
                             const char *room, unsigned bus, bool talk) {
   dict *d = dict_new();
   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "roomvoice");
   dict_add(d, "roomvoice.cmd", cmd);
   dict_add(d, "roomvoice.room", room);
   dict_add_uint(d, "roomvoice.stream", 128u + bus);
   dict_add_bool(d, "roomvoice.talk", talk);
   if (bus < RR_ROOM_VOICE_MAX) {
      dict_add(d, "roomvoice.codec", room_voice_buses[bus].codec);
   }
   ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}
/* Policy is room-wide: one codec and no server-side transcoding. The
 * sender is only allowed to deliver frames in that codec. A transition
 * temporarily silences ALL voice outputs while clients reset decoder
 * boundaries. A normal chat notice explains the reason. */
static void room_voice_reconcile(unsigned bus, const char *reason) {
   if (bus >= RR_ROOM_VOICE_MAX || !room_voice_buses[bus].name[0]) {
      return;
   }
   const char *lists[RR_ROOM_VOICE_PARTICIPANTS];
   unsigned budgets[RR_ROOM_VOICE_PARTICIPANTS];
   size_t count = 0;
   for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
      rr_room_voice_participant_t *member = &room_voice_members[i];
      if (member->client && member->bus == bus) {
         lists[count] = member->codecs;
         budgets[count++] = member->budget_kbps;
      }
   }
   if (!count) {
      return;
   }
   const rr_room_voice_codec_t *chosen = rr_room_voice_choose(
       RR_ROOM_VOICE_EXECUTABLE_CODECS, lists, budgets, count);
   if (!chosen) {
      /* No supported common codec: fail closed instead of sending a
       * format that a participant could not decode. */
      room_voice_buses[bus].codec[0] = '\0';
      return;
   }
   rr_room_voice_bus_t *room = &room_voice_buses[bus];
   if (!strcmp(room->codec, chosen->id)) {
      return;
   }
   char old[5];
   snprintf(old, sizeof(old), "%s", room->codec);
   snprintf(room->codec, sizeof(room->codec), "%s", chosen->id);
   room->muted_until = mono_us() + UINT64_C(300000);
   room->next_sequence++;
   for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
      rr_room_voice_participant_t *p = &room_voice_members[i];
      if (!p->client || p->bus != bus) {
         continue;
      }
      dict *message = dict_new();
      if (!message) continue;
      dict_add(message, "msg.type", "roomvoice");
      dict_add(message, "roomvoice.cmd", "changed");
      dict_add(message, "roomvoice.room", room->name);
      dict_add(message, "roomvoice.codec", room->codec);
      dict_add(message, "roomvoice.reason", reason ? reason : "capability change");
      dict_add_uint(message, "roomvoice.stream", 128 + bus);
      ws_send_dict(NULL, p->client, message, WEBSOCKET_OP_TEXT);
      dict_free(message);
   }
   dict *notice = dict_new();
   if (notice) {
      char description[256];
      snprintf(description, sizeof(description),
               "Room voice codec %s -> %s (%s); audio briefly muted.",
               old[0] ? old : "none", room->codec,
               reason ? reason : "membership change");
      dict_add(notice, "msg.type", "talk");
      dict_add(notice, "talk.cmd", "msg");
      dict_add(notice, "talk.from", "RoomVoice");
      dict_add(notice, "talk.target", room->name);
      dict_add(notice, "talk.data", description);
      dict_add(notice, "talk.msg_type", "msg");
      dict_add_ulong(notice, "msg.ts", now);
      ws_broadcast_room_dict(NULL, notice, room->name);
      dict_free(notice);
   }
}
static bool room_voice_signal(rrconn_t *sender, dict *req) {
   const char *room = dict_get(req, "roomvoice.room", "");
   const char *cmd = dict_get(req, "roomvoice.cmd", "");
   if (!sender || !*room || strlen(room) >= 128 ||
       (strcmp(cmd, "join") && strcmp(cmd, "leave") &&
        strcmp(cmd, "talk") && strcmp(cmd, "status"))) {
      return false;
   }
   room_voice_reap();
   rr_room_voice_participant_t *member = NULL, *empty = NULL;
   for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
      rr_room_voice_participant_t *p = &room_voice_members[i];
      if (!p->client && !empty) {
         empty = p;
      }
      if (p->client == sender && p->bus < RR_ROOM_VOICE_MAX &&
          !strcasecmp(room_voice_buses[p->bus].name, room)) {
         member = p;
         break;
      }
   }
   if (!strcmp(cmd, "leave")) {
      if (!member) {
         return false;
      }
      unsigned bus = member->bus;
      memset(member, 0, sizeof(*member));
      room_voice_reply(sender, "left", room, bus, false);
      room_voice_reconcile(bus, "listener left");
      room_voice_reap();
      return true;
   }
   if (!room_voice_allowed(sender, room)) {
      ws_send_error(sender, "Room voice requires membership in an ordinary room without VFOs");
      return false;
   }
   if (!strcmp(cmd, "join") && !member) {
      unsigned subscriptions = 0;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         if (room_voice_members[i].client == sender) {
            subscriptions++;
         }
      }
      if (subscriptions >= 8 || !empty) {
         return false;
      }
      unsigned bus = RR_ROOM_VOICE_MAX;
      for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
         if (!strcasecmp(room_voice_buses[i].name, room)) {
            bus = i;
            break;
         }
      }
      if (bus == RR_ROOM_VOICE_MAX) {
         for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
            if (!room_voice_buses[i].name[0]) {
               bus = i;
               break;
            }
         }
      }
      if (bus == RR_ROOM_VOICE_MAX) {
         return false;
      }
      snprintf(room_voice_buses[bus].name, sizeof(room_voice_buses[bus].name),
               "%s", room);
      if (!room_voice_buses[bus].mixer_gain_percent) {
         /* Copy the server template only when the room is first
          * instantiated. Existing room instances keep their settings. */
         int gain = cfg_get_int("roomvoice.template.gain-percent", 100);
         int voices = cfg_get_int("roomvoice.template.max-speakers", 8);
         room_voice_buses[bus].mixer_gain_percent =
            gain >= 1 && gain <= 400 ? (unsigned)gain : 100;
         room_voice_buses[bus].max_speakers =
            voices >= 1 && voices <= 32 ? (unsigned)voices : 8;
      }
      *empty = (rr_room_voice_participant_t){.client = sender, .bus = bus};
      member = empty;
      if (!room_voice_mixer_source) {
         room_voice_mixer_source = g_timeout_add(20, room_voice_mix_clock, NULL);
      }
      const char *advertised = dict_get(req, "roomvoice.codecs", "");
      /* Only explicitly advertised, executable codecs are considered.
       * Older clients have no room-voice codec negotiation. */
      snprintf(member->codecs, sizeof(member->codecs), "%s",
               advertised && strlen(advertised) < sizeof(member->codecs) ?
               advertised : "");
      member->budget_kbps = dict_get_uint(req, "roomvoice.bandwidth-kbps", 0);
      const char *test_lists[RR_ROOM_VOICE_PARTICIPANTS];
      unsigned test_budgets[RR_ROOM_VOICE_PARTICIPANTS];
      size_t test_count = 0;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         const rr_room_voice_participant_t *p = &room_voice_members[i];
         if (p->client && p->bus == bus) {
            test_lists[test_count] = p->codecs;
            test_budgets[test_count++] = p->budget_kbps;
         }
      }
      if (!rr_room_voice_choose(RR_ROOM_VOICE_EXECUTABLE_CODECS,
                                test_lists, test_budgets, test_count)) {
         ws_send_error(sender, "No room-voice codec supported within everyone's bandwidth");
         memset(member, 0, sizeof(*member));
         room_voice_reap();
         return false;
      }
      room_voice_reconcile(bus, "listener joined");
   }
   if (!member) {
      return false;
   }
   if (!strcmp(cmd, "join") && member->codecs[0]) {
      /* Repeated JOIN can refresh a listener's codec set or bandwidth
       * without leaving the room. Reject unsupported changes atomically. */
      char previous[sizeof(member->codecs)];
      snprintf(previous, sizeof(previous), "%s", member->codecs);
      unsigned previous_budget = member->budget_kbps;
      const char *advertised = dict_get(req, "roomvoice.codecs", "");
      if (!advertised || strlen(advertised) >= sizeof(member->codecs)) {
         return false;
      }
      snprintf(member->codecs, sizeof(member->codecs), "%s", advertised);
      member->budget_kbps = dict_get_uint(req, "roomvoice.bandwidth-kbps",
                                          member->budget_kbps);
      const char *lists[RR_ROOM_VOICE_PARTICIPANTS];
      unsigned budgets[RR_ROOM_VOICE_PARTICIPANTS];
      size_t count = 0;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         const rr_room_voice_participant_t *p = &room_voice_members[i];
         if (p->client && p->bus == member->bus) {
            lists[count] = p->codecs;
            budgets[count++] = p->budget_kbps;
         }
      }
      if (!rr_room_voice_choose(RR_ROOM_VOICE_EXECUTABLE_CODECS,
                                lists, budgets, count)) {
         snprintf(member->codecs, sizeof(member->codecs), "%s", previous);
         member->budget_kbps = previous_budget;
         ws_send_error(sender, "Updated voice bandwidth has no common executable codec");
         return false;
      }
      room_voice_reconcile(member->bus, "listener capabilities or bandwidth updated");
   }
   if (!strcmp(cmd, "talk")) {
      bool enabled = dict_get_bool(req, "roomvoice.talk", false);
      /* Muted accounts can listen but may never send room speech. */
      member->talk = enabled && !sender->user->is_muted;
   }
   room_voice_reply(sender, !strcmp(cmd, "status") ? "status" : "joined",
                    room, member->bus, member->talk);
   return true;
}
/* A room PCM packet is a single 16kHz/mono/S16LE frame <=20ms. The room
 * identity is NEVER trusted from the frame; sender and bus are bound by the
 * authenticated join. Do not echo to the sender or publish to rig media. */
static bool room_voice_media_frame(rrconn_t *sender,
                                   const struct rr_binframe *f) {
   /* The legacy r0s1/PCM wire format is retired for room voice.
    * Future room voice frames carry a negotiated compressed fourcc. */
   if (!RR_ROOM_VOICE_EXECUTABLE_CODECS[0]) return false;
   if (!sender || !f || f->hdr.subsystem != RR_BINFRAME_SUBSYS_AUDIO ||
       f->hdr.direction != RR_BINFRAME_DIR_TX ||
       f->hdr.vfo != RR_BINFRAME_VFO_NA ||
       f->hdr.rig != RR_BINFRAME_RIG_NA ||
       memcmp(f->hdr.codec, "r0s1", 4) ||
       f->hdr.stream < 128 || f->hdr.stream >= 192 ||
       f->len == 0 || f->len > 640 || (f->len & 1u)) {
      return false;
   }
   unsigned bus = f->hdr.stream - 128;
   room_voice_reap();
   if (!room_voice_buses[bus].name[0] ||
       strcmp(room_voice_buses[bus].codec, "pc16") ||
       mono_us() < room_voice_buses[bus].muted_until ||
       !room_voice_allowed(sender, room_voice_buses[bus].name) ||
       sender->user->is_muted) {
      return false;
   }
   rr_room_voice_participant_t *speaker = NULL;
   for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
      rr_room_voice_participant_t *p = &room_voice_members[i];
      if (p->client == sender && p->bus == bus && p->talk) {
         speaker = p;
         break;
      }
   }
   if (!speaker) {
      return false;
   }
   rr_room_voice_bus_t *room = &room_voice_buses[bus];
   uint64_t current = mono_us();
   if (!room->window_started || current - room->window_started >= UINT64_C(1000000)) {
      room->window_started = current;
      room->window_frames = 0;
   }
   if (!speaker->pcm_window_start ||
       current - speaker->pcm_window_start >= UINT64_C(1000000)) {
      speaker->pcm_window_start = current;
      speaker->pcm_window_frames = 0;
   }
   /* Both per-speaker and total room quotas prevent one chat participant
    * from starving everybody else. The latest 20ms frame wins if a
    * producer gets ahead of the output clock; voice stays low latency. */
   if (++speaker->pcm_window_frames > 64 ||
       ++room->window_frames > 256) {
      return false;
   }
   memset(speaker->pcm, 0, sizeof(speaker->pcm));
   for (size_t i = 0; i < f->len / 2; i++) {
      speaker->pcm[i] = (int16_t)((uint16_t)f->data[2 * i] |
                                     ((uint16_t)f->data[2 * i + 1] << 8));
   }
   speaker->pcm_ready = true;
   return true;
}
/* One 20ms PCM clock per server process, one *independent* mix per
 * eligible voice room. Each subscriber hears the sum minus their own
 * microphone; no double playback and no rig audio/PTT involvement. */
static gboolean room_voice_mix_clock(gpointer unused) {
   (void)unused;
   static unsigned reap_ticks;
   /* Enforce PART/disconnect even when nobody sends another packet. */
   if (++reap_ticks >= 50) {
      reap_ticks = 0;
      room_voice_reap();
   }
   bool any_room = false;
   for (unsigned bus = 0; bus < RR_ROOM_VOICE_MAX; bus++) {
      rr_room_voice_bus_t *room = &room_voice_buses[bus];
      if (!room->name[0]) continue;
      any_room = true;
      if (strcmp(room->codec, "pc16") ||
          mono_us() < room->muted_until) {
         for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
            rr_room_voice_participant_t *p = &room_voice_members[i];
            if (p->client && p->bus == bus) p->pcm_ready = false;
         }
         continue;
      }
      int32_t mix[RR_ROOM_VOICE_SAMPLES] = {0};
      bool mixed_speaker[RR_ROOM_VOICE_PARTICIPANTS] = {0};
      unsigned speakers = 0;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         const rr_room_voice_participant_t *p = &room_voice_members[i];
         if (p->client && p->bus == bus && p->pcm_ready && p->talk &&
             speakers < room->max_speakers &&
             room_voice_allowed(p->client, room->name)) {
            rr_room_voice_mix_accumulate(mix, p->pcm);
            mixed_speaker[i] = true;
            speakers++;
         }
      }
      if (!speakers) continue;
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         rr_room_voice_participant_t *p = &room_voice_members[i];
         if (!p->client || p->bus != bus ||
             !room_voice_allowed(p->client, room->name)) {
            continue;
         }
         /* Do not send silence to the sole speaker. */
         if (speakers == 1 && mixed_speaker[i]) continue;
         uint8_t pcm[RR_ROOM_VOICE_SAMPLES * 2];
         rr_room_voice_mix_render_gain(pcm, mix,
            mixed_speaker[i] ? p->pcm : NULL,
            room->mixer_gain_percent);
         uint8_t *packet = NULL;
         int size = rr_binframe_frame(&packet, RR_BINFRAME_SUBSYS_AUDIO,
             "r0s1", RR_BINFRAME_DIR_RX, RR_BINFRAME_VFO_NA,
             RR_BINFRAME_RIG_NA, (uint8_t)(128 + bus),
             room->next_sequence++, mono_us(), pcm, sizeof(pcm));
         if (size <= 0 || !packet) continue;
         if (p->client->native_transport &&
             rr_transport_state(p->client->native_transport) == RR_TRANSPORT_OPEN) {
            size_t queued = rr_transport_queued_bytes(p->client->native_transport);
            if ((size_t)size <= 8192 && queued <= 8192 - (size_t)size) {
               rr_transport_send_binary_message(p->client->native_transport,
                                                packet, (size_t)size);
            }
         }
#ifdef USE_MONGOOSE
         else if (p->client->conn) {
            struct mg_str binary = {(char *)packet, (size_t)size};
            ws_send_to_cptr(NULL, p->client, &binary, WEBSOCKET_OP_BINARY);
         }
#endif
         free(packet);
      }
      for (unsigned i = 0; i < RR_ROOM_VOICE_PARTICIPANTS; i++) {
         rr_room_voice_participant_t *p = &room_voice_members[i];
         if (p->client && p->bus == bus) p->pcm_ready = false;
      }
   }
   if (!any_room) {
      room_voice_mixer_source = 0;
      return G_SOURCE_REMOVE;
   }
   return G_SOURCE_CONTINUE;
}
/* The template's instantiated mixer is represented in the same shared
 * server graph as the rig chain, while runtime DSP is driven by the
 * independent 20ms room clock above. No radio/PTT edges are added. */
void rrserver_room_voice_graph_append(rr_audio_graph_t *graph) {
   if (!graph) return;
   for (unsigned i = 0; i < RR_ROOM_VOICE_MAX; i++) {
      const rr_room_voice_bus_t *bus = &room_voice_buses[i];
      if (!bus->name[0] || !rr_room_voice_eligible(bus->name,
                         ws_room_has_vfos(bus->name))) continue;
      char id[64];
      if (!rr_room_voice_node_id(id, "server", bus->name) ||
          !rr_audio_graph_add_node(graph, id, RR_AG_MIXER)) {
         continue;
      }
      rr_audio_graph_set_pcm_rates(graph, id, 16000, 16000);
      rr_audio_graph_set_input_policy(graph, id, RR_AG_INPUT_MIX);
      rr_audio_graph_set_health(graph, id,
          !strcmp(bus->codec, "pc16") ? RR_AG_HEALTHY : RR_AG_STOPPED);
      rr_audio_graph_port_register_named(graph, id, 1,
          RR_SIGNAL_PCM, FALSE, 16000, TRUE, "PARTICIPANTS");
      rr_audio_graph_port_register_named(graph, id, 2,
          RR_SIGNAL_PCM, TRUE, 16000, FALSE, "ROOM MIX");
      rr_audio_graph_port_register_named(graph, id, 3,
          RR_SIGNAL_BOOL, FALSE, 0, FALSE, "MUTE");
      rr_audio_graph_port_register_named(graph, id, 4,
          RR_SIGNAL_BOOL, TRUE, 0, FALSE, "ACTIVE");
   }
}
#define RR_VOICE_MAX_CALLS 32
struct voice_invite {
   rrconn_t *caller, *callee;
   char id[33];
   time_t expires;
   bool accepted;
   uint64_t window_started[2];
   unsigned window_frames[2];
};
static struct voice_invite voice_invites[RR_VOICE_MAX_CALLS];
static void voice_notify(rrconn_t *receiver, const char *cmd, const char *id, const char *other) {
   if (!receiver || !receiver->authenticated || !receiver->is_ws) {
      return;
   }
   dict *reply = dict_new();
   if (!reply) {
      return;
   }
   dict_add(reply, "msg.type", "voice");
   dict_add(reply, "voice.cmd", cmd);
   dict_add(reply, "voice.call-id", id);
   dict_add(reply, "voice.peer", other);
   if (!strcmp(cmd, "accepted")) {
      for (unsigned i = 0; i < RR_VOICE_MAX_CALLS; i++) {
         const struct voice_invite *v = &voice_invites[i];
         if (strcmp(v->id, id) || !v->accepted) {
            continue;
         }
         unsigned base = 192u + 2u * i;
         bool caller = receiver == v->caller;
         if (!caller && receiver != v->callee) {
            break;
         }
         dict_add_uint(reply, "voice.tx-stream", base + (caller ? 0u : 1u));
         dict_add_uint(reply, "voice.rx-stream", base + (caller ? 1u : 0u));
         dict_add(reply, "voice.transport", "proxy-media");
         break;
      }
   }
   ws_send_dict(NULL, receiver, reply, WEBSOCKET_OP_TEXT);
   dict_free(reply);
}
static bool voice_online(rrconn_t *c) {
   if (!c) {
      return false;
   }
   for (rrconn_t *cur = http_client_list; cur; cur = cur->next) {
      if (cur == c) {
         return c->authenticated && c->is_ws && c->user && c->user->enabled;
      }
   }
   return false;
}
static void voice_expire(void) {
   for (unsigned i = 0; i < RR_VOICE_MAX_CALLS; i++) {
      struct voice_invite *v = &voice_invites[i];
      if (!v->id[0]) {
         continue;
      }
      if (v->expires <= now || !voice_online(v->caller) || !voice_online(v->callee)) {
         if (voice_online(v->caller)) {
            voice_notify(v->caller, "ended", v->id, "");
         }
         if (voice_online(v->callee)) {
            voice_notify(v->callee, "ended", v->id, "");
         }
         memset(v, 0, sizeof(*v));
      }
   }
}
static bool voice_signal(rrconn_t *sender, dict *request) {
   if (!sender || !sender->authenticated || !sender->user || !sender->user->enabled) {
      return false;
   }
   voice_expire();
   const char *cmd = dict_get(request, "voice.cmd", "");
   if (!strcmp(cmd, "offer")) {
      const char *target = dict_get(request, "voice.target", "");
      if (!*target || strlen(target) > 63 || !strcasecmp(target, sender->user->name)) {
         return false;
      }
      rrconn_t *callee = NULL;
      for (rrconn_t *c = http_client_list; c; c = c->next) {
         if (c != sender && voice_online(c) && c->user && !strcasecmp(c->user->name, target)) {
            callee = c;
            break;
         }
      }
      if (!callee) {
         ws_send_error(sender, "Voice recipient is not online on this server");
         return false;
      }
      unsigned caller_pending = 0;
      for (unsigned i = 0; i < RR_VOICE_MAX_CALLS; i++) {
         struct voice_invite *v = &voice_invites[i];
         if (v->id[0] && v->caller == sender) {
            caller_pending++;
         }
         if (v->id[0] && v->caller == sender && v->callee == callee) {
            voice_notify(sender, v->accepted ? "accepted" : "ringing", v->id, target);
            return true;
         }
      }
      /* One caller cannot exhaust the global invitation pool. */
      if (caller_pending >= 2) {
         ws_send_error(sender, "Voice call offer limit reached");
         return false;
      }
      struct voice_invite *slot = NULL;
      for (unsigned i = 0; i < RR_VOICE_MAX_CALLS; i++) {
         if (!voice_invites[i].id[0]) {
            slot = &voice_invites[i];
            break;
         }
      }
      if (!slot) {
         return false;
      }
      unsigned char random[16];
      /* /dev/urandom avoids getrandom() feature-test-macro dependencies
       * while still providing unpredictable, non-reusable call IDs. */
      int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
         return false;
      }
      size_t got = 0;
      while (got < sizeof(random)) {
         ssize_t count = read(fd, random + got, sizeof(random) - got);
         if (count < 0 && errno == EINTR) {
            continue;
         }
         if (count <= 0) {
            break;
         }
         got += (size_t)count;
      }
      close(fd);
      if (got != sizeof(random)) {
         return false;
      }
      for (unsigned i = 0; i < sizeof(random); i++) {
         snprintf(slot->id + i * 2, 3, "%02x", random[i]);
      }
      slot->caller = sender;
      slot->callee = callee;
      slot->expires = now + 60;
      voice_notify(sender, "ringing", slot->id, target);
      voice_notify(callee, "offer", slot->id, sender->user->name);
      return true;
   }
   const char *id = dict_get(request, "voice.call-id", "");
   if (strlen(id) != 32) {
      return false;
   }
   for (unsigned i = 0; i < RR_VOICE_MAX_CALLS; i++) {
      struct voice_invite *v = &voice_invites[i];
      if (strcmp(v->id, id)) {
         continue;
      }
      if (sender != v->caller && sender != v->callee) {
         return false;
      }
      const char *other = sender == v->caller ? v->callee->user->name : v->caller->user->name;
      if (!strcmp(cmd, "accept") && sender == v->callee) {
         v->accepted = true;
         v->expires = now + 300;
         voice_notify(v->caller, "accepted", v->id, v->callee->user->name);
         voice_notify(v->callee, "accepted", v->id, v->caller->user->name);
         /* Intentionally no media grant until the private call channel
          * registry exists. Signaling alone never opens a microphone. */
         return true;
      }
      if (!strcmp(cmd, "decline") || !strcmp(cmd, "hangup")) {
         rrconn_t *other_client = sender == v->caller ? v->callee : v->caller;
         voice_notify(other_client, !strcmp(cmd, "decline") ? "declined" : "ended", v->id, sender->user->name);
         voice_notify(sender, "ended", v->id, other);
         memset(v, 0, sizeof(*v));
         return true;
      }
      return false;
   }
   return false;
}
/* A strictly call-scoped WS media path. Stream IDs 192..255 are
 * independent of rig media channels (1..MAX_MEDIA_CHANNELS). RTP grants
 * are not yet implemented; this is the bounded proxy-media fallback. */
static bool voice_media_frame(rrconn_t *sender, const struct rr_binframe *f) {
   if (!sender || !f || !sender->authenticated || !sender->user || f->hdr.subsystem != RR_BINFRAME_SUBSYS_AUDIO || f->hdr.direction != RR_BINFRAME_DIR_TX ||
       f->hdr.vfo != RR_BINFRAME_VFO_NA || f->hdr.rig != RR_BINFRAME_RIG_NA || memcmp(f->hdr.codec, "v0s1", 4) || f->len == 0 || f->len > 640 ||
       (f->len & 1u) || f->hdr.stream < 192) {
      return false;
   }
   unsigned index = (unsigned)(f->hdr.stream - 192) / 2u;
   if (index >= RR_VOICE_MAX_CALLS) {
      return false;
   }
   struct voice_invite *v = &voice_invites[index];
   if (!v->accepted || !v->id[0] || v->expires <= now || !voice_online(v->caller) || !voice_online(v->callee)) {
      return false;
   }
   unsigned side = (unsigned)(f->hdr.stream - 192) % 2u;
   rrconn_t *source = side ? v->callee : v->caller;
   rrconn_t *recipient = side ? v->caller : v->callee;
   if (sender != source || !recipient->is_ws) {
      return false;
   }
   uint64_t at = mono_us();
   if (!v->window_started[side] || at - v->window_started[side] >= 1000000u) {
      v->window_started[side] = at;
      v->window_frames[side] = 0;
   }
   /* Cap traffic to 64 PCM frames/s (20 ms nominal) per direction. */
   if (++v->window_frames[side] > 64) {
      return false;
   }
   uint8_t *packet = NULL;
   int n = rr_binframe_frame(&packet, RR_BINFRAME_SUBSYS_AUDIO, "v0s1", RR_BINFRAME_DIR_RX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA, f->hdr.stream, f->hdr.seq,
                             at, f->data, f->len);
   if (n < 0 || !packet) {
      return false;
   }
   bool sent = false;
   if (recipient->native_transport && rr_transport_state(recipient->native_transport) == RR_TRANSPORT_OPEN) {
      size_t queued = rr_transport_queued_bytes(recipient->native_transport);
      if ((size_t)n <= 8192u && queued <= 8192u - (size_t)n) {
         sent = rr_transport_send_binary_message(recipient->native_transport, packet, (size_t)n) == RR_TRANSPORT_OK;
      }
   }
#ifdef USE_MONGOOSE
   else if (recipient->conn) {
      struct mg_str frame = {(char *)packet, (size_t)n};
      /* The shared send helper enforces the realtime 8 KB queue bound. */
      sent = ws_send_to_cptr(NULL, recipient, &frame, WEBSOCKET_OP_BINARY);
   }
#endif
   free(packet);
   if (sent) {
      v->expires = now + 300;
   }
   return sent;
}
#endif

//
// Handle a TEXT ws message
//
bool ws_process_dict(rrconn_t *cptr, dict *d) {
   bool result = false;
   bool ping_pong = false; // ping?/pong! message?
   const char *msg_type = dict_get(d, "msg.type", NULL);
   time_t msg_ts = dict_get_ulong(d, "msg.ts", 0);

   if (!msg_type) {
      // Old protocol
      Log(LOG_CRIT, "rrproto.core", "ws_txtframe_process: msg_type unset!");
      ws_send_error(cptr, "Invalid command: <missing msg.type>");

      return false;
   }

   if (!ws_auth_refresh(cptr)) {
      ws_send_error(cptr, "Account database unavailable; try again later");

      return false;
   }

   if (cptr->authenticated && cptr->user && cptr->user->password_expires > 0 && cptr->user->password_expires <= now) {
      ws_kick_client(cptr, "Password expired; ask an administrator to reset it");

      return false;
   }

   if (cptr->authenticated && cptr->user && cptr->user->password_change_required) {
      const char *command = dict_get(d, "talk.cmd", "");
      const char *tail = dict_get(d, "talk.data", "");
      bool password_change = !strcasecmp(msg_type, "talk") && !strcasecmp(command, "user") && !strncasecmp(tail, "pass ", 5);

      if (!password_change && strcasecmp(msg_type, "auth") && strcasecmp(msg_type, "pong") && strcasecmp(msg_type, "hello")) {
         ws_send_error(cptr, "Password change required: /user pass %s <new-password>", cptr->user->name);

         return false;
      }

      if (password_change) {
         // Even staff with a temporary password may only change their own password.
         char target[128];

         if (sscanf(tail + 5, "%127s", target) != 1 || strcasecmp(target, cptr->user->name)) {
            ws_send_error(cptr, "Change your own password before using other commands");

            return false;
         }
      }
   }

   // Unauthenticated clients may only send auth commands (login/pass), pong
   // (in reply to the server's own keep-alive pings) and hello (client
   // version negotiation on connect). Everything else - including client
   // pings, which are an easy DoS/amplification vector - is denied.
   // PARITY: rustyrig-www/js/webui.js (send_ping / webui.auth.js login flow)
   if (!cptr->authenticated && strcasecmp(msg_type, "auth") != 0 && strcasecmp(msg_type, "pong") != 0 && strcasecmp(msg_type, "hello") != 0 &&
       strcasecmp(msg_type, "cap") != 0) {
      Log(LOG_AUDIT, "auth", "Denied %s from unauthenticated client %s on cptr:<%p> from %s:%d", msg_type,
          (cptr->chatname[0] != '\0' ? cptr->chatname : "(unknown)"), cptr, cptr->user_ip, cptr->user_port);

      // Don't reply to ping at all (no amplification); tell the client
      // why anything else was rejected.
      if (strcasecmp(msg_type, "ping") != 0) {
         ws_send_error(cptr, "Not authenticated");
      }
      goto cleanup;
   }

   rr_server_io_t route = {.message = d};
   event_emit_binary(RR_SERVER_ROUTE_EVENT, cptr, &route, sizeof(route));
   if (!strcmp(msg_type, "receiver-directory")) {
      Log(route.handled ? LOG_INFO : LOG_WARN, "receiver.directory",
          "Directory request received: provider=%.40s command=%.24s page=%u handled=%s result=%s",
          dict_get(d, "directory.provider", "kiwi"), dict_get(d, "directory.cmd", ""),
          (unsigned)dict_get_int(d, "directory.page", 0), route.handled ? "yes" : "no", route.result ? "yes" : "no");
   }

   if (route.handled) {
      return route.result;
   }

   if (!strcmp(msg_type, "receiver-directory")) {
      /* A failed directory cache initialization leaves no registered
       * handler. Return a terminal, provider-scoped response instead of
       * "Invalid command", which caused the client to retry in bursts. */
      dict *unavailable = dict_new();
      if (unavailable) {
         dict_add(unavailable, "msg.type", "receiver-directory");
         dict_add(unavailable, "directory.cmd", "unavailable");
         dict_add(unavailable, "directory.provider", dict_get(d, "directory.provider", "kiwi"));
         dict_add(unavailable, "directory.request", dict_get(d, "directory.request", ""));
         dict_add(unavailable, "directory.error", "Receiver directory provider unavailable on this server; check receiver.directory logs");
         ws_send_dict(NULL, cptr, unavailable, WEBSOCKET_OP_TEXT);
         dict_free(unavailable);
      }
      return true;
   }

   if (!strcmp(msg_type, "cap")) {
      const char *cmd = dict_get(d, "cap.cmd", "");
      const char *requested = dict_get(d, "cap.features", "");
      dict *answer = dict_new();

      if (!answer) {
         goto cleanup;
      }
      dict_add(answer, "msg.type", "cap");
      dict_add_int(answer, "cap.version", RR_PROTOCOL_VERSION);
      bool accepted = false;

      if (!strcmp(cmd, "ls")) {
         dict_add(answer, "cap.cmd", "ls");
         dict_add(answer, "cap.features", RR_WIRE_BASE_FEATURES " " RR_WIRE_OPTIONAL_FEATURE " " RR_WIRE_INVENTORY_DELTA_FEATURE);
      } else if (!strcmp(cmd, "req")) {
         bool valid = rr_wire_feature_request_valid(dict_get_int(d, "cap.version", 0), requested,
                                                    RR_WIRE_FEATURE_BASELINE | RR_WIRE_FEATURE_OPTIONAL_META | RR_WIRE_FEATURE_INVENTORY_DELTA);
         accepted = valid && *requested;
         dict_add(answer, "cap.cmd", accepted ? "ack" : "nak");
         dict_add(answer, "cap.features", requested);

         if (!valid || !*requested) {
            dict_add(answer, "cap.reason", "unsupported-feature");
         }
      } else {
         dict_free(answer);
         goto cleanup;
      }
      result = ws_send_dict(NULL, cptr, answer, WEBSOCKET_OP_TEXT);
      if (!strcmp(cmd, "req") && result && accepted)
         rr_wire_peer_set(cptr, rr_wire_feature_mask(requested));
      dict_free(answer);
   } else if (!strcmp(msg_type, "object") || !strcmp(msg_type, "property")) {
      extern bool rr_object_server_request(rrconn_t *, dict *);
      result = rr_object_server_request(cptr, d);
   } else if (!strcmp(msg_type, "file")) {
      event_emit_dict("file.request", cptr, d);
      result = true;
   } else if (strcasecmp(msg_type, "serial") == 0) {
      event_emit_dict("serial.request", cptr, d);
      result = true;
   } else if (strcasecmp(msg_type, "modem") == 0) {
      event_emit_dict("modem.request", cptr, d);
      result = true;
   } else if (strcasecmp(msg_type, "alert") == 0) {
      const char *alert_from = dict_get(d, "alert.from", "*** SERVER ***");
      result = true;
   } else if (strcasecmp(msg_type, "error") == 0) {
      const char *error_msg = dict_get(d, "error.msg", NULL);
      result = true;
   } else if (strcasecmp(msg_type, "auth") == 0) {
      result = ws_handle_auth_msg(cptr, d);
   } else if (strcasecmp(msg_type, "cat") == 0) {
      // RIG CONTROL/STATE RELATED
      // If this msg contains a cat.cmd it's a client command (freq/mode/ptt
      // etc) - route it to the rigctl handler. Messages without a cat.cmd
      // are state broadcasts from the server and don't need processing here.
      if (dict_get(d, "cat.cmd", NULL)) {
         result = ws_handle_rigctl_msg(cptr, d);
      }
   } else if (strcasecmp(msg_type, "hello") == 0) {
      const char *hello_hwver = dict_get(d, "hello.hwver", "generic");
      const char *hello_swver = dict_get(d, "hello.swver", NULL);
      Log(LOG_DEBUG, "ws", "Got HELLO from client at cptr:<%p>: swver=%s, hwver=%s", cptr, hello_swver, (hello_hwver ? hello_hwver : "generic"));
      free(cptr->cli_version);
      cptr->cli_version = malloc(HTTP_UA_LEN);

      if (cptr->cli_version) {
         memset(cptr->cli_version, 0, HTTP_UA_LEN);
         snprintf(cptr->cli_version, HTTP_UA_LEN, "%s@%s", (hello_swver ? hello_swver : "unknown"), (hello_hwver ? hello_hwver : "generic"));
      }
      // hello.role marks connections which are not ordinary chat users (e.g.
      // video-source webcams); they get their own flag and are excluded from
      // the user list so they don't show up alongside normal users.
      // PARITY: librrprotocol/cli.main.c ws_send_hello() (client side sender)
      const char *hello_role = dict_get(d, "hello.role", NULL);

      if (hello_role && strcasecmp(hello_role, "video-source") == 0) {
         client_set_flag(cptr, FLAG_VIDEO_SOURCE);
         Log(LOG_INFO, "ws", "Client at cptr:<%p> announced hello.role: video-source", cptr);
      }
      event_emit_dict("hello", cptr, d);
      result = (cptr->cli_version != NULL);
#ifdef HOST_POSIX
   } else if (!strcmp(msg_type, "roomvoice")) {
      result = room_voice_signal(cptr, d);
   } else if (!strcmp(msg_type, "voice")) {
      result = voice_signal(cptr, d);
#endif
   } else if (strcasecmp(msg_type, "media") == 0) {
      // AUDIO/VIDEO MEDIA RELATED. media.cmd values are handled by the
      // codec negotiation (cli/srv media handlers) and the media channel
      // (subscribe) protocol in ws.mediachan.c
      const char *media_cmd = dict_get(d, "media.cmd", NULL);

      if (!media_cmd) {
         Log(LOG_DEBUG, "ws.media", "media message without media.cmd from %s", cptr->chatname);
         goto cleanup;
      }

      // Channel subscription commands: list/subscribe/unsubscribe and the
      // media source registration/receiver feedback and codec capabilities.
      // codecneg/ws.media paths.
      if (strcasecmp(media_cmd, "capab") == 0 || strcasecmp(media_cmd, "list") == 0 || strcasecmp(media_cmd, "subscribe") == 0 ||
          strcasecmp(media_cmd, "unsubscribe") == 0 || strcasecmp(media_cmd, "source") == 0 || strcasecmp(media_cmd, "profile") == 0 ||
          strcasecmp(media_cmd, "feedback") == 0 || strcasecmp(media_cmd, "codec") == 0) {
         result = ws_handle_mediachan_msg(cptr, d);
         goto cleanup;
      }
      Log(LOG_WARN, "ws.media", "Invalid media command |%s| from %s", media_cmd, cptr->chatname);
      ws_send_error(cptr, "Invalid command: media.%s", media_cmd);
   } else if (strcasecmp(msg_type, "ping") == 0) {
      // PING request
      const char *ping = dict_get(d, "ping", NULL);
      time_t ping_ts = dict_get_time_t(d, "msg.ts", 0);

      if (ping_ts) {
         dict *pong = dict_new();
         dict_add(pong, "msg.type", "pong");
         dict_add_ulong(pong, "msg.ts", ping_ts);

         if (dict_get_type(d, "ping.ts") != VAL_END) {
            dict_add_llong(pong, "ping.ts", dict_get_llong(d, "ping.ts", 0));
         }
         ws_send_dict(NULL, cptr, pong, WEBSOCKET_OP_TEXT);
         dict_free(pong);
         result = true;
      } else {
         // XXX: for now just complain
         Log(LOG_DEBUG, "srv.http", "PING with no TS from cptr:<%p>", cptr);
      }
      goto cleanup;
   } else if (strcasecmp(msg_type, "pong") == 0) {
      if (msg_ts && cptr) {
         result = ws_handle_pong(cptr, d);
         goto cleanup;
      }

   } else if (strcasecmp(msg_type, "rehash") == 0) {
      // Reload server config & user db. Restricted to admin/owner privs.
      // PARITY: rustyrig-www/js/webui (send msg.type:rehash on /rehash)
      if (!cptr->authenticated || !cptr->user || !(has_priv(cptr->user->uid, "admin|owner"))) {
         Log(LOG_AUDIT, "auth", "Denied rehash request from %s on cptr:<%p> from %s:%d", (cptr->chatname[0] != '\0' ? cptr->chatname : "(unauthenticated)"),
             cptr, cptr->user_ip, cptr->user_port);
         dict *err = dict_new();
         dict_add(err, "msg.type", "error");
         dict_add(err, "error.msg", "You don't have permission to rehash");
         dict_add_ulong(err, "msg.ts", now);
         ws_send_dict(NULL, cptr, err, WEBSOCKET_OP_TEXT);
         dict_free(err);
         goto cleanup;
      }
      Log(LOG_INFO, "http.ws", "Rehash requested by %s", cptr->chatname);
      event_emit_dict("rehash", cptr, d);
      result = true;
   } else if (strcasecmp(msg_type, "quit") == 0) {
      const char *talk_reason = dict_get(d, "quit.reason", NULL);
      int sessions = dict_get_int(d, "quit.sessions", 0);
      result = true;
   } else if (strcasecmp(msg_type, "talk") == 0) {
      // CHAT RELATED
      result = ws_handle_chat_msg(cptr, d);
   } else {
      Log(LOG_WARN, "http.ws", "Invalid command |%s| from %s", msg_type, (cptr->chatname[0] ? cptr->chatname : "(unknown)"));
      ws_send_error(cptr, "Invalid command: %s", msg_type);
      result = false;
   }

   // Update last heard time
   if (!ping_pong) {
      cptr->last_heard = now;
   }

cleanup:

   return result;
}

//
// Handle a websocket request
//
/* Server-side v2 binary frame dispatch. Keep the complete envelope for authenticated TX audio; the media worker validates rig/room access. */
bool ws_binframe_process_mg(rrconn_t *client, const char *data, size_t len) {
   if (!client || !data || len < RR_BINFRAME_HDR_LEN) {
      return false;
   }
   struct rr_binframe frame;

   if (rr_binframe_parse((const uint8_t *)data, len, &frame) < 0 || len != RR_BINFRAME_HDR_LEN + frame.len) {
      return false;
   }

   if (frame.hdr.subsystem == RR_BINFRAME_SUBSYS_MODEM && !memcmp(frame.hdr.codec, RR_SERIAL_FRAME_CODEC, 4)) {
      if (!client->authenticated || frame.hdr.direction != RR_BINFRAME_DIR_TX || frame.hdr.vfo != RR_BINFRAME_VFO_NA || frame.hdr.rig != RR_BINFRAME_RIG_NA ||
          !frame.hdr.stream || !frame.len || frame.len > RR_SERIAL_BLOCK_MAX) {
         return false;
      }
      event_emit_binary(RR_SERIAL_FRAME_EVENT, client, data, len);

      return true;
   }

   if (frame.hdr.subsystem == RR_BINFRAME_SUBSYS_FILE) {
      /* Upload data only: no room-based fanout or synthetic peer routing may
       * inject FILE frames directly into an owner-side filesystem. */
      if (!client->authenticated || !client->native_transport || frame.hdr.direction != RR_BINFRAME_DIR_TX || frame.hdr.vfo != RR_BINFRAME_VFO_NA ||
          frame.hdr.rig != RR_BINFRAME_RIG_NA || frame.hdr.stream != RR_BINFRAME_STREAM_NONE || memcmp(frame.hdr.codec, "fl01", 4)) {
         return false;
      }
      event_emit_binary("media.frame.file.upload", client, frame.data, frame.len);
      return true;
   }

#ifdef HOST_POSIX
   if (frame.hdr.subsystem == RR_BINFRAME_SUBSYS_AUDIO &&
       !memcmp(frame.hdr.codec, "r0s1", 4)) {
      return room_voice_media_frame(client, &frame);
   }
   if (frame.hdr.subsystem == RR_BINFRAME_SUBSYS_AUDIO && frame.hdr.stream >= 192 && frame.hdr.direction == RR_BINFRAME_DIR_TX &&
       frame.hdr.rig == RR_BINFRAME_RIG_NA && frame.hdr.vfo == RR_BINFRAME_VFO_NA && !memcmp(frame.hdr.codec, "v0s1", 4)) {
      return voice_media_frame(client, &frame);
   }
#endif
   if (frame.hdr.subsystem == RR_BINFRAME_SUBSYS_AUDIO && frame.hdr.direction == RR_BINFRAME_DIR_TX) {
      if (!client->authenticated) {
         return false;
      }
      event_emit_binary("media.frame.tx.channel", client, data, len);

      return true;
   }

   return false;
}

/* Backend-independent entry point for complete WebSocket messages. */
bool ws_handle_payload(rrconn_t *cptr, const void *data, size_t len, bool binary) {
   if (!cptr || !data || !len) {
      return false;
   }
   rr_traffic_count(cptr, false, binary, len);

   if (binary) {
      return ws_binframe_process_mg(cptr, data, len);
   }

   if (len > HTTP_WS_MAX_MSG || memchr(data, '\0', len)) {
      Log(LOG_WARN, "http.ws", "Dropping oversized or NUL-containing text frame");

      return false;
   }
   char buf[HTTP_WS_MAX_MSG + 1];
   memcpy(buf, data, len);
   buf[len] = '\0';
   rr_wire_diagnostic_t diagnostic;
   dict *d = rr_wire_decode_ex(buf, &diagnostic);

   if (!d) {
      if (diagnostic.status == RR_WIRE_UNSUPPORTED) {
         /* No arbitrary fields reach dispatch. Only authenticated clients
          * receive an unsupported-operation reply. */
         if (cptr->authenticated) {
            dict *reply = dict_new();
            if (reply) {
               dict_add(reply, "msg.type", "error");
               dict_add(reply, "error.code", "unsupported-operation");
               dict_add(reply, "error.msg", "Operation is not supported by this server");
               if (diagnostic.request[0]) dict_add(reply, "request.id", diagnostic.request);
               ws_send_dict(NULL, cptr, reply, WEBSOCKET_OP_TEXT);
               dict_free(reply);
            }
         }
         return false;
      }
      ws_send_error(cptr, "Invalid RustyRig wire message");

      return false;
   }
   const char *family = dict_get(d, "msg.type", "");
   const char *auth = dict_get(d, "auth.cmd", "");
   if (!strcmp(family, "auth") && (!strcmp(auth, "login") || !strcmp(auth, "pass")) &&
       (rr_wire_peer_features(cptr) & RR_WIRE_FEATURE_BASELINE) != RR_WIRE_FEATURE_BASELINE) {
      ws_send_error(cptr, "Required protocol capabilities must be negotiated before login");
      dict_free(d);
      return false;
   }
   bool accepted = ws_process_dict(cptr, d);
   dict_free(d);

   return accepted;
}

#ifdef USE_MONGOOSE
bool ws_handle(rrconn_t *cptr, struct mg_ws_message *msg) {
   if (!msg || !msg->data.buf) {
      return false;
   }

   if (cptr && cptr->conn && (cptr->conn->is_closing || cptr->conn->is_draining)) {
      return false;
   }
   unsigned opcode = msg->flags & 0x0F;

   if (opcode != WEBSOCKET_OP_TEXT && opcode != WEBSOCKET_OP_BINARY) {
      return false;
   }

   return ws_handle_payload(cptr, msg->data.buf, msg->data.len, opcode == WEBSOCKET_OP_BINARY);
}

#endif

/*
 * Release PTT before an authenticated WebSocket client disappears. Keep this separate from the Mongoose callback so the disconnect safety path can be exercised
 * without a live socket in regression tests.
 */

#ifdef USE_MONGOOSE
///// Main HTTP callback
void ws_http_cb(struct mg_connection *c, int ev, void *ev_data) {
   if (!c) {
      return;
   }
   struct mg_http_message *hm = (struct mg_http_message *)ev_data;

   // Try to find the cptr for this mg_connection. We only create one on
   // connection-establishing events (OPEN/ACCEPT/HTTP_MSG) - creating one
   // for ANY event re-added clients after MG_EV_CLOSE freed them, leaking
   // unauthenticated entries.
   rrconn_t *cptr = http_find_client_by_c(c);

   if (ev == MG_EV_OPEN) {
      // The listening socket itself fires MG_EV_OPEN when mg_http_listen()
      // creates it. It is not a client - never register it, it never closes
      // and would otherwise linger as a permanent UNAUTHENTICATED entry.
      if (c->is_listening) {
         return;
      }

      if (!cptr) {
         cptr = http_add_client(c, false);
      }

      if (cptr && cfg_get_bool("net.http.hex-dump", false)) {
         cptr->conn->is_hexdumping = 1;
      }
   } else if (ev == MG_EV_CONNECT) {
      if (!cptr) {
         Log(LOG_CRIT, "ws.core", "ws_http_cb MG_EV_CONNECT with no client for conn:<%p>", c);

         return;
      }

      if (cptr->conn->is_tls) {
         Log(LOG_DEBUG, "http", "Initializing TLS");
         struct mg_tls_opts opts = {0};
         opts.ca = mg_str("*");
         mg_tls_init(cptr->conn, &opts);
      }
   } else if (ev == MG_EV_ACCEPT) {
      char peer_ip[64];
      mg_snprintf(peer_ip, sizeof(peer_ip), "%M", mg_print_ip, &c->rem);
      rr_server_admission_t admission = {c->fn_data ? "https" : "http", peer_ip, NULL, true};
      event_emit_binary(RR_SERVER_ADMISSION_EVENT, cptr, &admission, sizeof(admission));

      if (!admission.allowed) {
         c->is_closing = 1;

         return;
      }

      if (c->is_listening) {
         // defensive: listeners never fire ACCEPT
         return;
      }

      if (!cptr) {
         cptr = http_add_client(c, false);
      }

      if (!cptr) {
         Log(LOG_CRIT, "ws.core", "ws_http_cb failed to http_add_client(%p)", c);

         return;
      }
      char *ip = cptr->user_ip;
      int port = cptr->user_port;
      Log(LOG_CRAZY, "http", "Accepted connection on cptr:<%p> from %s:%d", cptr, ip, port);

      if (cptr && cptr->conn && cptr->conn->fn_data) {
         Log(LOG_CRAZY, "http", "Init TLS for cptr:<%p> from %s:%d", cptr, ip, port);
         mg_tls_init(cptr->conn, &tls_opts);
      }
   } else if (ev == MG_EV_HTTP_MSG) {
      if (!cptr) {
         Log(LOG_CRAZY, "http.core", "ACCEPT: mg_ev_http_msg cptr doesn't exist, creating");
         cptr = http_add_client(c, false);
      }

      if (!cptr) {
         Log(LOG_CRIT, "ws.core", "ws_http_cb failed to http_add_client(%p)", c);

         return;
      }

      // Save the user-agent the first time
      if (!cptr->user_agent) {
         if (hm) {
            struct mg_str *ua_hdr = mg_http_get_header(hm, "User-Agent");

            if (ua_hdr) {
               if (!http_client_set_user_agent(cptr, ua_hdr->buf, ua_hdr->len)) {
                  Log(LOG_CRIT, "http.core", "Unable to save HTTP User-Agent");
                  c->is_closing = 1;

                  return;
               }
               Log(LOG_DEBUG, "http.core", "New session cptr:<%p> User-Agent: %s (%zu)", cptr, cptr->user_agent, strlen(cptr->user_agent));
            }
         }
      }

      if (cptr->user_agent && is_http_banned(cptr->user_agent)) {
         Log(LOG_INFO, "http", "Rejecting banned User-Agent: %s", cptr->user_agent);
         mg_http_reply(c, 403, "Content-Type: text/plain\r\n", "Forbidden\n");

         return;
      }

      rr_server_http_t request = {.connection = c, .request = hm};
      event_emit_binary(RR_SERVER_HTTP_EVENT, cptr, &request, sizeof(request));

      if (request.handled) {
         if (request.detach_client) {
            http_detach_client(c);
         }

         return;
      }

      // Send the request to our HTTP router
      if (hm && !http_dispatch_route(hm, cptr)) {
         Log(LOG_CRAZY, "http.core", "fall through to http_static");
         http_static(hm, cptr);
      }
   } else if (ev == MG_EV_WS_OPEN) {
      if (!cptr) {
         Log(LOG_CRIT, "ws.core", "ws_http_cb MG_EV_WS_OPEN with no client for conn:<%p>", c);

         return;
      }
      char *ip = cptr->user_ip;
      int port = cptr->user_port;

      Log(LOG_CRAZY, "http.core", "WS OPEN for cptr:<%p>", cptr);
      Log(LOG_DEBUG, "http", "Conn cptr:<%p> from %s:%d upgraded to ws with cptr:<%p>", cptr, ip, port, cptr);
      cptr->is_ws = true;

      if (!cptr->native_transport) {
         cptr->native_transport = rr_transport_mongoose_adopt(c, NULL, NULL);

         if (cptr->native_transport) {
            rr_transport_mongoose_open(cptr->native_transport);
         }
      }
      dict *d = dict_new();
      dict_add(d, "msg.type", "hello");
      dict_add_ulong(d, "msg.ts", now);
      dict_add(d, "hello.swver", VERSION);
      dict_add_uint(d, "hello.protocol", RR_PROTOCOL_VERSION);
      dict_add(d, "hello.hwver", HARDWARE);
      ws_send_dict(NULL, cptr, d, WEBSOCKET_OP_TEXT);
      dict_free(d);
   } else if (ev == MG_EV_WS_MSG) {
      if (!cptr) {
         Log(LOG_CRIT, "ws.core", "ws_http_cb MG_EV_WS_MSG with no client for conn:<%p>", c);

         return;
      }
      struct mg_ws_message *msg = (struct mg_ws_message *)ev_data;
      ws_handle(cptr, msg);
   } else if (ev == MG_EV_CLOSE) {
      if (!cptr) {
         // Already removed (or never added) - nothing to clean up
         return;
      }
      const bool refresh_media = cptr->is_ws && cptr->authenticated;
      event_emit("serial.session.closed", cptr, NULL);
      char resp_buf[HTTP_WS_MAX_MSG + 1];
      const char *ip = cptr ? cptr->user_ip : "(unknown)";
      Log(LOG_DEBUG, "http", "http_cb MG_EV_CLOSE for cptr:<%p> ip:%s", cptr, ip);

      // make sure we're not accessing unsafe memory
      if (cptr && cptr->user && cptr->chatname[0] != '\0') {
         char *ip = cptr->user_ip;
         int port = cptr->user_port;

         // Does the user hold PTT? If so, release the keyed VFO before the
         // connection is removed from the client list.
         ws_release_ptt_on_disconnect(cptr);

         // sessions are decremented in http_remove_client() (srv.client.c) when
         // the client is unlinked from the list; doing it here as well caused
         // a double decrement on authenticated WS clients.
         Log(LOG_CRAZY, "http", "Departing user %s had %d sessions", cptr->chatname, cptr->user->sessions);

         // We want to deal with sessions
         if (cptr->user->sessions < 0) {
            Log(LOG_CRIT, "http", "Likely bug in %s in %s:%d- cptr->user->sessions < 1: %d", __FUNCTION__, __FILE__, __LINE__, cptr->user->sessions);
         }

         if (cptr->active) {
            // blorp out a quit to all connected users
            dict *rig_msg = dict_new();
            dict_add(rig_msg, "msg.type", "talk");
            dict_add(rig_msg, "talk.cmd", "quit");
            dict_add(rig_msg, "talk.ip", ip);
            dict_add(rig_msg, "talk.reason", "connection closed");
            dict_add(rig_msg, "talk.user", cptr->chatname);
            dict_add_int(rig_msg, "talk.sessions", cptr->user->sessions);
            dict_add_ulong(rig_msg, "msg.ts", now);
            ws_broadcast_dict(NULL, rig_msg, WEBSOCKET_OP_TEXT);
            dict_free(rig_msg);
            Log(LOG_AUDIT, "auth", "User %s on cptr:<%p> from %s:%d disconnected (%d sessions)", cptr->chatname, cptr, ip, port, cptr->user->sessions);
         }
      } else {
         if (!cptr) {
            Log(LOG_CRIT, "ws.core", "ws_http_cb(): cptr is null!?");

            return;
         }
         char *ip = cptr->user_ip;
         int port = cptr->user_port;

         // This one makes a BUNCH of noise due to webui loading
         Log(LOG_CRAZY, "auth", "Unauthenticated client on cptr:<%p> from %s:%d disconnected", cptr, ip, port);
      }

      if (cptr->native_transport) {
         rr_transport_mongoose_closed(cptr->native_transport);
         rr_transport_mongoose_release(cptr->native_transport);
         cptr->native_transport = NULL;
      }

      if (cptr->conn) {
         http_remove_client(cptr->conn);
      }

      // The departing client's TX subscription/capability no longer
      // constrains shared channel codec selection. Re-announce channel state
      // to the remaining clients after it has been removed from the list.
      if (refresh_media) {
         media_send_available_all(NULL);
      }
   }
}

#endif // USE_MONGOOSE

// Combine some common, safe string handling into one call
bool prepare_msg(char *buf, size_t len, const char *fmt, ...) {
   if (!buf || !fmt) {
      return false;
   }
   va_list ap;
   memset(buf, 0, len);
   va_start(ap, fmt);
   vsnprintf(buf, len, fmt, ap);
   va_end(ap);

   return true;
}
