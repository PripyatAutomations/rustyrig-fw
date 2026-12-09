//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Virtual owner sessions, room demand and authoritative request execution. */
#include "build_config.h"
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <glib.h>
#include <librrprotocol/rrprotocol.h>
#include <rrserver/srv.send.h>
#include <librrprotocol/ws.mediachan.h>
#include <librrprotocol/media.health.h>
#include <librrprotocol/server.events.h>
#include <librrprotocol/auth.h>
#include <librrprotocol/objects.h>
#include <librrprotocol/wire.h>
#include <rrserver/supervision.h>
#include <rrserver/relay.h>
#include <rrserver/media.direct.h>
#include <rrserver/media.h>
#include <rrserver/relay.h>
#include <rrserver/link.h>
#include <rrserver/identity.h>
#include <librustyaxe/config.h>
#include <rrserver/objects.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.registry.h>
#include <rrserver/rig.rooms.h>
#include <rrserver/rig.properties.h>
#include <rrserver/database.h>
#include <rrserver/discovery.h>
#include <rrserver/relay.internal.h>
#include <rrserver/files.policy.h>

extern struct GlobalState rig;
size_t rr_relay_wanted_count;
size_t rr_relay_remote_count;
size_t rr_relay_client_count;
struct remote_session *rr_relay_remotes;
struct relay_client *rr_relay_clients;

/* Find the borrowed remote session wrapping this protocol connection. */
struct remote_session *rr_relay_remote_for(rrconn_t *client) {
   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (&r->client == client) {
         return r;
      }
   }

   return NULL;
}

/* File grants are always resolved by the owning server against the
 * authenticated remote principal, never against a local uid or an origin-site
 * admin role. The share name is the file resource key. */
bool rr_relay_remote_file_allowed(rrconn_t *client, const char *share, const char *operation) {
#ifdef USE_SQLITE
   struct remote_session *remote = rr_relay_remote_for(client);
   const char *privilege = rr_files_remote_privilege(operation);

   if (!remote || !client->authenticated || !client->user || !client->user->enabled || !share || !*share || !privilege || !masterdb) {
      return false;
   }
   const char *host = rrserver_relay_client_server(client);
   const char *local_site = cfg_get("station.name");

   if (!host || !*host || !local_site || !*local_site || !strcmp(host, local_site)) {
      return false;
   }
   const char *username = remote->remote_account.name;
   time_t at = time(NULL);
   bool allowed = false;
   /* A specific file grant or a site-wide grant can authorize the operation.
    * Explicit denies override any broader grant, including admin/owner.
    * Legacy files.read/write grants remain usable in remote ACLs. */
   const char *legacy = rr_files_operation_writes(operation) ? "files.write" : "files.read";
   const char *operations[] = {privilege, legacy};

   for (unsigned i = 0; i < 2; ++i) {
      rr_resource_access_t access = db_resource_access_named(masterdb, username, host, "file", share, operations[i], at, share);

      if (access == RR_RESOURCE_DENY) {
         return false;
      }
      allowed |= access == RR_RESOURCE_ALLOW;
      access = db_resource_access_named(masterdb, username, host, "site", "*", operations[i], at, NULL);

      if (access == RR_RESOURCE_DENY) {
         return false;
      }
      allowed |= access == RR_RESOURCE_ALLOW;
   }

   /* A destination-issued file-scoped or site-scoped admin/owner grant may
    * access exported shares; these are not imported from source-site roles.
    * Share read=none / write=none and OS permissions are still enforced. */
   for (unsigned i = 0; i < 2; ++i) {
      const char *role = i ? "owner" : "admin";
      rr_resource_access_t access = db_resource_access_named(masterdb, username, host, "file", share, role, at, share);

      if (access == RR_RESOURCE_DENY) {
         return false;
      }
      if (access == RR_RESOURCE_ALLOW) {
         allowed = true;
      }
      access = db_resource_access_named(masterdb, username, host, "site", "*", role, at, NULL);

      if (access == RR_RESOURCE_DENY) {
         return false;
      }
      if (access == RR_RESOURCE_ALLOW) {
         allowed = true;
      }
   }

   return allowed;
#else
   (void)client;
   (void)share;
   (void)operation;
   return false;
#endif
}

/* Find or allocate local session relay state within the session limit. */
struct relay_client *rr_relay_client_for(rrconn_t *client, bool create) {
   for (struct relay_client *c = rr_relay_clients; c; c = c->next) {
      if (c->client == client) {
         return c;
      }
   }

   if (!create || rr_relay_client_count == MAX_RELAY_SESSIONS) {
      return NULL;
   }
   struct relay_client *c = calloc(1, sizeof(*c));
   char *id = g_uuid_string_random();

   if (!c || !id) {
      free(c);
      g_free(id);

      return NULL;
   }
   c->client = client;
   strcpy(c->id, id);
   g_free(id);
   c->next = rr_relay_clients;
   rr_relay_clients = c;
   rr_relay_client_count++;

   return c;
}

/* Track requested remote room membership for reconnect replay. */
void rr_relay_wanted_set(struct relay_client *client, const char *owner, const char *room, bool joined) {
   struct wanted_room **link = &client->wanted;
   while (*link && strcasecmp((*link)->room, room)) {
      link = &(*link)->next;
   }

   if (joined) {
      if (!*link && rr_relay_wanted_count < MAX_SUBSCRIPTIONS) {
         *link = calloc(1, sizeof(**link));

         if (*link) {
            snprintf((*link)->room, sizeof((*link)->room), "%s", room);
            rr_relay_wanted_count++;
         }
      }

      if (*link) {
         snprintf((*link)->owner, sizeof((*link)->owner), "%s", owner);
         (*link)->pending = false;
      }
   } else if (*link) {
      struct wanted_room *wanted = *link;
      *link = wanted->next;
      free(wanted);
      rr_relay_wanted_count--;
   }
}

/* Free a local session's desired remote-room list. */
void rr_relay_wanted_free(struct relay_client *client) {
   while (client->wanted) {
      struct wanted_room *w = client->wanted;
      client->wanted = w->next;
      free(w);
      rr_relay_wanted_count--;
   }
}

/* Schedule previously requested room memberships when an owner returns. */
void rr_relay_rejoin_owned_room(const char *owner, const char *room) {
   for (rrconn_t *client = http_client_list; client; client = client->next) {
      if (!client->authenticated || !client->user || !ws_client_in_room(client, room)) {
         continue;
      }
      struct relay_client *local = rr_relay_client_for(client, true);
      struct wanted_room *wanted = local ? local->wanted : NULL;
      while (wanted && strcasecmp(wanted->room, room)) {
         wanted = wanted->next;
      }

      if (wanted && !strcmp(wanted->owner, owner)) {
         continue;
      }

      if (local) {
         rr_relay_wanted_set(local, owner, room, true);

         for (wanted = local->wanted; wanted; wanted = wanted->next) {
            if (!strcasecmp(wanted->room, room)) {
               wanted->pending = true;
               break;
            }
         }

         local->retry_at = 0;
      }
      ws_client_part_room(client, room);
      rrserver_send_target_notice(
         client, room,
         wanted ? "Room %s belongs to a linked server; rejoining through its owner" : "Room %s belongs to a linked server; use /join to join its owner", room);
   }

   /* These virtual memberships belonged to our obsolete local room. */
   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (ws_client_in_room(&r->client, room)) {
         ws_client_part_room(&r->client, room);
      }
   }

   struct subscription **link = &rr_relay_subscriptions;
   while (*link) {
      struct subscription *s = *link;

      if (!strcasecmp(s->room, room) && strcmp(s->owner, owner)) {
         *link = s->next;
         free(s);
         rr_relay_subscription_count--;
      } else {
         link = &s->next;
      }
   }
}

/* Test local sessions and downstream subscriptions for room demand. */
bool rr_relay_demand(const char *owner, const char *room) {
   for (struct relay_client *c = rr_relay_clients; c; c = c->next) {
      if (ws_client_in_room(c->client, room)) {
         return true;
      }
   }

   for (struct subscription *s = rr_relay_subscriptions; s; s = s->next) {
      if (!strcmp(s->owner, owner) && !strcmp(s->room, room)) {
         return true;
      }
   }

   return false;
}

/* Notify a room owner when aggregate branch demand changes. */
void rr_relay_subscribe_upstream(const char *owner, const char *room, bool subscribe) {
   if (rr_relay_local_owner(owner)) {
      return;
   }
   dict *d = dict_new();

   if (!d) {
      return;
   }
   dict_add(d, "room", room);
   rr_relay_packet(owner, subscribe ? "subscribe" : "unsubscribe", NULL, NULL, d);
   dict_free(d);
}

/* Match joined-room scope against the room addressed by a state message. */
bool rr_relay_interested(const char *joined, const char *room, dict *d) {
   const char *family = dict_get(d, "msg.type", "");

   if (strcmp(family, "cat") && strcmp(family, "property")) {
      return !strcasecmp(joined, room);
   }
   struct catalog *a = rr_relay_room_catalog(joined), *b = rr_relay_room_catalog(room);
   const char *rig_a = a ? dict_get(a->descriptor, "catalog.rig", NULL) : NULL;
   const char *rig_b = b ? dict_get(b->descriptor, "catalog.rig", NULL) : NULL;

   if (!rig_a || !rig_b || strcmp(a->owner, b->owner) || strcmp(rig_a, rig_b)) {
      return false;
   }
   uint32_t mask = (uint32_t)dict_get_ulong(a->descriptor, "catalog.mask", 0);

   if (!mask) {
      return false;
   }
   const char *vfo = dict_get(d, "cat.vfo", dict_get(d, "cat.state.vfo", NULL));

   if (!strcmp(family, "property")) {
      struct catalog *object = rr_relay_find_catalog(dict_get(d, "target", ""));

      if (object && !strcmp(dict_get(object->descriptor, "object.type", ""), "vfo")) {
         vfo = dict_get(object->descriptor, "object.alias", NULL);
      }
   }

   if (vfo && vfo[0] && !vfo[1]) {
      unsigned letter = (unsigned)toupper((unsigned char)vfo[0]);

      return letter >= 'A' && letter <= 'Z' && (mask & (UINT32_C(1) << (letter - 'A')));
   }

   return true;
}

/* Test a client's joined rooms for interest in the supplied state. */
bool rr_relay_client_interested(rrconn_t *client, const char *room, dict *d) {
   char rooms[AUTOJOIN_LEN], *save = NULL;
   snprintf(rooms, sizeof(rooms), "%s", client->rooms);

   for (char *joined = strtok_r(rooms, ",", &save); joined; joined = strtok_r(NULL, ",", &save)) {
      if (rr_relay_interested(joined, room, d)) {
         return true;
      }
   }

   return false;
}

/* Test local and downstream interest before forwarding room state. */
bool rr_relay_state_demand(const char *owner, const char *room, dict *d) {
   for (struct relay_client *c = rr_relay_clients; c; c = c->next) {
      if (rr_relay_client_interested(c->client, room, d)) {
         return true;
      }
   }

   for (struct subscription *s = rr_relay_subscriptions; s; s = s->next) {
      if (!strcmp(s->owner, owner) && rr_relay_interested(s->room, room, d)) {
         return true;
      }
   }

   return false;
}

/* Forward owner state once per interested downstream branch. */
void rr_relay_publish_state(const char *owner, const char *room, dict *d, int remaining_ttl) {
   /* Only the owning node can sign this state. Every intermediary forwards its immutable signed payload; never sign somebody else's state. */
   dict *signed_state = NULL;

   if (rr_relay_local_owner(owner)) {
      signed_state = dict_clone(d);

      if (!signed_state || !rr_identity_public_base64()) {
         dict_free(signed_state);

         return;
      }
      dict_add(signed_state, "identity.owner", owner);
      dict_add(signed_state, "identity.domain", cfg_get("domain"));
      dict_add(signed_state, "identity.public-key", rr_identity_public_base64());
      dict_add(signed_state, "identity.scheme", "ed25519-catalog-v1");
      dict_add(signed_state, "identity.operation", "relay-state");
      dict_add(signed_state, "identity.session", "");
      dict_add(signed_state, "identity.destination", "*");
      dict_add(signed_state, "identity.username", owner);
      char stamp[32];
      snprintf(stamp, sizeof(stamp), "%lld", (long long)time(NULL));
      dict_add(signed_state, "identity.timestamp", stamp);
      char *nonce = g_uuid_string_random();

      if (!nonce) {
         dict_free(signed_state);

         return;
      }
      dict_add(signed_state, "identity.nonce", nonce);
      g_free(nonce);

      if (!rr_identity_sign_catalog(signed_state)) {
         dict_free(signed_state);

         return;
      }
   } else {
      if (strcmp(dict_get(d, "identity.owner", ""), owner) || strcmp(dict_get(d, "identity.operation", ""), "relay-state") ||
          !dict_get(d, "identity.signature", NULL)) {
         return;
      }
      signed_state = d;
   }
   /* State/chat is per subscribed neighbor, not per remote user. The receiving node fans out to its local clients and downstream branches. Keep duplicate
    * subscriptions from creating duplicate mesh packets. */
   guint interested = 0, forwarded = 0, duplicates = 0, failed = 0;

   for (struct subscription *s = rr_relay_subscriptions; s; s = s->next) {
      if (strcmp(s->owner, owner) || !rr_relay_interested(s->room, room, d)) {
         continue;
      }
      bool duplicate = false;

      for (struct subscription *before = rr_relay_subscriptions; before != s; before = before->next) {
         if (!strcmp(before->owner, owner) && !strcmp(before->node, s->node) && rr_relay_interested(before->room, room, d)) {
            duplicate = true;
         }
      }

      ++interested;

      if (duplicate) {
         ++duplicates;
         continue;
      }

      rr_relay_send_owned_ttl(s->node, owner, "state", signed_state, remaining_ttl);
      ++forwarded;
   }

   if (signed_state != d) {
      dict_free(signed_state);
   }

   if (interested) {
      Log(failed ? LOG_WARN : LOG_DEBUG, "relay.fanout",
          "Mesh state fanout: type=%s cmd=%s room=%s interested=%u next_hops=%u "
          "duplicate_subscriptions=%u failed=%u (one packet per subscribed branch, local delivery on receiver)",
          dict_get(d, "msg.type", ""), dict_get(d, "talk.cmd", dict_get(d, "cat.cmd", dict_get(d, "property.cmd", ""))), room ? room : "", interested,
          forwarded, duplicates, failed);
   }
}

/* Attach remote member information needed by local roster consumers. */
static void augment_userinfo(dict *d) {
   if (strcmp(dict_get(d, "talk.cmd", ""), "userinfo")) {
      return;
   }
   const char *name = dict_get(d, "talk.user", ""), *room = dict_get(d, "talk.room", NULL);
   unsigned count = 0;
   bool remote = false;

   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (!strcasecmp(r->client.chatname, name) && ws_client_in_room(&r->client, room)) {
         count++;
         remote = true;
      }
   }

   if (!remote) {
      return;
   }

   for (rrconn_t *c = http_client_list; c; c = c->next) {
      if (c->authenticated && !strcasecmp(c->chatname, name) && ws_client_in_room(c, room)) {
         count++;
      }
   }

   dict_add_uint(d, "talk.sessions", count);
}

/* Refresh a remote member's room-visible state. */
static void refresh_member(const char *name, const char *room) {
   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (!strcasecmp(r->client.chatname, name) && ws_client_in_room(&r->client, room)) {
         ws_send_userinfo_room(&r->client, NULL, room);

         return;
      }
   }

   for (rrconn_t *c = http_client_list; c; c = c->next) {
      if (c->authenticated && !strcasecmp(c->chatname, name) && ws_client_in_room(c, room)) {
         ws_send_userinfo_room(c, NULL, room);

         return;
      }
   }
}

/* Release a remote session, retaining it if backend key-up must retry. */
bool rr_relay_remove_remote(struct remote_session **link) {
   struct remote_session *r = *link;
   char rooms[AUTOJOIN_LEN], name[HTTP_USER_LEN + 1], *save = NULL;
   snprintf(rooms, sizeof(rooms), "%s", r->client.rooms);
   snprintf(name, sizeof(name), "%s", r->client.chatname);

   if (!r->client.authenticated && r->release_retry > (uint64_t)mono_us()) {
      return false;
   }
   r->client.authenticated = false;
   event_emit("protocol.session.closed", &r->client, NULL);
   ws_release_ptt_on_disconnect(&r->client);
   rrserver_direct_close(&r->client);

   if (r->client.is_ptt) {
      r->release_retry = mono_us() + 1000000;

      return false;
   }
   rr_relay_media_forget(&r->client, NULL, NULL);
   /* Remove virtual SDR membership before freeing the borrowed client
    * pointer retained by the first-listener tuning policy. */
   {
      char joined[AUTOJOIN_LEN];
      char *save = NULL;
      g_strlcpy(joined, rooms, sizeof(joined));
      for (char *room = strtok_r(joined, ",", &save); room; room = strtok_r(NULL, ",", &save)) {
         if (!g_ascii_strncasecmp(room, "#sdr-", 5)) {
            ws_client_part_room(&r->client, room);
         }
      }
   }
   *link = r->next;
   rr_relay_remote_count--;

   for (char *room = strtok_r(rooms, ",", &save); room; room = strtok_r(NULL, ",", &save)) {
      dict *part = dict_new();

      if (part) {
         dict_add(part, "msg.type", "talk");
         dict_add(part, "talk.cmd", "part");
         dict_add(part, "talk.room", room);
         dict_add(part, "talk.user", name);
         ws_broadcast_room_dict(NULL, part, room);
         dict_free(part);
      }
      refresh_member(name, room);
   }

   free(r);

   return true;
}

/* Route replies emitted for an owner-side virtual session to its origin. */
void rr_relay_send_remote(const char *event, const void *data, size_t length, rrconn_t *client, void *user) {
   (void)event;
   (void)user;

   if (length != sizeof(rr_server_io_t)) {
      return;
   }
   rr_server_io_t *io = (rr_server_io_t *)data;

   if (!rr_relay_applying) {
      augment_userinfo(io->message);
   }
   struct remote_session *r = rr_relay_remote_for(client);

   if (!r) {
      return;
   }
   io->handled = true;
   const char *family = dict_get(io->message, "msg.type", "");

   // Connection-wide capabilities belong to the client's home connection.
   if (!strcmp(family, "media") && (!strcmp(dict_get(io->message, "media.cmd", ""), "capab") || !strcmp(dict_get(io->message, "media.cmd", ""), "isupport"))) {
      io->result = true;

      return;
   }

   if (!strcmp(family, "media") && !strcmp(dict_get(io->message, "media.cmd", ""), "available")) {
      struct rr_mediachan *channel = media_chan_find_uuid(dict_get(io->message, "media.chan-uuid", ""));

      if (!channel || !media_client_in_channel_room(client, channel)) {
         io->result = true;

         return;
      }
   }
   dict *forward = io->message;

   if (!strcmp(dict_get(forward, "talk.session", ""), r->client.token)) {
      forward = dict_clone(io->message);

      if (!forward) {
         return;
      }
      // The existing authentication token field is shorter than a UUID.
      // Carry the complete relay session ID; the origin substitutes its token.
      dict_add(forward, "talk.session", r->id);
   }
   /* A virtual session may outlive its origin's route until the link-loss cleanup runs. It has no local socket to deliver to, so consume the message, record
    * the failed forward, and avoid an unbounded warning per property/media descriptor during link teardown. Never treat a failed relay as successfully
    * delivered. */
   bool reachable = rrserver_links_route(r->origin) != NULL;
   bool delivered = reachable && rr_relay_packet(r->origin, "reply", r->id, NULL, forward);
   io->result = true; /* consumed by the virtual-session transport */

   if (!delivered) {
      static guint64 dropped;
      static gint64 last_report;
      static guint64 last_count;
      ++dropped;
      gint64 at = g_get_monotonic_time();

      if (!last_report || at - last_report >= G_USEC_PER_SEC) {
         Log(LOG_WARN, "relay.reply", "Remote reply not delivered: origin=%s session=%.36s type=%s cmd=%s reason=%s dropped=%llu (+%llu since last report)",
             r->origin, r->id, family,
             !strcmp(family, "property") ? dict_get(io->message, "property.cmd", "")
             : !strcmp(family, "media")  ? dict_get(io->message, "media.cmd", "")
             : !strcmp(family, "talk")   ? dict_get(io->message, "talk.cmd", "")
                                         : "",
             reachable ? "relay send failed" : "origin route unavailable", (unsigned long long)dropped, (unsigned long long)(dropped - last_count));
         last_report = at;
         last_count = dropped;
      }
   }

   if (forward != io->message) {
      dict_free(forward);
   }
}

/* Relay locally published state to interested branches. */
void rr_relay_publish(const char *event, const void *data, size_t length, rrconn_t *client, void *user) {
   if (rr_relay_applying || length != sizeof(rr_server_publish_t)) {
      return;
   }
   const rr_server_publish_t *p = data;
   augment_userinfo(p->message);
   const char *room = p->room ? p->room : rr_relay_message_room(p->message);
   dict *message = p->message;

   if (!room && !strcmp(dict_get(message, "msg.type", ""), "cat") && dict_get(message, "cat.state.vfo", NULL)) {
      // Legacy cat.state is emitted only by the default-rig adapter. Give
      // its link copy an explicit scope; keep the local wire path intact.
      room = ws_authoritative_room();
      message = dict_clone(p->message);

      if (!message) {
         return;
      }
      dict_add(message, "cat.room", room);
   }
   struct catalog *c = rr_relay_room_catalog(room);

   if (c && rr_relay_local_owner(c->owner)) {
      rr_relay_publish_state(c->owner, room, message, -1);
   }

   if (message != p->message) {
      dict_free(message);
   }
}

/* Answer roster requests with merged relay user information. */
void rr_relay_roster(const char *event, const char *room, rrconn_t *client, void *user) {
   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (ws_client_in_room(&r->client, room)) {
         ws_send_userinfo_room(&r->client, client, room);
      }
   }
}

/* The owning server alone grants remote CAT authority. A remote user's origin-site admin flag is never consulted. */
bool rr_relay_cat_authorized(rrconn_t *client, const char *room, const char *command) {
#ifdef USE_SQLITE
   struct remote_session *r = rr_relay_remote_for(client);

   if (!r || !room || !*room || !command || !*command) {
      return false;
   }
   rr_server_rig_t *radio = rrserver_rig_for_room(room);
   const char *host = rrserver_relay_client_server(client);
   const char *uuid = radio ? rr_server_rig_id(radio) : NULL;

   if (!host || !*host || !uuid || !*uuid) {
      return false;
   }
   const char *symbol = rr_rig_registry_public_alias(rig.rigs, radio);
   /* Require destination-side tx (or rig.full), not merely rig.use. A room join alone is not authorization to retune or transmit. */
   rr_resource_access_t tx = db_resource_access_named(masterdb, r->remote_account.name, host, "rig", uuid, "tx", time(NULL), symbol);

   if (tx == RR_RESOURCE_ALLOW) {
      return true;
   }

   if (tx == RR_RESOURCE_DENY) {
      return false;
   }
   /* remote-admin is a destination-issued exception to origin-only admin, not an imported role from the originating server. */
   const char *next = rrserver_links_route(r->origin);
   bool allowed_hops = !cfg_get_bool("remote-admin.next-hop-only", true) || (next && !strcmp(next, r->origin));

   if (!allowed_hops || db_resource_access_named(masterdb, r->remote_account.name, host, "site", "*", "remote-admin", time(NULL), NULL) != RR_RESOURCE_ALLOW) {
      return false;
   }

   return db_resource_access_named(masterdb, r->remote_account.name, host, "site", "*", "admin", time(NULL), NULL) == RR_RESOURCE_ALLOW ||
          db_resource_access_named(masterdb, r->remote_account.name, host, "site", "*", "owner", time(NULL), NULL) == RR_RESOURCE_ALLOW;
#else
   (void)client;
   (void)room;
   (void)command;

   return false;
#endif
}

/* Chat in a relayed room uses the owning server's grants. A remote session's uid=-1 is intentional and cannot pass local has_priv(). */
static bool rr_relay_chat_authorized(rrconn_t *client, const char *room, const char *command) {
#ifdef USE_SQLITE
   struct remote_session *r = rr_relay_remote_for(client);

   if (!r || !room || !*room || !command) {
      return false;
   }
   const char *host = rrserver_relay_client_server(client);
   rr_server_rig_t *radio = rrserver_rig_for_room(room);
   char *owned_uuid = radio ? NULL : db_room_uuid(masterdb, room);
   const char *uuid = radio ? rr_server_rig_id(radio) : owned_uuid;
   const char *kind = radio ? "rig" : "room";
   const char *symbol = radio ? rr_rig_registry_public_alias(rig.rigs, radio) : room;
   bool allowed = false;

   if (host && *host && uuid && *uuid) {
      rr_resource_access_t access = db_resource_access_named(masterdb, r->remote_account.name, host, kind, uuid, "chat", time(NULL), symbol);
      allowed = access == RR_RESOURCE_ALLOW;

      if (access == RR_RESOURCE_UNSET) {
         access = db_resource_access_named(masterdb, r->remote_account.name, host, kind, uuid, radio ? "rig.use" : "room.join", time(NULL), symbol);
         allowed = access == RR_RESOURCE_ALLOW;
      }
   }
   free(owned_uuid);

   return allowed;
#else
   (void)client;
   (void)room;
   (void)command;

   return false;
#endif
}

/* Find or authenticate an owner-side virtual session for the originating user. */
static struct remote_session *owner_session(const char *origin, const char *id, const char *username) {
   /* The relay envelope is authenticated by the linked server transport. A remote principal is NOT a local login and must not inherit a local user's uid,
    * password, system roles, or permissions. */
   if (!origin || !rr_object_uuid_valid(origin) || !rrserver_links_route(origin) || !rr_object_uuid_valid(id) || !username || !*username ||
       strlen(username) > HTTP_USER_LEN) {
      return NULL;
   }

   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (strcmp(r->origin, origin) || strcmp(r->id, id)) {
         continue;
      }

      if (!r->client.authenticated || strcasecmp(r->client.chatname, username)) {
         return NULL;
      }

      return r;
   }

   if (rr_relay_remote_count == MAX_RELAY_SESSIONS) {
      return NULL;
   }
   struct remote_session *r = calloc(1, sizeof(*r));

   if (!r) {
      return NULL;
   }
   strcpy(r->origin, origin);
   strcpy(r->id, id);
   r->remote_account.uid = -1; /* has_priv() must never match local roles */
   r->remote_account.enabled = true;
   snprintf(r->remote_account.name, sizeof(r->remote_account.name), "%s", username);
   r->client.authenticated = r->client.active = r->client.is_ws = true;
   r->client.user = &r->remote_account;
   snprintf(r->client.chatname, sizeof(r->client.chatname), "%s", username);
   snprintf(r->client.token, sizeof(r->client.token), "%s", id);
   r->next = rr_relay_remotes;
   rr_relay_remotes = r;
   rr_relay_remote_count++;

   return r;
}

/* Apply a relayed request through authoritative owner-side admission checks. */
void rr_relay_execute(const char *origin, const char *id, const char *username, dict *d) {
   struct remote_session *r = owner_session(origin, id, username);
   const char *room = rr_relay_message_room(d);
   struct catalog *c = rr_relay_room_catalog(room);

   bool files = !strcmp(dict_get(d, "msg.type", ""), "file");
   bool sdr = !strcmp(dict_get(d, "msg.type", ""), "sdr") && rr_relay_permitted_message(d) && !strcmp(dict_get(d, "sdr.owner", ""), rrserver_links_node());
   bool administration = !strcmp(dict_get(d, "msg.type", ""), "admin") && !strcmp(dict_get(d, "admin.cmd", ""), "request");
   /* Authentication of the originating link is not an authorization grant. Remote subjects need explicit resource grants on the owning server;
    * they must never be mapped to a local login merely to get a UID. */
   bool scoped = false;
#ifdef USE_SQLITE

   if (r && administration) {
      /* The destination also enforces its own direct-peer restriction. */
      const char *next = rrserver_links_route(origin);
      bool allowed_hops = !cfg_get_bool("remote-admin.next-hop-only", true) || (next && !strcmp(next, origin));
      const char *host = rrserver_relay_client_server(&r->client);
      const char *local_site = cfg_get("station.name");

      if (allowed_hops && host && *host && local_site && strcmp(host, local_site)) {
         scoped = db_resource_access_named(masterdb, username, host, "site", "*", "remote-admin", time(NULL), NULL) == RR_RESOURCE_ALLOW &&
                  (db_resource_access_named(masterdb, username, host, "site", "*", "admin", time(NULL), NULL) == RR_RESOURCE_ALLOW ||
                   db_resource_access_named(masterdb, username, host, "site", "*", "owner", time(NULL), NULL) == RR_RESOURCE_ALLOW);
      }
   } else if (r && sdr) {
      /* RX slice controls are not remote administration. The owner makes
       * the final grant decision for the authenticated user@home-site. */
      const char *host = rrserver_relay_client_server(&r->client);
      const char *local_site = cfg_get("station.name");
      if (host && *host && local_site && strcmp(host, local_site)) {
         scoped = db_resource_access_named(masterdb, username, host, "site", "*", "websdr.connect", time(NULL), NULL) == RR_RESOURCE_ALLOW ||
                  db_resource_access_named(masterdb, username, host, "site", "*", "websdr.admin", time(NULL), NULL) == RR_RESOURCE_ALLOW;
      }
   } else if (r && files) {
      /* File paths are roomless. The file handler enforces per-share and
       * per-operation destination grants, including root-list filtering. */
      scoped = true;
   } else if (r && room && rrserver_media_sdr_room_active(room) && (!c || rr_relay_local_owner(c->owner))) {
      /* Transient SDR media rooms do not exist in db_room_list().
       * Their site-scoped RX grant is checked by the hardware owner. */
      const char *host = rrserver_relay_client_server(&r->client);
      const char *local_site = cfg_get("station.name");
      if (host && *host && local_site && strcmp(host, local_site)) {
         scoped = db_resource_access_named(masterdb, username, host, "site", "*", "websdr.connect", time(NULL), NULL) == RR_RESOURCE_ALLOW ||
                  db_resource_access_named(masterdb, username, host, "site", "*", "websdr.admin", time(NULL), NULL) == RR_RESOURCE_ALLOW;
      }
   } else if (r && room && *room) {
      const char *host = rrserver_relay_client_server(&r->client);
      rr_server_rig_t *radio = rrserver_rig_for_room(room);
      const char *kind = radio ? "rig" : "room";
      const char *uuid = radio ? rr_server_rig_id(radio) : NULL;
      char *owned_uuid = radio ? NULL : db_room_uuid(masterdb, room);

      if (!radio) {
         uuid = owned_uuid;
      }
      const char *local_site = cfg_get("station.name");

      if (host && *host && uuid && *uuid && local_site && strcmp(host, local_site)) {
         const char *symbol = radio ? rr_rig_registry_public_alias(rig.rigs, radio) : room;
         rr_resource_access_t access = db_resource_access_named(masterdb, username, host, kind, uuid, radio ? "rig.use" : "room.join", time(NULL), symbol);
         /* Link authentication never imports source-site owner/admin rights. Resolve the remote user@site against the destination's grants. */
         scoped = access == RR_RESOURCE_ALLOW;
      }
      free(owned_uuid);
   }
#endif

   /* The first JOIN can overtake signed catalog refresh. A live locally
    * registered slice is authoritative during this narrow window; remote
    * principals still require an explicit owning-site websdr grant. */
   bool live_sdr_room = room && rrserver_media_sdr_room_active(room) && (!c || rr_relay_local_owner(c->owner));
   if (!r || !scoped || (!administration && !files && !sdr && !live_sdr_room && (!c || !rr_relay_local_owner(c->owner))) ||
       (!administration && !rr_relay_permitted_message(d))) {
      if (room && !g_ascii_strncasecmp(room, "#sdr-", 5)) {
         Log(LOG_WARN, "relay.join",
             "Cluster SDR request rejected before JOIN: room=%s user=%s origin=%s catalog=%s active_slice=%s scope_granted=%s permitted=%s", room,
             username ? username : "", origin ? origin : "", c ? (rr_relay_local_owner(c->owner) ? "local" : "remote") : "missing",
             live_sdr_room ? "yes" : "no", scoped ? "yes" : "no", rr_relay_permitted_message(d) ? "yes" : "no");
      }
      dict *error = dict_new();

      if (error && files) {
         dict_add(error, "msg.type", "file");
         dict_add(error, "file.cmd", "result");
         dict_add(error, "request.id", dict_get(d, "request.id", ""));
         dict_add(error, "file.path", dict_get(d, "file.path", "/"));
         dict_add(error, "file.error", "Remote share access requires an explicit resource grant");
      } else if (error) {
         dict_add(error, "msg.type", "error");
#ifdef USE_SQLITE

         if (r && live_sdr_room && !scoped) {
            const char *host = rrserver_relay_client_server(&r->client);
            char reason[512];
            snprintf(reason, sizeof(reason),
                     "Cluster SDR JOIN %s denied: owning server requires an explicit "
                     "websdr.connect or websdr.admin site grant for %s@%s",
                     room, username ? username : "", host ? host : "unknown");
            dict_add(error, "error.msg", reason);
         } else if (r && room && *room && c && rr_relay_local_owner(c->owner) && rr_relay_permitted_message(d) && !scoped) {
            const char *host = rrserver_relay_client_server(&r->client);
            rr_server_rig_t *radio = rrserver_rig_for_room(room);
            char *room_uuid = radio ? NULL : db_room_uuid(masterdb, room);
            const char *uuid = radio ? rr_server_rig_id(radio) : room_uuid;
            char reason[512];
            snprintf(reason, sizeof(reason), "Remote room %s requires %s grant for %s@%s on owning server (resource %s %s)", room,
                     radio ? "rig.use" : "room.join", username, host ? host : "unknown", radio ? "rig" : "room", uuid ? uuid : "unknown");
            dict_add(error, "error.msg", reason);
            free(room_uuid);
         } else {
            dict_add(error, "error.msg", "Remote operation denied by resource authorization or routing");
         }
#else
         dict_add(error, "error.msg", "Remote operation denied by resource authorization or routing");
#endif
         rr_relay_packet(origin, "reply", id, NULL, error);
         dict_free(error);
      }

      return;
   }
   const char *source_ip = dict_get(d, "relay.ip", NULL);
   acl_subject_t source;

   if (source_ip) {
      if (!acl_subject_init(&source, source_ip, NULL, NULL, NULL) || (*r->client.user_ip && strcmp(r->client.user_ip, source_ip))) {
         ws_send_error(&r->client, "Invalid remote session source address");

         return;
      }
      snprintf(r->client.user_ip, sizeof(r->client.user_ip), "%s", source_ip);
   }
   dict_del(d, "relay.ip");
   const char *codecs = dict_get(d, "relay.codecs", NULL);

   if (codecs) {
      snprintf(r->client.media_codecs, sizeof(r->client.media_codecs), "%s", codecs);
   }
   dict_del(d, "relay.codecs");
   dict_del(d, "relay.deadline");
   bool ptt_on = (!strcmp(dict_get(d, "cat.cmd", ""), "ptt") && dict_get_bool(d, "cat.ptt", false)) ||
                 (!strcmp(dict_get(d, "property.name", ""), "ptt") && dict_get_bool(d, "property.value", false));

   if (ptt_on && !rrserver_direct_tx_ready(&r->client, room) && !rr_relay_proxy_tx_subscribed(r, room)) {
      ws_send_error(&r->client, "Remote PTT requires a live direct TX attachment or a proxy TX subscription");

      return;
   }

   /* Keep rejection telemetry bounded during live audio streams. */
   if (!strcmp(dict_get(d, "msg.type", ""), "media") && !strcmp(dict_get(d, "media.cmd", ""), "frame")) {
      struct rr_mediachan *channel = media_chan_find_uuid(dict_get(d, "media.chan-uuid", ""));

      if (!channel || strcmp(channel->room, room) || !media_client_in_channel_room(&r->client, channel)) {
         static gint64 last_invalid_log;
         gint64 at = g_get_monotonic_time();

         if (!last_invalid_log || at - last_invalid_log >= 5 * G_USEC_PER_SEC) {
            last_invalid_log = at;
            Log(LOG_WARN, "relay.media", "Owner rejected TX media channel/room: uuid=%s request_room=%s known_room=%s room_member=%s",
                dict_get(d, "media.chan-uuid", ""), room ? room : "", channel ? channel->room : "(unknown)",
                channel && media_client_in_channel_room(&r->client, channel) ? "yes" : "no");
         }

         return;
      }

      if (channel->subsystem == RR_BINFRAME_SUBSYS_AUDIO &&
          (channel->direction != RR_BINFRAME_DIR_TX || (!r->proxy_tx[channel - media_channels] && !rrserver_direct_tx_ready(&r->client, room)) ||
           !chan_id_in_array(r->client.tx_channels, MAX_TX_CHANNELS, channel - media_channels + 1))) {
         static gint64 last_auth_log;
         gint64 at = g_get_monotonic_time();

         if (!last_auth_log || at - last_auth_log >= 5 * G_USEC_PER_SEC) {
            last_auth_log = at;
            Log(LOG_WARN, "relay.media", "Owner rejected TX media authorization: uuid=%s stream=%ld direction=%u proxy_grant=%s direct_ready=%s", channel->uuid,
                (long)(channel - media_channels + 1), (unsigned)channel->direction, r->proxy_tx[channel - media_channels] ? "yes" : "no",
                rrserver_direct_tx_ready(&r->client, room) ? "yes" : "no");
         }

         return;
      }
      struct relay_media *m = rr_relay_media_map(&r->client, channel->uuid, true);

      if (m && rr_relay_media_reassemble(m, d)) {
         struct rr_binframe frame;

         if (!rr_binframe_parse(m->frame, m->size, &frame) && frame.hdr.stream == channel - media_channels + 1) {
            static gint64 last_rx_log;
            static unsigned received;
            received++;
            gint64 at = g_get_monotonic_time();

            if (!last_rx_log || at - last_rx_log >= 5 * G_USEC_PER_SEC) {
               Log(LOG_INFO, "relay.media", "Owner received TX relay frame: uuid=%s stream=%u payload=%zu frames_since_last=%u", channel->uuid,
                   (unsigned)frame.hdr.stream, frame.len, received);
               last_rx_log = at;
               received = 0;
            }
            ws_binframe_process_mg(&r->client, (const char *)m->frame, m->size);
         } else {
            static gint64 last_stream_log;
            gint64 at = g_get_monotonic_time();

            if (!last_stream_log || at - last_stream_log >= 5 * G_USEC_PER_SEC) {
               last_stream_log = at;
               Log(LOG_WARN, "relay.media", "Owner rejected reassembled TX frame: uuid=%s expected_stream=%ld bytes=%zu", channel->uuid,
                   (long)(channel - media_channels + 1), m->size);
            }
         }
         free(m->frame);
         m->frame = NULL;
      }

      return;
   }
   /* File requests are roomless. The owner-side handler applies remote share grants, never a synthetic local uid. */
   char *wire = rr_wire_encode(d);

   if (!wire) {
      ws_send_error(&r->client, "Invalid remote client message");

      return;
   }
   free(wire);
   bool was_ptt = r->client.is_ptt;
   /* The protocol library intentionally rejects admin for synthetic remote users with uid=-1. Here the authenticated link identity has already passed
    * destination-side site grants; the application handler checks each administrative capability again. */
   bool ok;

   if (administration) {
      event_emit_dict("admin.cmd", &r->client, d);
      ok = true;
   } else {
      ws_rigctl_set_resource_authorizer(rr_relay_cat_authorized);
      ws_chat_set_resource_authorizer(rr_relay_chat_authorized);
      ok = ws_process_dict(&r->client, d);
   }

   if (!was_ptt && r->client.is_ptt) {
      /* A bounded startup window lets the client start audio after PTT acknowledgement. */
      r->proxy_started = mono_us();
      r->proxy_frame = 0;
      r->release_retry = 0;
   }

   if (!strcmp(dict_get(d, "msg.type", ""), "media") && ok) {
      struct rr_mediachan *channel = media_chan_find_uuid(dict_get(d, "media.chan-uuid", ""));
      const char *media_cmd = dict_get(d, "media.cmd", "");

      if (channel && channel->subsystem == RR_BINFRAME_SUBSYS_AUDIO && channel->direction == RR_BINFRAME_DIR_TX) {
         if (!strcmp(media_cmd, "subscribe")) {
            r->proxy_tx[channel - media_channels] = strcmp(dict_get(d, "media.transport", ""), "direct") != 0;
         } else if (!strcmp(media_cmd, "unsubscribe")) {
            r->proxy_tx[channel - media_channels] = false;
         }
      }
   }
   const char *cmd = dict_get(d, "talk.cmd", "");

   if (!strcmp(cmd, "join") && (!ok || !ws_client_in_room(&r->client, room))) {
      bool rig_base = room && ws_room_rig_base(room);
      bool configured = room && rrserver_rig_room_configured(room);
      bool metadata = room && ws_room_tx_control(room);
      bool exists = false, deleted = false, db_ok = false;
#ifdef USE_SQLITE
      db_ok = room && db_room_status(masterdb, room, &exists, &deleted);
#endif
      Log(LOG_WARN, "relay.join",
          "Remote JOIN failed on owner: room=%s user=%s origin=%s session=%s "
          "process_ok=%s member=%s rig_base=%s configured=%s room_metadata=%s "
          "db_ok=%s db_exists=%s db_deleted=%s",
          room ? room : "(none)", username, origin, id, ok ? "yes" : "no", room && ws_client_in_room(&r->client, room) ? "yes" : "no", rig_base ? "yes" : "no",
          configured ? "yes" : "no", metadata ? "yes" : "no", db_ok ? "yes" : "no", exists ? "yes" : "no", deleted ? "yes" : "no");

      /* The protocol handler already sends its generic failure. Add the reason that distinguishes a stale catalog from an authorization or room-initialization
       * problem on the actual owning server. */
      if (rig_base && !configured) {
         rrserver_send_target_error(&r->client, room, "JOIN %s: owning server has no configured rig room (stale catalog or rig unavailable)", room);
      } else if (rig_base && !metadata) {
         rrserver_send_target_error(&r->client, room, "JOIN %s: owning server has no active rig-room metadata", room);
      } else if (!db_ok) {
         rrserver_send_target_error(&r->client, room, "JOIN %s: owning server could not read room database status", room ? room : "");
      } else if (deleted) {
         rrserver_send_target_error(&r->client, room, "JOIN %s: room is marked deleted on owning server", room);
      } else {
         rrserver_send_target_error(&r->client, room, "JOIN %s: owning server rejected room membership; check relay.join and room logs", room ? room : "");
      }
   }

   if (ok && !strcmp(cmd, "join") && ws_client_in_room(&r->client, room)) {
      dict *joined = dict_new();

      if (joined) {
         dict_add(joined, "msg.type", "talk");
         dict_add(joined, "talk.cmd", "join");
         dict_add(joined, "talk.room", room);
         dict_add(joined, "talk.target", room);
         dict_add(joined, "talk.user", r->client.chatname);
         dict_add(joined, "talk.session", r->id);
         dict_add_bool(joined, "room.has-vfos", ws_room_has_vfos(room));
         dict_add_bool(joined, "room.tx-control", ws_room_tx_control(room));
         dict_add_ulong(joined, "room.vfo-mask", ws_room_vfo_mask(room));
         dict_add_bool(joined, "room.rx-tunable", ws_room_rx_tunable(room));
         dict_add_ulong(joined, "room.rx-tuning-mask", ws_room_rx_tuning_mask(room));
         rr_relay_packet(origin, "reply", id, NULL, joined);
         dict_free(joined);
      }
      ws_send_userinfo_room(&r->client, NULL, room);
      rrserver_objects_room_state(&r->client, room);
      media_send_available_all(&r->client);
   } else if (ok && !strcmp(cmd, "part")) {
      refresh_member(r->client.chatname, room);
   }
}

/* Update local room membership after an authoritative remote join/part. */
void rr_relay_update_membership(rrconn_t *client, const char *room, bool joined) {
   if (joined) {
      if (!ws_client_in_room(client, room) && strlen(client->rooms) + strlen(room) + 2 < sizeof(client->rooms)) {
         if (*client->rooms) {
            strlcat(client->rooms, ",", sizeof(client->rooms));
         }
         strlcat(client->rooms, room, sizeof(client->rooms));
      }
   } else {
      char copy[AUTOJOIN_LEN], out[AUTOJOIN_LEN] = "", *save = NULL;
      snprintf(copy, sizeof(copy), "%s", client->rooms);

      for (char *r = strtok_r(copy, ",", &save); r; r = strtok_r(NULL, ",", &save)) {
         if (!strcasecmp(r, room)) {
            continue;
         }

         if (*out) {
            strlcat(out, ",", sizeof(out));
         }
         strlcat(out, r, sizeof(out));
      }

      snprintf(client->rooms, sizeof(client->rooms), "%s", out);
   }
}

/* Apply a remote object update or send an ordinary reply to a local client. */
void rr_relay_deliver(rrconn_t *client, dict *d) {
   const char *family = dict_get(d, "msg.type", "");

   if (!strcmp(family, "object") || !strcmp(family, "property")) {
      rrserver_objects_remote(client, d);
   } else {
      rr_relay_applying = true;
      ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
      rr_relay_applying = false;
   }
}
