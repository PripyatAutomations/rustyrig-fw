// rrclient/rooms.c: Handling of chat/control rooms
//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/rooms.h>
#include <rrclient/voice.h>
#include <rrclient/ui.h>
#include <rrclient/connman.h>
#include <rrclient/connection.state.h>
#include <rrclient/frontend.h>

typedef struct client_room {
   char name[128];
   char vfos[512];
   char topic[512];
   uint32_t vfo_mask;
   bool tx_control, offline, has_vfos;
   bool rx_tunable;
   uint32_t rx_tuning_mask;
   char active_vfo;
   struct client_room *next;
} client_room_t;

static client_room_t *rooms;
/* Client-local namespace is not swapped with rrserver connection contexts. */
static client_room_t local_sdr_room = {.name = "&local-sdr", .topic = "Local SDR receivers", .active_vfo = 'A', .rx_tunable = true};

static bool local_sdr_present;
static bool is_local_sdr(const char *name) {
   return name && !strcasecmp(name, "&local-sdr");
}

static client_room_t *room_chain(const char *name) {
   return is_local_sdr(name) ? (local_sdr_present ? &local_sdr_room : NULL) : rooms;
}

static char **available_rooms;
static size_t available_room_count;
static char **reconnect_rooms;
static size_t reconnect_room_count;

static void reconnect_rooms_clear(void) {
   for (size_t i = 0; i < reconnect_room_count; i++) {
      free(reconnect_rooms[i]);
   }

   free(reconnect_rooms);
   reconnect_rooms = NULL;
   reconnect_room_count = 0;
}

static void joined_rooms_clear(void) {
   while (rooms) {
      client_room_t *next = rooms->next;
      free(rooms);
      rooms = next;
   }
}

static bool room_names_contain(char *const *list, size_t count, const char *room) {
   for (size_t i = 0; i < count; i++) {
      if (!strcasecmp(list[i], room)) {
         return true;
      }
   }

   return false;
}

static void available_rooms_clear(void) {
   for (size_t i = 0; i < available_room_count; i++) {
      free(available_rooms[i]);
   }

   free(available_rooms);
   available_rooms = NULL;
   available_room_count = 0;
}

static const char *canonical(const char *room) {
   return (room && *room) ? room : ws_authoritative_room();
}

bool rrclient_room_is_joined(const char *room) {
   const char *want = canonical(room);

   for (client_room_t *r = room_chain(want); r; r = is_local_sdr(want) ? NULL : r->next) {
      if (!strcasecmp(r->name, want)) {
         return true;
      }
   }

   return false;
}

bool rrclient_room_join(const char *room) {
   const char *name = canonical(room);

   if (!name || !*name) {
      return false;
   }

   if (is_local_sdr(name)) {
      bool first_join = !local_sdr_present;
      local_sdr_present = true;
      local_sdr_room.offline = false;

      if (first_join) {
         event_emit("client.room.joined", NULL, "&local-sdr");
      }

      return true;
   }

   if (rrclient_room_is_joined(name)) {
      rrclient_room_set_offline(name, false);

      return true;
   }
   client_room_t *r = calloc(1, sizeof(*r));

   if (!r) {
      return false;
   }
   strlcpy(r->name, name, sizeof(r->name));
   r->active_vfo = 'A';
   r->next = rooms;
   rooms = r;

   /* JOIN acknowledgement arrived: the intent is now an active room. */
   for (size_t i = 0; i < reconnect_room_count;) {
      if (strcasecmp(reconnect_rooms[i], name)) {
         i++;
         continue;
      }
      free(reconnect_rooms[i]);
      memmove(reconnect_rooms + i, reconnect_rooms + i + 1, (reconnect_room_count - i - 1) * sizeof(*reconnect_rooms));
      reconnect_room_count--;
   }

   event_emit("client.room.joined", rrclient_connection_context(), name);

   return true;
}

bool rrclient_room_offline(const char *room) {
   if (!room || !*room) {
      return false;
   }
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->offline;
      }
   }

   return false;
}

void rrclient_room_set_offline(const char *room, bool offline) {
   if (!room || !*room) {
      return;
   }
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->offline = offline;

         return;
      }
   }
}

bool rrclient_chat_input_blocked(const char *text) {
   const char *room = ui_active_window_name();

   return text && *text && *text != '/' && rrclient_room_offline(room ? room : rrclient_current_room());
}

/* JOIN intent survives a connection loss, including unacknowledged JOINs. */
static bool remember_join(const char *name) {
   if (room_names_contain(reconnect_rooms, reconnect_room_count, name)) {
      return true;
   }
   char *copy = strdup(name);

   if (!copy) {
      return false;
   }
   char **grown = realloc(reconnect_rooms, (reconnect_room_count + 1) * sizeof(*grown));

   if (!grown) {
      free(copy);

      return false;
   }
   reconnect_rooms = grown;
   reconnect_rooms[reconnect_room_count++] = copy;

   return true;
}

bool rrclient_room_request_join(const char *room) {
   if (!room || !*room || rrclient_room_is_joined(room)) {
      return false;
   }

   if (!remember_join(room)) {
      return false;
   }

   if (!rrclient_connection_context()) {
      return false;
   }
   dict *d = dict_new();

   if (!d) {
      return false;
   }
   dict_add(d, "msg.type", "talk");
   dict_add(d, "talk.cmd", "join");
   dict_add(d, "talk.target", room);
   bool ok = ws_send_dict(NULL, rrclient_connection_context(), d, WEBSOCKET_OP_TEXT);
   dict_free(d);

   return ok;
}

typedef struct {
   const char *room;
   bool sent;
} rr_room_join_request_t;
static void rrclient_room_membership_in_context(void *userdata) {
   rr_room_join_request_t *request = userdata;
   request->sent = rrclient_room_is_joined(request->room);
}
bool rrclient_room_is_joined_on_server(const char *profile, const char *room) {
   if (!profile || !*profile || !room || !*room) {
      return false;
   }
   rrconn_t *connection = rrclient_connection_find(profile);
   if (!connection || !connection->is_ws || !connection->authenticated || !rrclient_connection_is_connected(connection)) {
      return false;
   }
   rr_room_join_request_t request = {.room = room, .sent = false};
   rrclient_connection_dispatch(connection, rrclient_room_membership_in_context, &request);
   return request.sent;
}
static void rrclient_room_join_in_context(void *userdata) {
   rr_room_join_request_t *request = userdata;
   request->sent = rrclient_room_is_joined(request->room) || rrclient_room_request_join(request->room);
}
/* Join exactly the selected receiver's server, preserving the active user
 * context and the existing reconnect-room and JOIN confirmation machinery.
 * This is shared by GTK, TUI and any future frontend. */
bool rrclient_room_request_join_on_server(const char *profile, const char *room) {
   if (!profile || !*profile || !room || !*room) {
      return false;
   }
   rrconn_t *connection = rrclient_connection_find(profile);
   if (!connection || !connection->is_ws || !connection->authenticated || !rrclient_connection_is_connected(connection)) {
      return false;
   }
   rr_room_join_request_t request = {.room = room, .sent = false};
   rrclient_connection_dispatch(connection, rrclient_room_join_in_context, &request);
   return request.sent;
}

static void rrclient_room_part_in_context(void *userdata) {
   rr_room_join_request_t *request = userdata;
   dict *d = dict_new();
   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "talk");
   dict_add(d, "talk.cmd", "part");
   dict_add(d, "talk.target", request->room);
   request->sent = ws_send_dict(NULL, rrclient_connection_context(), d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}
bool rrclient_room_request_part_on_server(const char *profile, const char *room) {
   if (!profile || !*profile || !room || !*room) {
      return false;
   }
   rrconn_t *connection = rrclient_connection_find(profile);
   if (!connection || !connection->is_ws || !connection->authenticated || !rrclient_connection_is_connected(connection)) {
      return false;
   }
   rr_room_join_request_t request = {.room = room, .sent = false};
   rrclient_connection_dispatch(connection, rrclient_room_part_in_context, &request);
   return request.sent;
}

bool rrclient_room_part(const char *room) {
   const char *name = canonical(room);

   if (!name || !*name) {
      return false;
   }
   bool removed = false;

   for (size_t i = 0; i < reconnect_room_count;) {
      if (!strcasecmp(reconnect_rooms[i], name)) {
         free(reconnect_rooms[i]);
         memmove(reconnect_rooms + i, reconnect_rooms + i + 1, (reconnect_room_count - i - 1) * sizeof(*reconnect_rooms));
         reconnect_room_count--;
         removed = true;
      } else {
         i++;
      }
   }

   client_room_t **pp = &rooms;
   while (*pp) {
      client_room_t *r = *pp;

      if (!strcasecmp(r->name, name)) {
         rrclient_room_voice_auto_leave(name);
         *pp = r->next;
         free(r);

         return true;
      }
      pp = &r->next;
   }
   return removed;
}

void rrclient_rooms_clear(void) {
   joined_rooms_clear();
   available_rooms_clear();
   reconnect_rooms_clear();
}

void rrclient_rooms_disconnect(void) {
   for (client_room_t *room = rooms; room; room = room->next) {
      /* Temporary SDR rooms cannot be restored with a bare JOIN: their owning receiver bridge must first be created again. */
      if ((room->name[0] == '#' || room->name[0] == '&') && !(strlen(room->name) == 13 && !strncasecmp(room->name, "#sdr-", 5))) {
         remember_join(room->name);
      }
   }

   joined_rooms_clear();
   available_rooms_clear();
}

void rrclient_rooms_rejoin_available(void) {
   /* An IRC channel may be private/unlisted. Do not make a LIST entry a prerequisite for restoring a tab or an in-flight JOIN. */
   for (size_t i = 0; i < reconnect_room_count;) {
      if (strlen(reconnect_rooms[i]) == 13 && !strncasecmp(reconnect_rooms[i], "#sdr-", 5)) {
         /* Also discard stale intents saved by older client versions. */
         free(reconnect_rooms[i]);
         memmove(reconnect_rooms + i, reconnect_rooms + i + 1, (reconnect_room_count - i - 1) * sizeof(*reconnect_rooms));
         reconnect_room_count--;
         continue;
      }

      if (!rrclient_room_is_joined(reconnect_rooms[i])) {
         rrclient_room_request_join(reconnect_rooms[i]);
      }
      i++;
   }

   /* Keep JOIN intents until the server confirms each JOIN. A missing LIST entry or a failed send must not silently discard the channel. */
}

const char *rrclient_room_iter(unsigned int index) {
   client_room_t *room = rooms;
   while (room && index--) {
      room = room->next;
   }
   return room ? room->name : NULL;
}

void rrclient_rooms_set_available(const char *list) {
   available_rooms_clear();
   char *copy = list ? strdup(list) : NULL;

   if (!copy) {
      return;
   }
   char *save = NULL;

   /* Available rooms belong to the current connection's saved room context. Keep the server's LIST intact; room names do not establish ownership. */
   for (char *room = strtok_r(copy, " \t\r\n", &save); room; room = strtok_r(NULL, " \t\r\n", &save)) {
      if (available_room_count >= 1024 || (room[0] != '#' && room[0] != '&')) {
         continue;
      }
      bool duplicate = false;

      for (size_t i = 0; i < available_room_count; i++) {
         if (!strcasecmp(available_rooms[i], room)) {
            duplicate = true;
            break;
         }
      }

      if (duplicate) {
         continue;
      }
      char **grown = realloc(available_rooms, (available_room_count + 1) * sizeof(*grown));

      if (!grown) {
         break;
      }
      available_rooms = grown;
      available_rooms[available_room_count] = strdup(room);

      if (available_rooms[available_room_count]) {
         available_room_count++;
      }
   }

   free(copy);
}

void rrclient_room_available_remove(const char *room) {
   if (!room) {
      return;
   }

   /* An unlisted channel can still be joined; dropping its LIST entry must not cancel a pending JOIN or reconnect intent. */
   for (size_t i = 0; i < available_room_count;) {
      if (strcasecmp(available_rooms[i], room)) {
         i++;
         continue;
      }
      free(available_rooms[i]);
      memmove(&available_rooms[i], &available_rooms[i + 1], (available_room_count - i - 1) * sizeof(*available_rooms));
      available_room_count--;
   }
}

const char *rrclient_room_available_iter(unsigned int index) {
   return index < available_room_count ? available_rooms[index] : NULL;
}

bool rrclient_room_set_vfos(const char *room, const char *vfos) {
   if (!rrclient_room_join(room)) {
      return false;
   }
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         strlcpy(r->vfos, vfos ? vfos : "", sizeof(r->vfos));

         /* SDR VFOs are UUID-backed, not named rig0.vfo_a. Preserve the actual UUID while exposing its current single receiver as VFO A to UI controls that
          * still consult the legacy bitmask. */
         if (strlen(name) == 13 && !strncasecmp(name, "#sdr-", 5)) {
            r->vfo_mask = r->vfos[0] ? UINT32_C(1) : 0;
         }

         return true;
      }
   }

   return false;
}

bool rrclient_room_set_vfo_mask(const char *room, unsigned long mask) {
   if (is_local_sdr(room)) {
      local_sdr_present = true;
      local_sdr_room.vfo_mask = (uint32_t)mask;

      return true;
   }
   char vfos[256] = "";
   size_t used = 0;

   for (unsigned int i = 0; i < 32; i++) {
      if (!(mask & (1UL << i))) {
         continue;
      }
      int n = snprintf(vfos + used, sizeof(vfos) - used, "%srig0.vfo_%c", used ? " " : "", (char)('a' + i));

      if (n < 0 || (size_t)n >= sizeof(vfos) - used) {
         break;
      }
      used += (size_t)n;
   }

   bool ok = rrclient_room_set_vfos(room, vfos);
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->vfo_mask = (uint32_t)mask;
         if (mask) r->has_vfos = true;
         break;
      }
   }

   return ok;
}

const char *rrclient_room_vfos(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->vfos;
      }
   }

   return "";
}

bool rrclient_room_set_topic(const char *room, const char *topic) {
   if (!rrclient_room_join(room)) {
      return false;
   }
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         strlcpy(r->topic, topic ? topic : "", sizeof(r->topic));

         return true;
      }
   }

   return false;
}

const char *rrclient_room_topic(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->topic;
      }
   }

   return "";
}

const char *rrclient_current_room(void) {
   if (!rrclient_present_context()) {
      return ws_authoritative_room();
   }

   if (frontend_ops()) {
      const char *room = frontend_ops()->chat_current_room();

      if (room && *room) {
         return room;
      }
   }

   return ws_authoritative_room();
}

void rrclient_room_set_control_flags(const char *room, bool tx, bool rx) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->tx_control = tx;
         r->rx_tunable = rx;

         return;
      }
   }
}

bool rrclient_room_tx_control(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->tx_control && !r->offline;
      }
   }

   return false;
}

bool rrclient_room_rx_tunable(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->rx_tunable && !r->offline;
      }
   }

   return false;
}

void rrclient_room_set_rx_tuning_mask(const char *room, uint32_t mask) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->rx_tuning_mask = mask;

         return;
      }
   }
}

uint32_t rrclient_room_rx_tuning_mask(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->rx_tuning_mask;
      }
   }

   return 0;
}

void rrclient_room_set_has_vfos(const char *room, bool enabled) {
   const char *name = canonical(room);
   for (client_room_t *r = room_chain(name); r;
        r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->has_vfos = enabled;
         return;
      }
   }
}
bool rrclient_room_has_vfos(const char *room) {
   const char *name = canonical(room);
   for (client_room_t *r = room_chain(name); r;
        r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->has_vfos || r->vfo_mask != 0 || r->vfos[0] != 0;
      }
   }
   return false;
}
uint32_t rrclient_room_vfo_mask(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         return r->vfo_mask;
      }
   }

   return 0;
}

char rrclient_room_active_vfo(const char *room) {
   const char *name = canonical(room);

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name) && r->active_vfo >= 'A' && r->active_vfo <= 'Z') {
         return r->active_vfo;
      }
   }

   return 'A';
}

void rrclient_room_set_active_vfo(const char *room, char vfo) {
   const char *name = canonical(room);

   if (vfo < 'A' || vfo > 'Z') {
      return;
   }

   for (client_room_t *r = room_chain(name); r; r = is_local_sdr(name) ? NULL : r->next) {
      if (!strcasecmp(r->name, name)) {
         r->active_vfo = vfo;

         return;
      }
   }
}

/* Save/load the component view when entering a server connection context. */
typedef struct {
   client_room_t *rooms;
   char **available_rooms, **reconnect_rooms;
   size_t available_room_count, reconnect_room_count;
} rrclient_rooms_context;
void rrclient_rooms_context_swap(void **saved) {
   if (!*saved) {
      *saved = calloc(1, sizeof(rrclient_rooms_context));

      if (!*saved) {
         abort();
      }
   }
   rrclient_rooms_context *state = *saved;
   {
      __typeof__(rooms) temporary;
      memcpy(&temporary, &rooms, sizeof(rooms));
      memcpy(&rooms, &state->rooms, sizeof(rooms));
      memcpy(&state->rooms, &temporary, sizeof(rooms));
   }
   {
      __typeof__(available_rooms) temporary;
      memcpy(&temporary, &available_rooms, sizeof(available_rooms));
      memcpy(&available_rooms, &state->available_rooms, sizeof(available_rooms));
      memcpy(&state->available_rooms, &temporary, sizeof(available_rooms));
   }
   {
      __typeof__(available_room_count) temporary;
      memcpy(&temporary, &available_room_count, sizeof(available_room_count));
      memcpy(&available_room_count, &state->available_room_count, sizeof(available_room_count));
      memcpy(&state->available_room_count, &temporary, sizeof(available_room_count));
   }
   {
      __typeof__(reconnect_rooms) temporary;
      memcpy(&temporary, &reconnect_rooms, sizeof(reconnect_rooms));
      memcpy(&reconnect_rooms, &state->reconnect_rooms, sizeof(reconnect_rooms));
      memcpy(&state->reconnect_rooms, &temporary, sizeof(reconnect_rooms));
   }
   {
      __typeof__(reconnect_room_count) temporary;
      memcpy(&temporary, &reconnect_room_count, sizeof(reconnect_room_count));
      memcpy(&reconnect_room_count, &state->reconnect_room_count, sizeof(reconnect_room_count));
      memcpy(&state->reconnect_room_count, &temporary, sizeof(reconnect_room_count));
   }
}

void rrclient_rooms_context_free(void *saved) {
   if (!saved) {
      return;
   }
   rrclient_rooms_context_swap(&saved);
   rrclient_rooms_clear();
   rrclient_rooms_context_swap(&saved);
   free(saved);
}
