//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Explicit receiver actions use the selected server; directory browsing is passive.
#include <glib.h>
#include <strings.h>
#include <librustyaxe/core.h>
#include <rrclient/connman.h>
#include <rrclient/cmd.h>
#include <rrclient/ui.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.catalog.h>
#include <rrclient/rrclient.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/rooms.h>
static struct {
   char *profile, *request, *room, *payload, *url;
   bool release;
   rrconn_t *connection;
   uint64_t started;
   bool save;
} pending;
static rr_event_token_t result_token, close_token, joined_token, removed_token, command_token, disconnect_request_token;
static unsigned serial;
static GSource *request_timer;
static GHashTable *connected_receivers;
/* Room identity is the lifecycle owner of a temporary receiver. */
static GHashTable *receiver_rooms;
static char *receiver_key(const char *profile, const char *url) {
   return g_strdup_printf("%s\n%s", profile ? profile : "", url ? url : "");
}

/* A server may host many rooms and receiver URL strings may be reused on
 * different servers. Require the exact confirmed profile and room instead
 * of inferring identity from an SDR-looking channel name. */
char *rrclient_receiver_room_url(const char *profile, const char *room) {
   if (!profile || !*profile || !room || !*room || !receiver_rooms || !connected_receivers) {
      return NULL;
   }
   rrconn_t *connection = rrclient_connection_find(profile);
   if (!connection || !connection->authenticated || rrclient_connection_state(profile) != 1) {
      return NULL;
   }
   const char *binding = g_hash_table_lookup(receiver_rooms, room);
   if (!binding || !g_hash_table_contains(connected_receivers, binding)) {
      return NULL;
   }
   const char *sep = strchr(binding, '\n');
   if (!sep || (size_t)(sep - binding) != strlen(profile) || strncmp(binding, profile, (size_t)(sep - binding)) || !sep[1]) {
      return NULL;
   }
   return g_strdup(sep + 1);
}

bool rrclient_receiver_is_connected(const char *url) {
   rrconn_t *connection = rrclient_active_connection();
   const char *profile = connection ? rrclient_connection_name(connection) : NULL;

   if (!connected_receivers || !connection || !connection->authenticated || !profile || rrclient_connection_state(profile) != 1 || !url) {
      return false;
   }
   char *key = receiver_key(profile, url);
   bool found = g_hash_table_contains(connected_receivers, key);
   g_free(key);

   return found;
}

bool rrclient_receiver_is_connected_any(const char *url) {
   if (!connected_receivers || !url) {
      return false;
   }

   for (unsigned i = 0;; i++) {
      const char *profile = rrclient_connection_iter(i);

      if (!profile) {
         break;
      }
      rrconn_t *connection = rrclient_connection_find(profile);

      if (!connection || !connection->authenticated || rrclient_connection_state(profile) != 1) {
         continue;
      }
      char *key = receiver_key(profile, url);
      bool found = g_hash_table_contains(connected_receivers, key);
      g_free(key);

      if (found) {
         return true;
      }
   }

   return false;
}

/* One request ID follows each attachment across preflight, server result
 * and JOIN. Avoid printing receiver URLs: user-supplied URLs may contain tokens. */
static void receiver_trace(const char *stage, const char *result) {
   if (!pending.request) {
      return;
   }
   gint64 elapsed = pending.started ? MAX((gint64)0, (gint64)(mono_us() - pending.started) / 1000) : 0;
   Log(LOG_INFO, "receiver.connect.trace", "id=%s stage=%s elapsed_ms=%" G_GINT64_FORMAT " profile=%s room=%s operation=%s result=%s", pending.request, stage,
       elapsed, pending.profile ? pending.profile : "(none)", pending.room ? pending.room : "(none)",
       pending.release ? "disconnect"
       : pending.save  ? "save"
                       : "connect",
       result ? result : "ok");
}
static void clear_pending(void) {
   if (request_timer) {
      g_source_destroy(request_timer);
      g_source_unref(request_timer);
      request_timer = NULL;
   }
   g_free(pending.profile);
   g_free(pending.request);
   g_free(pending.room);
   g_free(pending.payload);
   g_free(pending.url);
   memset(&pending, 0, sizeof(pending));
}

static void report(const char *message, rrconn_t *connection) {
   ui_print(NULL, "%s", message);
   event_emit("client.receiver-directory.connection", connection, message);
}

static void report_failure(const char *message, rrconn_t *connection) {
   Log(LOG_WARN, "receiver.connect", "%s", message);
   report(message, connection);
   event_emit("client.receiver-directory.failed", connection, message);
}
static void pending_failure(const char *reason) {
   receiver_trace("failed", reason);
   rrconn_t *connection = pending.connection;
   char *detail =
      g_strdup_printf("SDR %s on %s: %s", pending.url ? pending.url : "(unknown receiver)", pending.profile ? pending.profile : "(unknown server)", reason);
   clear_pending();
   report_failure(detail, connection);
   g_free(detail);
}

/* The request can disappear without a reply if the server's outbound transport rejects its result. The old timeout only ran upon receipt of a later
 * admin.result, so a lost reply could wait forever. */
static gboolean receiver_request_timeout(gpointer unused) {
   (void)unused;
   if (pending.request) {
      pending_failure(pending.release ? "Disconnect acknowledgement timed out."
                      : pending.room  ? "Room JOIN confirmation timed out."
                                      : "Server attachment reply timed out.");
   }
   return G_SOURCE_REMOVE;
}
static void start_request_timer(void) {
   if (request_timer) {
      g_source_destroy(request_timer);
      g_source_unref(request_timer);
   }
   request_timer = g_timeout_source_new_seconds(15);
   g_source_set_callback(request_timer, receiver_request_timeout, NULL, NULL);
   g_source_attach(request_timer, rrclient_core_context());
}

static bool send_receiver_request(rrconn_t *connection) {
   if (!pending.payload || !connection || pending.connection != connection) {
      return false;
   }
   dict *message = dict_new();

   if (!message) {
      return false;
   }
   dict_add(message, "msg.type", "bridge");
   dict_add(message, "bridge.cmd", pending.release ? "disconnect" : pending.save ? "add" : "connect");
   dict_add(message, "bridge.data", pending.payload);
   bool sent = ws_send_dict(NULL, connection, message, WEBSOCKET_OP_TEXT);
   dict_free(message);

   if (!sent) {
      pending_failure("Unable to send request to the selected server.");
      return false;
   }
   receiver_trace("server-request-sent", sent ? "ok" : "send-failed");
   report(sent ? "SDR stage 2/3: request sent; awaiting server authorization and receiver backend response…"
               : "SDR request transport failed: unable to send the command to the selected server.",
          connection);

   return sent;
}

static bool join_receiver(rrconn_t *connection, const char *room);
static void receiver_room_joined(const char *event, const char *room, rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;

   /* Membership alone is not proof of an accepted attachment. Only a
    * matching result can assign the room; JOIN then completes the request. */
   if (!pending.request || !pending.room || !room || connection != pending.connection || strcasecmp(pending.room, room)) {
      return;
   }
   if (!connected_receivers) {
      connected_receivers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   if (!receiver_rooms) {
      receiver_rooms = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   char *key = receiver_key(pending.profile, pending.url);
   g_hash_table_add(connected_receivers, g_strdup(key));
   g_hash_table_replace(receiver_rooms, g_strdup(room), key);
   receiver_directory_record_connection(pending.url);
   receiver_trace("room-joined", "complete");
   clear_pending();
   report("SDR room joined; receiver attachment confirmed.", connection);
}

static bool receiver_connect_tuned(const char *url, bool save, const char *room, bool autogenerated, uint64_t hz, const char *mode) {
   const receiver_directory_entry_t *receiver = receiver_directory_find_url(url);
   rrconn_t *connection = rrclient_active_connection();
   const char *profile = connection ? rrclient_connection_name(connection) : NULL;

   if (!connection || !connection->is_ws || !connection->authenticated) {
      report_failure("SDR connection cannot start: select an authenticated RustyRig server (WebSocket connection required).", connection);

      return false;
   }

   if (!save && !autogenerated && (!room || !*room || !ws_room_name_valid(room))) {
      report_failure("SDR connection not sent: no valid listening room specified. Choose Create new room or select an existing room.", connection);

      return false;
   }

   if (!save && autogenerated && room && *room) {
      report_failure("SDR connection not sent: autogenerated room names are assigned by the server.", connection);

      return false;
   }

   if (receiver && !receiver_directory_entry_can_retry(receiver)) {
      report_failure("SDR preflight rejected: unsupported receiver, API opt-out, flagged listing, or explicit local restriction.", connection);

      return false;
   }

   if (pending.request && mono_us() - pending.started < 15000000) {
      report_failure("SDR request blocked: a previous room JOIN or receiver attachment is still pending.", connection);

      return false;
   }
   clear_pending();
   char id[48];
   snprintf(id, sizeof(id), "receiver-%u", ++serial);
   dict *fields = dict_new();
   dict_add(fields, "url", receiver ? receiver->url : url);
   dict_add(fields, "driver", receiver ? receiver->driver : "kiwi");
   if (receiver && receiver->profile && *receiver->profile && strlen(receiver->profile) < 160 &&
       strspn(receiver->profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") == strlen(receiver->profile)) {
      dict_add(fields, "profile", receiver->profile);
   }
   dict_add(fields, "request", id);
   if (hz && mode) {
      dict_add_ulong(fields, "initial.frequency", hz);
      dict_add(fields, "initial.mode", mode);
   }

   /* Directory information is descriptive, not an authorization source. The server records actual initiator and request time itself. */
   if (receiver) {
      const char *names[] = {"name", "location", "country", "contact", "antenna", "hardware", "grid"};
      const char *values[] = {receiver->name, receiver->location, receiver->country, receiver->contact, receiver->antenna, receiver->hardware, receiver->grid};

      for (unsigned i = 0; i < G_N_ELEMENTS(names); i++) {
         if (values[i] && *values[i]) {
            char key[48];
            snprintf(key, sizeof(key), "directory.%s", names[i]);
            dict_add(fields, key, values[i]);
         }
      }

      /* A directory entry's public description is a useful initial SDR topic, but never an authorization statement. */
      if (receiver->description && *receiver->description) {
         dict_add(fields, "directory.description", receiver->description);
      } else if (receiver->name && *receiver->name) {
         dict_add(fields, "directory.description", receiver->name);
      }
      char number[48];
      snprintf(number, sizeof(number), "%d", receiver->users);
      dict_add(fields, "directory.users", number);
      snprintf(number, sizeof(number), "%d", receiver->users_max);
      dict_add(fields, "directory.users_max", number);
      snprintf(number, sizeof(number), "%llu", (unsigned long long)receiver->low_hz);
      dict_add(fields, "directory.low_hz", number);
      snprintf(number, sizeof(number), "%llu", (unsigned long long)receiver->high_hz);
      dict_add(fields, "directory.high_hz", number);
      snprintf(number, sizeof(number), "%lld", receiver->last_seen);
      dict_add(fields, "directory.last_seen", number);
   }

   if (!save) {
      if (autogenerated) {
         dict_add_bool(fields, "room.autogenerated", true);
      } else if (room && *room) {
         dict_add(fields, "room", room);
      }
   }
   pending.profile = g_strdup(profile);
   pending.url = g_strdup(receiver ? receiver->url : url);
   pending.request = g_strdup(id);
   pending.connection = connection;
   pending.started = mono_us();
   pending.save = save;
   receiver_trace("request-created", autogenerated ? "auto-room" : "selected-room");
   start_request_timer();
   pending.payload = dict2json(fields);
   dict_free(fields);

   if (!pending.payload) {
      clear_pending();

      return false;
   }

   /* Generated SDR rooms are created and bound by the server on success. Never JOIN them speculatively: failures must leave no phantom room. Existing rooms
    * require membership, which the server checks as well. */
   if (!save && !autogenerated && room && *room && !rrclient_room_is_joined(room)) {
      report_failure("SDR attachment not sent: join the selected existing room first, or choose Create new room.", connection);
      clear_pending();

      return false;
   }

   if (!save) {
      char *description = receiver_directory_display(pending.url);
      /* last_connected records history, not whether this attempt is a retry. */
      char *notice = g_strdup_printf("Connecting to %s via %s", description, profile ? profile : "rrserver");
      report(notice, connection);
      g_free(notice);
      g_free(description);
   }
   return send_receiver_request(connection);
}

bool rrclient_receiver_connect_room_ex(const char *url, bool save, const char *room, bool autogenerated) {
   return receiver_connect_tuned(url, save, room, autogenerated, 0, NULL);
}

char *rrclient_receiver_connect_favorite(uint64_t hz, const char *mode) {
   const receiver_directory_entry_t *chosen = NULL;
   unsigned count = 0;
   for (size_t i = 0; i < receiver_directory_count(); i++) {
      const receiver_directory_entry_t *r = receiver_directory_receiver(i);
      if (!r || !r->favorite || !receiver_directory_entry_accessible(r) || (r->low_hz && hz < r->low_hz) || (r->high_hz && hz > r->high_hz) ||
          (r->users_max > 0 && r->users >= r->users_max) || rrclient_receiver_is_connected_any(r->url)) {
         continue;
      }
      if (g_random_int_range(0, ++count) == 0) {
         chosen = r;
      }
   }
   if (!chosen) {
      return NULL;
   }
   char *url = g_strdup(chosen->url);
   if (!receiver_connect_tuned(url, false, NULL, true, hz, mode)) {
      g_free(url);
      return NULL;
   }
   return url;
}

bool rrclient_receiver_disconnect_target(const char *target) {
   if (!target || !*target) {
      return false;
   }
   if (target[0] != '#') {
      return rrclient_receiver_disconnect(target);
   }
   const char *key = receiver_rooms ? g_hash_table_lookup(receiver_rooms, target) : NULL;
   const char *profile = rrclient_selected_server();
   const char *sep = key ? strchr(key, '\n') : NULL;
   if (!profile || !sep || strlen(profile) != (size_t)(sep - key) || strncmp(key, profile, sep - key)) {
      return false;
   }
   return rrclient_receiver_disconnect(sep + 1);
}

bool rrclient_receiver_disconnect(const char *url) {
   rrconn_t *connection = rrclient_active_connection();
   const char *profile = connection ? rrclient_connection_name(connection) : NULL;

   if (!connection || !connection->authenticated || !url || !rrclient_receiver_is_connected(url)) {
      return false;
   }

   if (pending.request && mono_us() - pending.started < 15000000) {
      return false;
   }
   clear_pending();
   char id[48];
   snprintf(id, sizeof(id), "receiver-%u", ++serial);
   dict *fields = dict_new();

   if (!fields) {
      return false;
   }
   dict_add(fields, "url", url);
   dict_add(fields, "driver", "kiwi");
   dict_add(fields, "request", id);
   pending.profile = g_strdup(profile);
   pending.request = g_strdup(id);
   pending.url = g_strdup(url);
   pending.connection = connection;
   pending.started = mono_us();
   pending.release = true;
   receiver_trace("release-created", "ok");
   start_request_timer();
   pending.payload = dict2json(fields);
   dict_free(fields);

   return send_receiver_request(connection);
}

bool rrclient_receiver_connect_room(const char *url, bool save, const char *room) {
   return rrclient_receiver_connect_room_ex(url, save, room, false);
}

bool rrclient_receiver_connect(const char *url, bool save) {
   return rrclient_receiver_connect_room_ex(url, save, NULL, false);
}

/* Send the generated-room JOIN to the exact server that accepted the receiver request. UI selection/context can change during the reply. */
static bool join_receiver(rrconn_t *connection, const char *room) {
   if (!connection || !connection->is_ws || !connection->authenticated || !room || !*room) {
      return false;
   }
   dict *message = dict_new();

   if (!message) {
      return false;
   }
   dict_add(message, "msg.type", "talk");
   dict_add(message, "talk.cmd", "join");
   dict_add(message, "talk.target", room);
   bool sent = ws_send_dict(NULL, connection, message, WEBSOCKET_OP_TEXT);
   dict_free(message);

   return sent;
}

static void receiver_result(const char *event, const char *text, rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;

   if (!pending.request || pending.connection != connection || rrclient_connection_find(pending.profile) != connection) {
      if (pending.request) {
         Log(LOG_WARN, "receiver.connect", "Ignoring SDR admin reply: connection/profile mismatch (request=%s profile=%s)", pending.request,
             pending.profile ? pending.profile : "(none)");
      }

      return;
   }
   dict *message = text ? json2dict(text) : NULL;

   if (!message || strcmp(dict_get(message, "bridge.cmd", ""), "result")) {
      dict_free(message);

      return;
   }
   dict *result = json2dict(dict_get(message, "bridge.data", ""));

   if (result && !strcmp(dict_get(result, "request", ""), pending.request)) {
      receiver_trace("server-result", *dict_get(result, "error", "") ? "rejected" : "accepted");
      Log(LOG_INFO, "receiver.connect", "Received SDR result: request=%s room=%s error=%s", pending.request, dict_get(result, "room", ""),
          dict_get(result, "error", ""));
      const char *error = dict_get(result, "error", ""), *room = dict_get(result, "room", "");

      if (*error) {
         /* The server may have already retired a failed temporary receiver. Its stale Directory entry is not an active connection. */
         if (pending.release && strstr(error, "No temporary SDR connection owned by this operator")) {
            char *key = receiver_key(pending.profile, pending.url);

            if (connected_receivers) {
               g_hash_table_remove(connected_receivers, key);
            }

            if (receiver_rooms) {
               GHashTableIter iter;
               gpointer room_key, mapped_key;
               g_hash_table_iter_init(&iter, receiver_rooms);
               while (g_hash_table_iter_next(&iter, &room_key, &mapped_key)) {
                  if (!strcmp(mapped_key, key)) {
                     g_hash_table_iter_remove(&iter);
                  }
               }
            }
            g_free(key);
            report("SDR receiver was already removed by the server; cleared stale connection state.", connection);
         } else {
            char detail[640];
            snprintf(detail, sizeof(detail), "SDR server rejected %s for %s: %s",
                     pending.release ? "disconnect"
                     : pending.save  ? "configuration save"
                                     : "receiver attachment",
                     pending.url ? pending.url : "(unknown receiver)", error);
            report_failure(detail, connection);
         }
      } else if (pending.release && dict_get_bool(result, "disconnected", false)) {
         char *key = receiver_key(pending.profile, pending.url);

         /* The server also broadcasts room-removed, but its notification can arrive before/after this response. Close locally on ACK as a fallback; duplicate
          * removal is already safe in the room handler. */
         GPtrArray *closing = g_ptr_array_new_with_free_func(g_free);

         if (receiver_rooms) {
            GHashTableIter rooms;
            gpointer room_name, mapped_key;
            g_hash_table_iter_init(&rooms, receiver_rooms);
            while (g_hash_table_iter_next(&rooms, &room_name, &mapped_key)) {
               if (!strcmp(mapped_key, key) && g_str_has_prefix((const char *)room_name, "#sdr-")) {
                  g_ptr_array_add(closing, g_strdup(room_name));
               }
            }
         }

         for (guint i = 0; i < closing->len; i++) {
            const char *closing_room = g_ptr_array_index(closing, i);
            dict *removed = dict_new();

            if (removed) {
               dict_add(removed, "talk.room", closing_room);
               dict_add(removed, "talk.user", "server");
               char *payload = dict2json(removed);

               if (payload) {
                  event_emit("room.deleted", connection, payload);
                  free(payload);
               }
               dict_free(removed);
            }
         }

         g_ptr_array_free(closing, TRUE);

         if (connected_receivers) {
            g_hash_table_remove(connected_receivers, key);
         }

         if (receiver_rooms) {
            GHashTableIter iter;
            gpointer room_key, mapped_key;
            g_hash_table_iter_init(&iter, receiver_rooms);
            while (g_hash_table_iter_next(&iter, &room_key, &mapped_key)) {
               if (!strcmp(mapped_key, key)) {
                  g_hash_table_iter_remove(&iter);
               }
            }
         }
         g_free(key);
         report("SDR disconnected: the server acknowledged receiver release.", connection);
      } else if (pending.save) {
         report("SDR configuration saved on server; receiver is not connected yet.", connection);
      } else if (ws_room_name_valid(room) && connection->authenticated) {
         g_free(pending.room);
         pending.room = g_strdup(room);
         if (rrclient_room_is_joined(room)) {
            receiver_room_joined(NULL, room, connection, NULL);
         } else {
            report("SDR attachment accepted; waiting for room JOIN confirmation…", connection);
            receiver_trace("room-join-sent", "awaiting-confirmation");
            start_request_timer();
            if (!join_receiver(connection, room)) {
               pending_failure("Unable to send JOIN for the assigned receiver room.");
            }
         }
         dict_free(result);
         dict_free(message);
         return;
      } else {
         receiver_trace("server-result", "invalid-room");
         report_failure("SDR server returned an invalid attachment result.", connection);
      }
      clear_pending();
   }
   dict_free(result);
   dict_free(message);
}

static void receiver_room_removed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;
   dict *message = data ? json2dict(data) : NULL;
   const char *room = message ? dict_get(message, "talk.room", NULL) : NULL;

   if (room && pending.room && pending.connection == connection && !strcasecmp(room, pending.room)) {
      pending_failure(dict_get(message, "talk.reason", "Assigned SDR room was removed before joining."));
   }
   if (room && receiver_rooms) {
      gpointer real_key = NULL, value = NULL;

      if (g_hash_table_lookup_extended(receiver_rooms, room, &real_key, &value)) {
         if (connected_receivers) {
            g_hash_table_remove(connected_receivers, value);
         }
         g_hash_table_remove(receiver_rooms, room);
         const char *reason = dict_get(message, "talk.reason", "");
         if (*reason && (strstr(reason, "failed") || strstr(reason, "could not connect"))) {
            report_failure(reason, connection);
         } else {
            report("SDR receiver removed; its room and connection have been released.", connection);
         }
      }
   }

   if (message) {
      dict_free(message);
   }
}

static void receiver_closed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)unused;

   if (pending.connection == connection) {
      pending_failure("Server disconnected during receiver request.");
   }

   /* A generated SDR room only exists while its bridge is alive. On loss of the last authenticated server, close these tabs locally;
    * reconnecting with JOIN alone would not recreate the receiver. */
   bool server_available = false;

   for (unsigned i = 0;; i++) {
      const char *name = rrclient_connection_iter(i);

      if (!name) {
         break;
      }
      rrconn_t *peer = rrclient_connection_find(name);

      if (peer && peer != connection && peer->is_ws && peer->authenticated && peer->connected && peer->active) {
         server_available = true;
         break;
      }
   }

   if (!server_available && receiver_rooms && g_hash_table_size(receiver_rooms)) {
      GPtrArray *closing = g_ptr_array_new_with_free_func(g_free);
      GHashTableIter iter;
      gpointer key, value;
      g_hash_table_iter_init(&iter, receiver_rooms);
      while (g_hash_table_iter_next(&iter, &key, &value)) {
         const char *room = key;

         if (strlen(room) == 13 && !strncasecmp(room, "#sdr-", 5)) {
            g_ptr_array_add(closing, g_strdup(room));
         }
      }

      for (guint i = 0; i < closing->len; i++) {
         const char *room = g_ptr_array_index(closing, i);
         dict *notice = dict_new();

         if (!notice) {
            continue;
         }
         dict_add(notice, "talk.room", room);
         dict_add(notice, "talk.user", "server");
         char *payload = dict2json(notice);

         if (payload) {
            event_emit("room.deleted", connection, payload);
            free(payload);
         }
         dict_free(notice);
      }

      g_ptr_array_free(closing, TRUE);
   }

   if (connected_receivers) {
      g_hash_table_remove_all(connected_receivers);
   }

   if (receiver_rooms) {
      g_hash_table_remove_all(receiver_rooms);
   }
   event_emit("client.receiver-directory.connection", connection, "Server disconnected.");
}

/* Receiver commands always execute on core: GTK sends owned strings only. */
typedef struct {
   char url[1024], room[256];
   char save, autogenerated;
} ReceiverConnectRequest;
static void receiver_connect_request_event(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message->payload || message->length != sizeof(ReceiverConnectRequest)) {
      return;
   }
   ReceiverConnectRequest req;
   memcpy(&req, message->payload, sizeof(req));

   if (!memchr(req.url, 0, sizeof(req.url)) || !req.url[0] || !memchr(req.room, 0, sizeof(req.room)) || (req.save != 0 && req.save != 1) ||
       (req.autogenerated != 0 && req.autogenerated != 1)) {
      return;
   }
   rrclient_receiver_connect_room_ex(req.url, req.save != 0, req.room[0] ? req.room : NULL, req.autogenerated != 0);
}

/* GTK map and directory use the core-owned remote receiver lifecycle. */
static void receiver_disconnect_request_event(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != 1024) {
      return;
   }
   const char *url = message->payload;
   if (!memchr(url, 0, message->length) || !url[0]) {
      return;
   }
   if (!rrclient_receiver_disconnect(url)) {
      event_emit("client.receiver-directory.failed", NULL, "Could not disconnect SDR on the active receiver server.");
   }
}

/* Catalog snapshot is assembled on core's event domain. The GUI never traverses the mutable receiver array while the core is updating it. */
static rr_event_token_t snapshot_token, refresh_token, mutation_token;
typedef struct {
   char action; /* I import, F favorite, S mark */
   char value[1024], state[128];
   char favorite;
} ReceiverDirectoryMutation;

static void receiver_directory_mutation(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message->payload || message->length != sizeof(ReceiverDirectoryMutation)) {
      return;
   }
   ReceiverDirectoryMutation request;
   memcpy(&request, message->payload, sizeof(request));

   if (!memchr(request.value, 0, sizeof(request.value)) || !memchr(request.state, 0, sizeof(request.state))) {
      return;
   }

   switch (request.action) {
      case 'I': {
         if (request.value[0]) {
            receiver_directory_import(request.value);
         }
         break;
      }
      case 'F': {
         if (request.favorite == 0 || request.favorite == 1) {
            if (!receiver_directory_set_favorite(request.value, request.favorite != 0)) {
               event_emit("client.receiver-directory.failed", NULL, "Unable to save SDR favorite to the local database.");
            }
         }
         break;
      }
      case 'E':
      case 'J': {
         bool ok = request.action == 'E' ? receiver_directory_settings_export(request.value, (unsigned char)request.favorite)
                                         : receiver_directory_settings_import(request.value, (unsigned char)request.favorite);
         event_emit("client.receiver-directory.favorites-transfer", NULL,
                    ok ? (request.action == 'E' ? "Portable settings exported to JSON."
                                                : "Portable settings imported from JSON. Restart if device or theme preferences changed.")
                       : "Portable settings transfer failed. Check file permissions, JSON schema and values.");
         break;
      }
      case 'S': {
         if (!receiver_directory_set_state(request.value, request.state, !strcmp(request.state, "unknown") ? "" : "User report; receiver was not probed")) {
            event_emit("client.receiver-directory.failed", NULL, "Unable to save SDR mark to the local database.");
         }
         break;
      }
   }
}

static void receiver_snapshot_request(const rr_event_message_t *, void *);
static void receiver_refresh_request(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message->payload || message->length != 1) {
      return;
   }
   char force = *(const char *)message->payload;

   if (force != 0 && force != 1) {
      return;
   }

   /* An explicit update asks the connected server first. A non-forced
    * open checks standalone feeds only when their persisted deadline is due.
    * This is asynchronous, preserves the cached rows and never probes SDRs. */
   if (force) {
      Log(LOG_INFO, "receiver.directory", "Directory update requested by UI");
      if (!rrclient_receiver_catalog_request(true)) {
         Log(LOG_INFO, "receiver.directory", "No authenticated catalog server; refreshing standalone sources");
         receiver_directory_refresh_force(true);
      }
   } else if (!rrclient_receiver_catalog_connection()) {
      if (receiver_directory_refresh_due()) {
         Log(LOG_INFO, "receiver.directory", "Offline directory opened: checking due standalone providers");
         receiver_directory_refresh_force(false);
      } else {
         Log(LOG_INFO, "receiver.directory", "Offline directory opened: all enabled sources cached, deferred or currently fetching");
      }
   }
   receiver_snapshot_request(NULL, NULL);
}

static rr_event_token_t snapshot_token;
static void receiver_snapshot_request(const rr_event_message_t *message, void *unused) {
   (void)message;
   (void)unused;
   size_t catalog_count = receiver_directory_count();
   /* The catalog is advisory. Active session attachments are authoritative
    * and may disappear from a newly downloaded/switching directory snapshot. */
   GPtrArray *extra = g_ptr_array_new_with_free_func(g_free);
   GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   if (connected_receivers) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, connected_receivers);
      while (g_hash_table_iter_next(&it, &key, NULL)) {
         const char *identity = key;
         const char *sep = strchr(identity, '\n');
         if (!sep || !sep[1]) continue;
         char *profile = g_strndup(identity, (gsize)(sep - identity));
         rrconn_t *conn = rrclient_connection_find(profile);
         bool online = conn && conn->authenticated && rrclient_connection_state(profile) == 1;
         g_free(profile);
         if (!online || receiver_directory_find_url(sep + 1) ||
             g_hash_table_contains(seen, sep + 1)) continue;
         if (strlen(sep + 1) >= sizeof(((rr_receiver_directory_snapshot_row_t *)0)->url)) {
            Log(LOG_WARN, "receiver.directory", "Connected receiver URL too long to represent in directory snapshot");
            continue;
         }
         g_hash_table_add(seen, g_strdup(sep + 1));
         g_ptr_array_add(extra, g_strdup(sep + 1));
      }
   }
   g_hash_table_destroy(seen);
   size_t count = catalog_count + extra->len;
   if (count > 10000 || count > (SIZE_MAX - sizeof(rr_receiver_directory_snapshot_header_t)) / sizeof(rr_receiver_directory_snapshot_row_t)) {
      g_ptr_array_unref(extra);
      return;
   }
   size_t length = sizeof(rr_receiver_directory_snapshot_header_t) + count * sizeof(rr_receiver_directory_snapshot_row_t);
   guint8 *buffer = g_malloc0(length);
   rr_receiver_directory_snapshot_header_t *header = (void *)buffer;
   header->count = (uint32_t)count;
   g_strlcpy(header->status, receiver_directory_status(), sizeof(header->status));
   char *info = receiver_directory_info();
   g_strlcpy(header->info, info ? info : "", sizeof(header->info));
   g_free(info);
   header->busy = receiver_directory_busy() ? 1 : 0;
   g_strlcpy(header->error, receiver_directory_last_error() ? receiver_directory_last_error() : "", sizeof(header->error));
   g_strlcpy(header->source, receiver_directory_source_url() ? receiver_directory_source_url() : "", sizeof(header->source));
   rr_receiver_directory_snapshot_row_t *rows = (void *)(buffer + sizeof(*header));
#define COPY_FIELD(name) g_strlcpy(dst->name, src->name ? src->name : "", sizeof(dst->name))

   for (size_t i = 0; i < catalog_count; i++) {
      const receiver_directory_entry_t *src = receiver_directory_receiver(i);

      if (!src) {
         continue;
      }
      rr_receiver_directory_snapshot_row_t *dst = rows + i;
      COPY_FIELD(driver);
      COPY_FIELD(catalog);
      COPY_FIELD(url);
      COPY_FIELD(name);
      COPY_FIELD(description);
      COPY_FIELD(location);
      COPY_FIELD(country);
      COPY_FIELD(contact);
      COPY_FIELD(antenna);
      COPY_FIELD(hardware);
      COPY_FIELD(grid);
      COPY_FIELD(profile);
      COPY_FIELD(profile_summary);
      dst->profile_count = src->profile_count;
      COPY_FIELD(properties);
      COPY_FIELD(local_state);
      COPY_FIELD(local_reason);
      dst->users = src->users;
      dst->users_max = src->users_max;
      dst->ext_api = src->ext_api;
      dst->offline = src->offline;
      dst->flagged = src->flagged;
      dst->deleted = src->deleted;
      dst->favorite = src->favorite;
      dst->missing_upstream = src->missing_upstream;
      dst->manual = src->manual;
      dst->last_seen = src->last_seen;
      dst->learned_at = src->learned_at;
      dst->state_updated = src->state_updated;
      dst->last_connected = src->last_connected;
      dst->low_hz = src->low_hz;
      dst->high_hz = src->high_hz;
   }

#undef COPY_FIELD
   for (guint i = 0; i < extra->len; i++) {
      const char *url = g_ptr_array_index(extra, i);
      rr_receiver_directory_snapshot_row_t *dst = &rows[catalog_count + i];
      g_strlcpy(dst->url, url, sizeof(dst->url));
      g_strlcpy(dst->name, "Active SDR (catalog entry missing)", sizeof(dst->name));
      g_strlcpy(dst->location, "Live receiver (not in current catalog)", sizeof(dst->location));
      g_strlcpy(dst->country, "Unknown", sizeof(dst->country));
      g_strlcpy(dst->driver, g_str_has_prefix(url, "openwebrx") ? "openwebrx" :
                       g_str_has_prefix(url, "spyserver") ? "spyserver" : "kiwi", sizeof(dst->driver));
      dst->manual = true;
   }
   if (extra->len)
      Log(LOG_INFO, "receiver.directory", "Preserving %u live receiver(s) missing from current catalog snapshot", extra->len);
   g_ptr_array_unref(extra);
   rr_event_message_t event = {.name = "client.ui.receiver.snapshot", .payload = buffer, .length = length};
   event_emit_message(&event);
   g_free(buffer);
}

/* An always-on, core-context maintenance tick refreshes the local mirror when its persisted deadline expires and checks the shared rrserver catalog
 * independently of whether the GTK Directory tab is open. */
static guint directory_maintenance_id;
static time_t catalog_next_check;
static gboolean receiver_directory_maintenance(gpointer unused) {
   (void)unused;
   time_t current = time(NULL);
   /* Prefer the cluster's verified catalog. While an authenticated server
    * is available, don't make an independent public-directory HTTP fetch. */
   bool server_available = false;
   for (unsigned i = 0;; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      rrconn_t *connection = rrclient_connection_find(profile);
      if (connection && connection->is_ws && connection->authenticated && rrclient_connection_state(profile) == 1) {
         server_available = true;
         break;
      }
   }
   if (current >= catalog_next_check) {
      if (server_available && rrclient_receiver_catalog_request(false)) {
         catalog_next_check = current + 6 * 3600;
      } else {
         catalog_next_check = current + 3600;
      }
   }
   /* Standalone clients retain a persistent local list. Fetch public
    * directories only on the existing per-provider daily schedule. */
   if (!server_available && receiver_directory_refresh_due()) {
      Log(LOG_INFO, "receiver.directory", "Daily standalone SDR directory check is due");
      receiver_directory_refresh();
   }
   return G_SOURCE_CONTINUE;
}

void rrclient_receiver_connect_init(void) {
   rrclient_receiver_catalog_init();

   if (!directory_maintenance_id) {
      /* Keep the network work out of the GTK event loop. The first check runs after startup; no synchronous HTTP fetch blocks the UI. */
      GSource *timer = g_timeout_source_new_seconds(300);
      g_source_set_callback(timer, receiver_directory_maintenance, NULL, NULL);
      directory_maintenance_id = g_source_attach(timer, rrclient_core_context());
      g_source_unref(timer);
   }
   mutation_token = event_on_message_domain_token("client.receiver.directory.mutate", receiver_directory_mutation, NULL, "core");

   if (!mutation_token) {
      Log(LOG_WARN, "receiver", "Cannot register SDR directory modifications");
   }
   refresh_token = event_on_message_domain_token("client.receiver.refresh.request", receiver_refresh_request, NULL, "core");

   if (!refresh_token) {
      Log(LOG_WARN, "receiver", "Cannot register SDR directory refresh requests");
   }
   snapshot_token = event_on_message_domain_token("client.receiver.snapshot.request", receiver_snapshot_request, NULL, "core");

   if (!snapshot_token) {
      Log(LOG_WARN, "receiver", "Cannot register catalog snapshot request");
   }
   command_token = event_on_message_domain_token("client.receiver.connect.request", receiver_connect_request_event, NULL, "core");
   disconnect_request_token = event_on_message_domain_token("client.receiver.disconnect.request", receiver_disconnect_request_event, NULL, "core");

   if (!command_token) {
      Log(LOG_WARN, "receiver", "Unable to register SDR connect command event");
   }
   result_token = event_on_token("ws.msg.bridge", receiver_result, NULL);
   close_token = event_on_token("disconnected", receiver_closed, NULL);
   joined_token = event_on_token("client.room.joined", receiver_room_joined, NULL);
   removed_token = event_on_token("room.deleted", receiver_room_removed, NULL);
}

void rrclient_receiver_connect_shutdown(void) {
   if (directory_maintenance_id) {
      rrclient_core_source_cancel(&directory_maintenance_id);
      directory_maintenance_id = 0;
   }
   catalog_next_check = 0;

   if (snapshot_token) {
      event_off_token(snapshot_token);
      snapshot_token = 0;
   }

   if (refresh_token) {
      event_off_token(refresh_token);
      refresh_token = 0;
   }

   if (mutation_token) {
      event_off_token(mutation_token);
      mutation_token = 0;
   }

   if (command_token) {
      event_off_token(command_token);
      command_token = 0;
   }
   if (disconnect_request_token) {
      event_off_token(disconnect_request_token);
      disconnect_request_token = 0;
   }

   if (result_token) {
      event_off_token(result_token);
   }

   if (close_token) {
      event_off_token(close_token);
   }

   if (joined_token) {
      event_off_token(joined_token);
   }

   if (removed_token) {
      event_off_token(removed_token);
   }
   result_token = close_token = joined_token = removed_token = 0;
   clear_pending();
   g_clear_pointer(&connected_receivers, g_hash_table_unref);
   g_clear_pointer(&receiver_rooms, g_hash_table_unref);
}
