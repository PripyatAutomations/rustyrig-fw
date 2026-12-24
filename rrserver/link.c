//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Authenticated server-to-server WS/WSS links form an undirected tree.
// Either endpoint may initiate a socket; overlapping components are rejected.
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include "build_config.h"
#include <librustyaxe/core.h>
#include <rrserver/link.h>
#include <rrserver/identity.h>
#include <rrserver/relay.h>
#include <librrprotocol/crypto.h>
#include <rrserver/acl.h>
#ifdef USE_SQLITE
#include <rrserver/database.h>
#endif

#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/wire.h>
#include <librrprotocol/objects.h>
#include <librrprotocol/link.wire.h>
#include <librrprotocol/server.events.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.registry.h>
#include <rrserver/link.tree.h>
#include <rrserver/link.mesh.h>
#include <rrserver/link.internal.h>
#include <rrserver/mesh.bootstrap.h>
struct rr_links links;

/* Show public certificate identity when TLS provisioning fails. */
static void tls_log_existing_certificate(const char *path, const char *expected) {
   FILE *fp = fopen(path, "rb");

   if (!fp) {
      Log(LOG_CRIT, "mesh.identity", "Cannot read TLS certificate %s: %s", path, g_strerror(errno));

      return;
   }
   X509 *cert = PEM_read_X509(fp, NULL, NULL, NULL);
   fclose(fp);

   if (!cert) {
      Log(LOG_CRIT, "mesh.identity", "Existing TLS certificate is invalid PEM X.509: %s", path);

      return;
   }
   char cn[256] = "(absent)";

   if (X509_NAME_get_text_by_NID(X509_get_subject_name(cert), NID_commonName, cn, sizeof(cn)) < 0) {
      g_strlcpy(cn, "(absent)", sizeof(cn));
   }
   GENERAL_NAMES *names = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
   GString *sans = g_string_new(NULL);

   if (names) {
      for (int i = 0; i < sk_GENERAL_NAME_num(names); ++i) {
         const GENERAL_NAME *entry = sk_GENERAL_NAME_value(names, i);

         if (entry->type != GEN_DNS) {
            continue;
         }
         const ASN1_STRING *value = entry->d.dNSName;
         const unsigned char *bytes = ASN1_STRING_get0_data(value);
         int len = ASN1_STRING_length(value);

         if (sans->len) {
            g_string_append(sans, ", ");
         }

         if (len <= 0 || memchr(bytes, 0, (size_t)len)) {
            g_string_append(sans, "(invalid)");
            continue;
         }

         for (int j = 0; j < len; ++j) {
            g_string_append_c(sans, bytes[j] >= 33 && bytes[j] <= 126 ? (char)bytes[j] : '?');
         }
      }

      GENERAL_NAMES_free(names);
   }
   bool matches = X509_check_host(cert, expected, 0, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT, NULL) == 1;
   Log(LOG_CRIT, "mesh.identity", "Existing certificate CN=%s, DNS SANs=%s; expected DNS SAN=%s (%s)", cn, sans->len ? sans->str : "(none)", expected,
       matches ? "matches" : "MISMATCH");

   if (!matches) {
      Log(LOG_CRIT, "mesh.identity", "Reissue the certificate for %s using the existing TLS private key to preserve the SPKI identity", expected);
   }
   g_string_free(sans, TRUE);
   X509_free(cert);
}

static void send_snapshot(struct link_session *session);
static void broadcast(struct link_session *exclude, dict *d);

static const char *config_value(const char *key, const char *fallback) {
   const char *value = cfg_get(key);

   return value ? value : fallback;
}

static const char *peer_value(const char *section, const char *key) {
   static char name[256];
   snprintf(name, sizeof(name), "%s.%s", section, key);

   return cfg_get(name);
}

static void health_record(struct link_peer *peer, const char *category, unsigned severity, double value, const char *reason);
void fail_cause(struct link_session *session, const char *cause, const char *reason) {
   if (!session || session_closing(session)) {
      return;
   }
   session->close_cause = cause;
   snprintf(session->close_reason, sizeof(session->close_reason), "%s", reason ? reason : "unspecified failure");
   Log(LOG_WARN, "link", "Connection to %s: %s", session->peer ? session->peer->site : "unknown station", session->close_reason);

   /* Established failures are recorded once at close with uptime and cause. Setup failures have no established-link close event, so record here. */
   if (session->peer && !session->established) {
      char context[320];
      snprintf(context, sizeof(context), "cause=%s %s", session->close_cause, session->close_reason);
      health_record(session->peer, "transport", 1, 0, context);
   }
   session->closing = true;

   if (session->transport) {
      rr_mesh_wss_abort(session->transport, reason);
   }
}

void fail(struct link_session *session, const char *reason) {
   fail_cause(session, "protocol-or-policy", reason);
}

/* Depth is counted in edges beyond the configured direct peer: peer=0. */
static void health_window(struct link_peer *peer) {
   if (!peer) {
      return;
   }
   long long now = mono_ms();

   if (!peer->health_window_ms || now - peer->health_window_ms > 300000) {
      peer->health_window_ms = now;
      peer->health_flaps = peer->health_auth_errors = 0;
   }
}

static void health_record(struct link_peer *peer, const char *category, unsigned severity, double value, const char *reason) {
#ifdef USE_SQLITE

   if (!peer || !masterdb) {
      return;
   }
   const struct link_session *session = peer->session;
   long long now = mono_ms();
   long long uptime = session && session->established_at ? now - session->established_at : 0;
   long long age = session && session->last_seen ? now - session->last_seen : 0;
   char context[1024], rtt_text[48];

   if (peer->health_rtt_ms > 0) {
      snprintf(rtt_text, sizeof(rtt_text), "%lldms", peer->health_rtt_ms);
   } else {
      snprintf(rtt_text, sizeof(rtt_text), "unknown");
   }
   /* Do not store peer URLs, passwords, SASL credentials or raw wire data in SQL history. Last RTT of zero denotes unavailable, not zero latency. */
   snprintf(context, sizeof(context),
            "peer=%s uuid=%s direction=%s status=%s uptime=%llds last-rx=%llds-ago "
            "rtt=%s disconnects-5m=%u auth-errors-5m=%u: %.360s",
            peer->site[0] ? peer->site : "unknown",
            peer->node[0]                 ? peer->node
            : session && session->node[0] ? session->node
                                          : "unknown",
            session ? (session->outbound ? "outbound" : "inbound") : "unknown", session && session->established ? "connected" : "handshake/offline",
            uptime > 0 ? uptime / 1000 : 0, age > 0 ? age / 1000 : 0, rtt_text, peer->health_flaps, peer->health_auth_errors, reason ? reason : "no details");
   const char *cause = "unknown";

   if (!strcmp(category, "link")) {
      if (severity == 0) {
         cause = "connected";
      } else {
         cause = session && session->close_cause ? session->close_cause : "transport-closed-unknown";
      }
   } else if (!strcmp(category, "transport")) {
      const char *start = reason ? strstr(reason, "cause=") : NULL;

      if (start) {
         start += 6;
         static const char *const known[] = {
            "handshake-timeout", "heartbeat-timeout", "http-upgrade-rejected", "transport-error", "administrative-close", "protocol-or-policy", NULL};

         for (unsigned i = 0; known[i]; ++i) {
            if (!strncmp(start, known[i], strlen(known[i])) && (start[strlen(known[i])] == ' ' || !start[strlen(known[i])])) {
               cause = known[i];
               break;
            }
         }
      }
   } else if (!strcmp(category, "auth")) {
      cause = "authentication-rejected";
   } else if (!strcmp(category, "latency")) {
      cause = severity ? "latency-degraded" : "latency-recovered";
   }
   db_cluster_health_record(masterdb, links.node, peer->node[0] ? peer->node : peer->site, category, severity, value, cause, context);
#else
   (void)peer;
   (void)category;
   (void)severity;
   (void)value;
   (void)reason;
#endif
}

void rrserver_links_health_foreach(rr_link_health_fn emit, void *context) {
   if (!emit) {
      return;
   }

   const long long now = mono_ms();

   for (size_t i = 0; i < links.peer_count; ++i) {
      struct link_peer *peer = &links.peers[i];
      long long sum = 0, maximum = 0;
      bool window_active = peer->health_window_ms && now >= peer->health_window_ms &&
                           now - peer->health_window_ms <= 300000;
      unsigned flaps = window_active ? peer->health_flaps : 0;
      unsigned auth_errors = window_active ? peer->health_auth_errors : 0;

      for (unsigned j = 0; j < peer->rtt_count; ++j) {
         sum += peer->rtt_ring[j];

         if (peer->rtt_ring[j] > maximum) {
            maximum = peer->rtt_ring[j];
         }
      }

      /* Health inventory is a read-only snapshot. Expired window counters
       * appear as zero without resetting the event owner's accounting. */
      emit(*peer->node ? peer->node : peer->site, peer->site, peer->session && peer->session->established, flaps, auth_errors,
           peer->health_rtt_ms, peer->rtt_count ? sum / peer->rtt_count : 0, maximum, peer->rtt_count, peer->rtt_high_streak, peer->rtt_degraded, context);
   }
}

void rrserver_links_cause_counts(const char *subject, char *out, size_t capacity) {
   if (!out || !capacity) {
      return;
   }
   out[0] = 0;
#ifdef USE_SQLITE

   if (masterdb) {
      db_cluster_health_cause_counts(masterdb, links.node, subject, out, capacity);
   }
#else
   (void)subject;
#endif
}

void rrserver_links_recent_events(const char *subject, char *out, size_t capacity) {
   if (!out || !capacity) {
      return;
   }
   out[0] = 0;
#ifdef USE_SQLITE

   if (masterdb && subject) {
      db_cluster_health_recent(masterdb, links.node, subject, out, capacity);
   }
#else
   (void)subject;
#endif
}

static bool site_permitted(const struct link_peer *peer, const char *site) {
   if (!peer->allowed_sites || !*peer->allowed_sites) {
      return true;
   }
   const char *p = peer->allowed_sites;
   size_t length = strlen(site);

   while (*p) {
      while (*p && (strchr(", \t\r\n", *p) != NULL)) {
         p++;
      }
      const char *start = p;
      while (*p && (strchr(", \t\r\n", *p) == NULL)) {
         p++;
      }

      if ((size_t)(p - start) == length && !strncmp(start, site, length)) {
         return true;
      }
   }
   return false;
}

static void topology_reject(struct link_session *session, const char *why) {
   if (session->peer) {
      session->peer->policy_blocked = true;
      Log(LOG_WARN, "link", "Peer %s blocked from automatic reconnect after topology violation; use /link open to retry", session->peer->site);
   }
   fail(session, why);
}

static bool snapshot_policy(const struct link_peer *peer, const rr_link_node_t *nodes, size_t count, const char *root) {
   if (peer->leaf_only && count != 1) {
      return false;
   }

   for (size_t i = 0; i < count; i++) {
      if (!strcmp(nodes[i].server, root)) {
         continue;
      }

      if (!site_permitted(peer, nodes[i].site)) {
         return false;
      }
      const char *parent = nodes[i].parent;
      unsigned depth = 0;
      while (parent && depth <= count) {
         depth++;

         if (!strcmp(parent, root)) {
            break;
         }
         const char *next = NULL;

         for (size_t j = 0; j < count; j++) {
            if (!strcmp(nodes[j].server, parent)) {
               next = nodes[j].parent;
               break;
            }
         }

         parent = next;
      }

      if (!parent || depth > count || (peer->max_depth && depth > peer->max_depth)) {
         return false;
      }
   }

   return true;
}

static bool introduction_policy(const struct link_session *session, const char *site, const char *parent) {
   if (session->peer->leaf_only || !site_permitted(session->peer, site)) {
      return false;
   }
   unsigned depth = 1;
   const char *current = parent;
   size_t limit = rr_link_tree_count(links.tree);
   while (current && strcmp(current, session->node) && depth <= limit) {
      rr_link_node_t node;
      bool found = false;

      for (size_t i = 0; i < limit; i++) {
         if (rr_link_tree_node(links.tree, i, &node) && !strcmp(node.server, current)) {
            current = node.parent;
            found = true;
            break;
         }
      }

      if (!found) {
         return false;
      }
      depth++;
   }
   return current && depth <= limit + 1 && (!session->peer->max_depth || depth <= session->peer->max_depth);
}

/* Keep wire messages in FIFO order across short WebSocket backpressure. Never drop/control-reorder a mesh frame or declare a link dead merely because wslay has
 * 256 messages waiting to be written. */
static bool defer_message(struct link_session *session, char *wire, size_t length, const char *op) {
   if (!session->deferred_messages) {
      session->deferred_messages = g_queue_new();
   }

   if (!session->deferred_messages || length > MAX_DEFERRED_QUEUE - MIN(session->deferred_bytes, MAX_DEFERRED_QUEUE) ||
       g_queue_get_length(session->deferred_messages) >= MAX_DEFERRED_FRAMES) {
      char reason[256];
      snprintf(reason, sizeof(reason), "Deferred mesh send queue exhausted: op=%.64s deferred=%zuB frames=%u new=%zuB (limit=%uB/%u frames)", op,
               session->deferred_bytes, session->deferred_messages ? g_queue_get_length(session->deferred_messages) : 0u, length, MAX_DEFERRED_QUEUE,
               MAX_DEFERRED_FRAMES);
      fail_cause(session, "persistent-backpressure", reason);

      return false;
   }

   if (g_queue_is_empty(session->deferred_messages)) {
      session->deferred_since = mono_ms();
   }
   g_queue_push_tail(session->deferred_messages, wire);
   session->deferred_bytes += length;
   long long at = mono_ms();

   if (!session->last_backpressure_log || at - session->last_backpressure_log >= 60000) {
      Log(session->backpressure_warned ? LOG_DEBUG : LOG_WARN, "link.backpressure",
          "Mesh output to %s is backpressured: queued=%zuB frames=%u transport=%zuB op=%.64s; "
          "messages are being deferred to avoid loss",
          session->peer ? session->peer->site : "unknown", session->deferred_bytes, g_queue_get_length(session->deferred_messages),
          rr_mesh_wss_queued(session->transport), op);
      session->last_backpressure_log = at;
      session->backpressure_warned = true;
   }

   return true;
}

static void drain_deferred(struct link_session *session) {
   if (!session->deferred_messages || session_closing(session) || !session->transport) {
      return;
   }
   unsigned sent = 0;
   while (!g_queue_is_empty(session->deferred_messages) && sent < 128) {
      char *wire = g_queue_peek_head(session->deferred_messages);
      size_t length = strlen(wire);
      int result = rr_transport_send_message(session->transport, wire, length);

      if (result == RR_TRANSPORT_BACKPRESSURE) {
         break;
      }

      if (result != RR_TRANSPORT_OK) {
         fail_cause(session, "transport-send-failure", "Deferred mesh send failed while draining output");

         return;
      }
      g_queue_pop_head(session->deferred_messages);
      session->deferred_bytes -= length;
      free(wire);
      ++sent;
   }

   if (g_queue_is_empty(session->deferred_messages) && session->deferred_since) {
      Log(LOG_INFO, "link.backpressure", "Mesh output recovered for %s: deferred queue drained in %lldms", session->peer ? session->peer->site : "unknown",
          mono_ms() - session->deferred_since);
      session->deferred_since = 0;
      session->last_backpressure_log = 0;
      session->backpressure_warned = false;
   }
}

static bool send_message(struct link_session *session, dict *d) {
   const char *op = dict_get(d, "op", "unknown");
   /* Mutable hop budget belongs only to the outer link envelope. Never alter the origin-signed payload or a packet shared across neighbors. */
   dict *packet = dict_clone(d);

   if (!packet) {
      return false;
   }
   const char *existing = dict_get(packet, "ttl", NULL);

   if (!existing) {
      int def = cfg_get_int("mesh.default-ttl", 10);

      if (def < 1) {
         def = 1;
      }

      if (def > 255) {
         def = 255;
      }
      char ttl_text[4];
      snprintf(ttl_text, sizeof(ttl_text), "%d", def);
      dict_add(packet, "ttl", ttl_text);
   } else if (!strcmp(existing, "0")) {
      Log(LOG_DEBUG, "mesh.ttl", "Dropped forwarding of expired mesh packet op=%s", op);
      dict_free(packet);

      return false;
   }
   char *wire = rr_link_wire_encode(packet);
   dict_free(packet);

   if (!wire) {
      char reason[256];
      snprintf(reason, sizeof(reason), "Cannot encode %.96s message (invalid fields or wire size limit); check link protocol compatibility", op);
      fail(session, reason);

      return false;
   }

   if (session_closing(session)) {
      free(wire);

      return false;
   }
   size_t length = strlen(wire);

   /* Any pending older message goes first, even if wslay is currently writable again. This avoids reordering catalog/control envelopes. */
   if (session->deferred_messages && !g_queue_is_empty(session->deferred_messages)) {
      if (defer_message(session, wire, length, op)) {
         return true;
      }
      free(wire);

      return false;
   }
   int result = rr_transport_send_message(session->transport, wire, length);

   if (result == RR_TRANSPORT_BACKPRESSURE) {
      if (defer_message(session, wire, length, op)) {
         return true;
      }
   } else if (result != RR_TRANSPORT_OK) {
      char reason[256];
      snprintf(reason, sizeof(reason), "Native mesh transport send failed: op=%.64s status=%d queued=%zuB", op, result, rr_mesh_wss_queued(session->transport));
      fail_cause(session, "transport-send-failure", reason);
   }
   free(wire);

   return result == RR_TRANSPORT_OK;
}

static dict *message(const char *op) {
   dict *d = dict_new();

   if (d) {
      dict_add(d, "op", op);
   }

   return d;
}

const char *rrserver_links_node(void) {
   return links.node;
}

const char *rrserver_links_site_name(const char *node) {
   if (!node || !*node) {
      return NULL;
   }

   if (!strcmp(node, links.node)) {
      return links.site;
   }

   if (!links.tree) {
      return NULL;
   }
   rr_link_node_t entry;

   for (size_t i = 0; rr_link_tree_node(links.tree, i, &entry); ++i) {
      if (!strcmp(entry.server, node)) {
         return entry.site;
      }
   }

   return NULL;
}

const char *rrserver_links_route(const char *node) {
   return rr_link_tree_route(links.tree, node);
}

/* Format node identity using the authenticated topology, including nodes learned through introductions. Fall back to configured peer names before
 * establishment; unknown UUIDs remain legible and unambiguous. */
/* Preserve recently learned site names after a subtree is removed from the live topology; withdrawal notifications are emitted after removal. */
static GHashTable *link_site_history;
static void remember_site(const char *node, const char *site) {
   if (!node || !*node || !site || !*site) {
      return;
   }

   if (!link_site_history) {
      link_site_history = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   g_hash_table_replace(link_site_history, g_strdup(node), g_strdup(site));
}

/* Snapshot all identities before pruning: a withdrawal may remove an entire subtree and the subsequent relay.catalog/relay.health listeners still need names
 * for nodes that are no longer routable. */
static void remember_topology_sites(void) {
   if (!links.tree) {
      return;
   }
   rr_link_node_t node;

   for (size_t i = 0; rr_link_tree_node(links.tree, i, &node); ++i) {
      remember_site(node.server, node.site);
   }
}

const char *rrserver_links_format_node(const char *node, char *buffer, size_t capacity) {
   if (!buffer || !capacity) {
      return "";
   }

   if (!node || !*node) {
      snprintf(buffer, capacity, "unknown");

      return buffer;
   }
   const char *site = NULL;

   if (links.tree) {
      rr_link_node_t peer;

      for (size_t i = 0; rr_link_tree_node(links.tree, i, &peer); i++) {
         if (!strcmp(peer.server, node)) {
            site = peer.site;
            break;
         }
      }
   }

   if ((!site || !*site) && !strcmp(node, links.node)) {
      site = links.site;
   }

   if (!site || !*site) {
      for (size_t i = 0; i < links.peer_count; i++) {
         if (!strcmp(node, links.peers[i].node)) {
            site = links.peers[i].site;
            break;
         }
      }
   }

   if (site && *site) {
      remember_site(node, site);
   }

   if ((!site || !*site) && link_site_history) {
      site = g_hash_table_lookup(link_site_history, node);
   }

   if (site && *site) {
      snprintf(buffer, capacity, "%s [%s]", site, node);
   } else {
      snprintf(buffer, capacity, "%s", node);
   }

   return buffer;
}

bool rrserver_links_send(const char *node, dict *d) {
   const char *next = rrserver_links_route(node);

   if (!next) {
      return false;
   }

   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (s->established && !strcmp(s->node, next)) {
         return send_message(s, d);
      }
   }

   return false;
}

void rrserver_links_broadcast(dict *d) {
   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (s->established && !session_closing(s)) {
         send_message(s, d);
      }
   }
}

void rrserver_links_each_neighbor(rr_link_neighbor_fn cb, void *context) {
   if (!cb) {
      return;
   }

   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (s->established && !session_closing(s)) {
         cb(s->node, context);
      }
   }
}

void rrserver_links_depart_revoked(const char *uuid, const char *ingress) {
   if (!uuid || !g_uuid_string_is_valid(uuid)) {
      return;
   }
   bool direct = false;

   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (!s->established || strcmp(s->node, uuid) || session_closing(s)) {
         continue;
      }
      direct = true;
      /* Let the WebSocket deliver revocation ACKs and a graceful close. The regular close_session() performs link.withdraw and downstream resource removal.
       * Never forge a withdraw from the remote node. */
      dict *goodbye = message("link.goodbye");

      if (goodbye) {
         dict_add(goodbye, "node", links.node);
         send_message(s, goodbye);
         dict_free(goodbye);
      }
      s->revocation_depart_after = mono_ms() + 300;
      s->revocation_depart_deadline = mono_ms() + 2000;

      if (s->peer) {
         s->peer->manually_closed = true;
      }
   }

   if (!direct) {
      /* A revoked descendant can sit behind a healthy intermediary. Withdraw only that branch, preserving independently authenticated neighbors. */
      const char *via = rrserver_links_route(uuid);

      if (via && links.tree) {
         remember_topology_sites();

         if (rr_link_tree_remove(links.tree, via, uuid)) {
            links.generation++;
            dict *withdrawal = message("link.withdraw");

            if (withdrawal) {
               dict_add(withdrawal, "node", uuid);
               /* Never send this withdraw back toward the branch we just invalidated: that branch would see a forged ancestry claim and disconnect the healthy
                * intermediary. */
               struct link_session *exclude = NULL;

               for (struct link_session *peer = links.sessions; peer; peer = peer->next) {
                  if (ingress && !strcmp(peer->node, ingress)) {
                     exclude = peer;
                     break;
                  }
               }

               broadcast(exclude, withdrawal);
               dict_free(withdrawal);
            }
            event_emit("server.link.lost", NULL, uuid);
            Log(LOG_AUDIT, "mesh.identity", "Withdrew revoked remote node %s from route via %s", uuid, via);
         }
      }
   }
}

void send_hello(struct link_session *session) {
   dict *d = message("link.hello");

   if (!d) {
      fail(session, "Out of memory");

      return;
   }
   dict_add(d, "node", links.node);
   dict_add(d, "domain", links.domain);
   dict_add(d, "site", links.site);
   /* Keep the initial handshake compatible with deployed wire decoders. Clock sampling must be negotiated after the base handshake. */
   dict_add(d, "password", session->peer->password);
   send_message(session, d);
   dict_free(d);
}

static void send_identity(struct link_session *session) {
   if (!session->auth.verified || !session->hello) {
      fail(session, "Live identity proof required");

      return;
   }
   session->identity_sent = session->identity_seen = true;
   send_snapshot(session);
}

static void broadcast(struct link_session *exclude, dict *d) {
   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (s != exclude && s->established && !session_closing(s)) {
         send_message(s, d);
      }
   }
}

/* Snapshot names are hex encoded because topology entries use spaces as separators. */
static void encode_site(const char *site, char *out) {
   static const char hex[] = "0123456789abcdef";
   while (*site) {
      unsigned char c = (unsigned char)*site++;
      *out++ = hex[c >> 4];
      *out++ = hex[c & 15];
   }
   *out = 0;
}

static bool decode_site(const char *hex, char *out, size_t capacity) {
   size_t n = strlen(hex);

   if (!n || (n & 1) || n / 2 >= capacity) {
      return false;
   }

   for (size_t i = 0; i < n; i += 2) {
      unsigned char a = (unsigned char)hex[i], b = (unsigned char)hex[i + 1];
      int hi = a >= '0' && a <= '9' ? a - '0' : a >= 'a' && a <= 'f' ? a - 'a' + 10 : -1;
      int lo = b >= '0' && b <= '9' ? b - '0' : b >= 'a' && b <= 'f' ? b - 'a' + 10 : -1;

      if (hi < 0 || lo < 0 || !((hi << 4) | lo)) {
         return false;
      }
      out[i / 2] = (char)((hi << 4) | lo);
   }

   out[n / 2] = 0;

   return true;
}

static void send_snapshot(struct link_session *session) {
   size_t capacity = rr_link_tree_count(links.tree) * 332 + 1;
   char *nodes = calloc(1, capacity);

   if (!nodes) {
      fail(session, "Out of memory");

      return;
   }
   rr_link_node_t node;

   for (size_t i = 0; rr_link_tree_node(links.tree, i, &node); i++) {
      size_t n = strlen(nodes);
      char encoded[256];
      encode_site(node.site, encoded);
      int added = snprintf(nodes + n, capacity - n, "%s%s,%s,%s", i ? " " : "", node.server, node.parent ? node.parent : "-", encoded);

      if (added < 0 || (size_t)added >= capacity - n) {
         free(nodes);
         fail(session, "Topology snapshot too large");

         return;
      }
   }

   dict *d = message("link.snapshot");

   if (!d) {
      free(nodes);
      fail(session, "Out of memory");

      return;
   }
   dict_add(d, "nodes", nodes);
   session->generation = links.generation;
   send_message(session, d);
   dict_free(d);
   free(nodes);
}

static void announce_node(struct link_session *exclude, const char *id, const char *parent, const char *site) {
   dict *d = message("link.introduce");

   if (!d) {
      return;
   }
   dict_add(d, "node", id);
   dict_add(d, "parent", parent);
   dict_add(d, "site", site);
   broadcast(exclude, d);
   dict_free(d);
}

static void establish(struct link_session *session) {
   if (!session->identity_seen || !session->snapshot || !session->ready || session->established) {
      return;
   }
   session->established = true;
   session->established_at = mono_ms();

   /* No mesh forwarding yet: record only fully admitted direct neighbors. */
   if (links.mesh && !rr_mesh_edge(links.mesh, links.node, session->node, 1)) {
      Log(LOG_WARN, "mesh", "Cannot record authenticated direct edge to %s", session->node);
   }

   if (session->peer) {
      health_record(session->peer, "link", 0, 1, "connected");
   }

   /* List only sites behind the newly linked peer; the peer is named separately, and is already included in the remote node count. */
   GString *downstream = g_string_new(NULL);
   rr_link_node_t remote;
   size_t total = rr_link_tree_count(links.tree);

   for (size_t i = 1; rr_link_tree_node(links.tree, i, &remote); ++i) {
      const char *route = rr_link_tree_route(links.tree, remote.server);

      if (!route || strcmp(route, session->node) || !strcmp(remote.server, session->node)) {
         continue;
      }

      if (downstream->len) {
         g_string_append(downstream, ", ");
      }
      g_string_append(downstream, remote.site);
   }

   Log(LOG_INFO, "link", "Linked to %s [%s]; now %zu nodes (%zu remote; behind %s: %s)", session->peer->site, session->node, total, total ? total - 1 : 0,
       session->peer->site, downstream->len ? downstream->str : "none");
   g_string_free(downstream, TRUE);
   /* Publish this component in parent-before-child order. */
   bool sent[256] = {false};

   for (size_t pass = 0; pass < rr_link_tree_count(links.tree); pass++) {
      rr_link_node_t node;

      for (size_t i = 1; rr_link_tree_node(links.tree, i, &node); i++) {
         const char *route = rr_link_tree_route(links.tree, node.server);

         if (sent[i] || !route || strcmp(route, session->node)) {
            continue;
         }
         const char *parent_route = rr_link_tree_route(links.tree, node.parent);
         bool parent_known = !parent_route || strcmp(parent_route, session->node);

         if (!parent_known) {
            rr_link_node_t parent;

            for (size_t j = 1; rr_link_tree_node(links.tree, j, &parent); j++) {
               if (!strcmp(parent.server, node.parent) && sent[j]) {
                  parent_known = true;
               }
            }
         }

         if (parent_known) {
            announce_node(session, node.server, node.parent, node.site);
            sent[i] = true;
         }
      }
   }

   /* All linked servers must support the post-handshake capability exchange. */
   {
      dict *caps = message("link.capabilities");

      if (caps) {
         dict_add(caps, "version", "2.1");
         dict_add(caps, "features", "rig.menu,object.model,relay.files,hostlog.stream,identity.spki-binding-v1");
         send_message(session, caps);
         dict_free(caps);
      }
   }
   event_emit("server.link.ready", NULL, session->node);
}

static void handle_hello(struct link_session *session, dict *d) {
   const char *site = dict_get(d, "site", ""), *node = dict_get(d, "node", "");
   const char *domain = dict_get(d, "domain", "");

   if (g_ascii_strcasecmp(domain, links.domain)) {
      fail(session, "Peer belongs to a different domain or omitted its domain name");

      return;
   }

   if (session->hello || !rr_object_uuid_valid(node) || !strcmp(node, links.node) || strlen(site) >= 128 || !strcmp(site, links.site)) {
      fail(session, "Invalid station name or UUID in link hello");

      return;
   }
   struct link_peer *peer = session->peer;

   if (!peer) {
      for (size_t i = 0; i < links.peer_count; i++) {
         if (!strcmp(links.peers[i].site, site)) {
            peer = &links.peers[i];
            break;
         }
      }
   }

   bool authenticated = session->auth.verified && !strcmp(session->auth.node, node) && !strcmp(session->auth.site, site);

   if (!peer || !authenticated || strcmp(peer->site, site) || (peer->node[0] && strcmp(peer->node, node))) {
      if (peer) {
         health_window(peer);
         peer->health_auth_errors++;
         health_record(peer, "auth", peer->health_auth_errors >= 5 ? 2 : 1, peer->health_auth_errors, "peer handshake rejected");
      }
      fail(session, "Station name, UUID or shared password does not match the configured peer; check both servers' [peer] settings");

      return;
   }

   /* Authenticated handshake sample. Approximation includes one-way network delay and second-level quantization; never adjust the system clock. */
   const char *clock_text = dict_get(d, "clock.unix", NULL);
   peer->clock_offset_valid = false;

   if (clock_text && *clock_text) {
      char *endptr = NULL;
      long long peer_time = strtoll(clock_text, &endptr, 10);

      if (endptr != clock_text && !*endptr && peer_time > 0) {
         long long offset = peer_time - (long long)time(NULL);
         peer->clock_offset_seconds = offset;
         peer->clock_offset_valid = true;
         Log((offset > 5 || offset < -5) ? LOG_WARN : LOG_INFO, "link",
             "Clock sample from %s [%s]: peer offset approximately %+lld s (one-way handshake estimate); deadline compensation %s, limit %u s", site, node,
             offset, peer->clock_tolerance_seconds ? "enabled" : "disabled", peer->clock_tolerance_seconds);
      }
   }
   char peer_ip[64];
   snprintf(peer_ip, sizeof(peer_ip), "%s", rr_mesh_wss_ip(session->transport));

   if (rrserver_acl_check(peer->enrolled ? "listener:link" : peer->section, peer_ip, NULL, peer->site) != ACL_ALLOW ||
       (!session->outbound && rrserver_acl_check("listener:link", peer_ip, NULL, peer->site) != ACL_ALLOW)) {
      fail(session, "Connection blocked by the access-control rules (ACL); check the peer and link-listener permissions");

      return;
   }

   if (peer->manually_closed) {
      fail(session, "Peer is administratively closed");

      return;
   }
   struct link_session *old = peer->session;

   if (old && old != session && !session_closing(old)) {
      if (old->established) {
         fail(session, "Peer already linked");

         return;
      }
      /* Only simultaneous attempts need a tie-break. Prefer the socket whose initiating server UUID is smaller, consistently at both endpoints. */
      bool prefer_outbound = strcmp(links.node, node) < 0;

      if (old->outbound == prefer_outbound || session->outbound != prefer_outbound) {
         fail(session, "Duplicate pending link");

         return;
      }
      fail(old, "Superseded simultaneous link");
   }

   /* Never export an uncommitted admission in another peer's snapshot. Serialize local admissions; established upstream deltas still invalidate the generation
    * check and cause a clean retry. */
   for (struct link_session *s = links.sessions; s; s = s->next) {
      if (s != session && !s->established && (s->admitted || (s->hello && !session_closing(s)))) {
         fail(session, "Another server is joining the network; this link will retry after the current join completes");

         return;
      }
   }

   peer->session = session;
   session->peer = peer;
   strcpy(session->node, node);
   session->hello = true;

   if (!session_tls(session)) {
      fail(session, "Unencrypted server link rejected");

      return;
   }

   if (!session->outbound) {
      send_hello(session);
   }
   send_identity(session);
}

static void handle_snapshot(struct link_session *session, dict *d) {
   if (!session->hello || !session->identity_seen || session->snapshot || session->generation != links.generation) {
      fail(session, "Server list changed during connection setup; reconnect to obtain an updated list");

      return;
   }
   char *copy = strdup(dict_get(d, "nodes", "")), *save = NULL;
   rr_link_node_t nodes[256];
   char sites[256][128];
   size_t count = 0;

   if (!copy) {
      fail(session, "Out of memory");

      return;
   }

   for (char *p = strtok_r(copy, " ", &save); p; p = strtok_r(NULL, " ", &save)) {
      char *comma = strchr(p, ',');
      char *site = comma ? strchr(comma + 1, ',') : NULL;

      if (!comma || !site || count == 256) {
         count = 0;
         break;
      }
      *comma++ = 0;
      *site++ = 0;

      if (!decode_site(site, sites[count], sizeof(sites[count]))) {
         count = 0;
         break;
      }
      nodes[count] = (rr_link_node_t){p, !strcmp(comma, "-") ? NULL : comma, sites[count]};
      count++;
   }

   bool named_peer = false;

   for (size_t i = 0; i < count; i++) {
      if (!strcmp(nodes[i].server, session->node)) {
         named_peer = !strcmp(nodes[i].site, session->peer->site);
         break;
      }
   }

   if (named_peer && !snapshot_policy(session->peer, nodes, count, session->node)) {
      free(copy);
      topology_reject(session, "Peer topology violates leaf-only, allowed-sites or max-depth policy");

      return;
   }

   if (!named_peer || rr_link_tree_attach(links.tree, session->node, nodes, count) != RR_LINK_OK) {
      free(copy);
      fail(session,
           "Invalid server list (missing station name, duplicate server, routing loop or network size limit); check link protocol versions and topology");

      return;
   }
   free(copy);
   links.generation++;
   session->admitted = session->snapshot = true;
   dict *ready = message("link.ready");

   if (!ready) {
      fail(session, "Out of memory");

      return;
   }
   send_message(session, ready);
   dict_free(ready);
   establish(session);
}

void handle_frame(struct link_session *session, const char *data, size_t length) {
   char decode_reason[160];
   dict *d = rr_link_wire_decode_ex(data, length, decode_reason, sizeof(decode_reason));

   if (!d) {
      Log(LOG_WARN, "link", "Rejected link protocol message from %s (%zu bytes): %s", session->peer ? session->peer->site : "unknown server", length,
          decode_reason);

      fail(session, "Invalid link protocol message");

      return;
   }
   /* Every authenticated link frame consumes one hop. A frame with TTL=1 may be delivered locally, but cannot be forwarded again. */
   const char *ttl_text = dict_get(d, "ttl", NULL);

   if (!ttl_text || !*ttl_text) {
      Log(LOG_WARN, "mesh.ttl", "Peer %s sent a packet without mesh TTL", session->node);
      dict_free(d);
      fail(session, "Mesh TTL missing (incompatible peer protocol)");

      return;
   }
   unsigned received_ttl = (unsigned)atoi(ttl_text);

   if (received_ttl < 1 || received_ttl > 255) {
      dict_free(d);
      fail(session, "Invalid mesh TTL");

      return;
   }
   unsigned remaining_ttl = received_ttl - 1;
   char ttl_next[4];
   snprintf(ttl_next, sizeof(ttl_next), "%u", remaining_ttl);
   dict_add(d, "ttl", ttl_next);
   int configured_warning = cfg_get_int("mesh.warn-ttl", 5);
   unsigned warn_at = configured_warning <= 0 ? 0 : (configured_warning > 255 ? 255u : (unsigned)configured_warning);

   if (warn_at && remaining_ttl <= warn_at) {
      Log(LOG_DEBUG, "mesh.ttl", "Mesh packet near hop limit: op=%s sender=%s remaining=%u warn-at=%u", dict_get(d, "op", ""), dict_get(d, "node", ""),
          remaining_ttl, warn_at);
   }
   const char *op = dict_get(d, "op", "");

   if (!strcmp(op, "link.hello")) {
      handle_hello(session, d);

   } else if (!strcmp(op, "link.snapshot")) {
      handle_snapshot(session, d);
   } else if (!strcmp(op, "link.ready") && session->hello && !session->ready) {
      if (!session->snapshot || links.generation != session->generation + 1) {
         fail(session, "Topology changed during admission; retry");
      } else {
         session->ready = true;
         establish(session);
      }
   } else if (session->established && !strcmp(op, "link.capabilities")) {
      const char *version = dict_get(d, "version", "");
      const char *features = dict_get(d, "features", "");

      if (version[0] != '2' || version[1] != '.') {
         Log(LOG_WARN, "link", "Peer %s [%s] advertises incompatible link protocol version %s; upgrade may be required", session->peer->site, session->node,
             version);
      } else {
         Log(LOG_INFO, "link", "Peer %s [%s] protocol %s capabilities: %s", session->peer->site, session->node, version, features);

         if (!rr_wire_feature_has(features, "identity.spki-binding-v1")) {
            fail(session, "Peer lacks mandatory signed TLS identity capability; upgrade all linked servers");
         } else {
            /* Identity proof already exchanged before topology admission.
             * Keep optional direct-neighbor capabilities distinct from
             * the mandatory identity baseline. */
            session->capabilities = (rr_wire_feature_has(features, "rig.menu") ? 1u : 0u) |
                                    (rr_wire_feature_has(features, "object.model") ? 2u : 0u) |
                                    (rr_wire_feature_has(features, "relay.files") ? 4u : 0u) |
                                    (rr_wire_feature_has(features, "hostlog.stream") ? 8u : 0u);
         }
      }
   } else if (session->established && !strcmp(op, "link.introduce")) {
      const char *node = dict_get(d, "node", ""), *parent = dict_get(d, "parent", "");
      const char *site = dict_get(d, "site", "");

      if (!introduction_policy(session, site, parent)) {
         topology_reject(session, "Introduced server violates leaf-only, allowed-sites or max-depth policy");
      } else if (rr_link_tree_add(links.tree, session->node, node, parent, site) != RR_LINK_OK) {
         fail(session, "Invalid server introduction (duplicate UUID, missing station name or incorrect network path)");
      } else {
         remember_site(node, site);
         links.generation++;
         broadcast(session, d);
         Log(LOG_INFO, "link", "Introduced server %s [%s] via %s [%s], servers %zu", site, node, session->peer->site, session->node,
             rr_link_tree_count(links.tree));
      }
   } else if (session->established && !strcmp(op, "link.goodbye")) {
      if (strcmp(dict_get(d, "node", ""), session->node)) {
         fail(session, "Unauthenticated link.goodbye origin");
      } else {
         session->close_cause = "peer-graceful-shutdown";
         snprintf(session->close_reason, sizeof(session->close_reason), "Received authenticated peer goodbye");
         session->closing = true;
         rr_transport_close(session->transport);
      }
   } else if (session->established && !strcmp(op, "link.withdraw")) {
      const char *node = dict_get(d, "node", "");

      if (!strcmp(node, session->node)) {
         fail(session, "Peer sent an invalid withdrawal of its own server; closing the link");
      } else if ((remember_topology_sites(), !rr_link_tree_remove(links.tree, session->node, node))) {
         fail(session, "Server withdrawal does not belong to this peer's network branch");
      } else {
         links.generation++;
         broadcast(session, d);
         event_emit("server.link.lost", NULL, node);
      }
   } else if (session->established && !strcmp(op, "link.application")) {
      const char *origin = dict_get(d, "node", ""), *route = rrserver_links_route(origin);
      const char *kind = dict_get(d, "kind", "");
      /* All resource/state/control traffic must carry the *claimed sender's*
       * signature. Relay transport identity alone cannot authorize spoofing another node. Catalog sync delimiters are generated by, and must name, the directly
       * authenticated neighbor. */
      bool sync_marker = !strcmp(kind, "catalog-begin") || !strcmp(kind, "catalog-end") || !strcmp(kind, "catalog-ack");

      if (sync_marker && strcmp(origin, session->node)) {
         rr_mesh_verify_record(session->node, RR_MESH_VERIFY_BAD_ROUTE);
         Log(LOG_WARN, "mesh.identity", "Discarded mesh sync control claiming sender %s via %s", origin, session->node);
         dict_free(d);

         return;
      }

      if (!sync_marker) {
         dict *signed_data = json2dict(dict_get(d, "payload", ""));
         bool has_signature = signed_data && *dict_get(signed_data, "identity.signature", "");
         bool match = signed_data && !strcmp(dict_get(signed_data, "identity.owner", ""), origin) &&
                      !g_ascii_strcasecmp(dict_get(signed_data, "identity.domain", ""), links.domain) && rr_identity_verify_catalog(signed_data);
         /* For live commands, merely verifying a packet-supplied Ed25519 key is not sufficient: the key must be enrolled/pinned for claimed UUID. Catalog
          * discovery/revocation have their own admission paths. */
         bool control = !strcmp(kind, "request") || !strcmp(kind, "reply") || !strcmp(kind, "subscribe") || !strcmp(kind, "unsubscribe") ||
                        !strcmp(kind, "state") || !strcmp(kind, "close") || !strcmp(kind, "identity-revocation-ack");
         bool trusted = true;

         if (match && control) {
#ifdef USE_SQLITE
            trusted = rr_identity_known_signer(masterdb, links.domain, origin, dict_get(signed_data, "identity.public-key", ""));
#else
            trusted = false;
#endif
         }
         dict_free(signed_data);

         if (!match || !trusted) {
            rr_mesh_verify_record(session->node, !has_signature ? RR_MESH_VERIFY_UNSIGNED : !match ? RR_MESH_VERIFY_INVALID : RR_MESH_VERIFY_UNTRUSTED);
            Log(LOG_WARN, "mesh.identity", "Discarded mesh packet: %s for claimed sender %s via %s (kind=%s)",
                !has_signature ? "unsigned"
                : !match       ? "invalid signature/owner"
                               : "untrusted signer",
                origin, session->node, kind);
            dict_free(d);

            return;
         }
      }

      /* Provenance invariant for the authenticated tree transport:
       * the ingress peer MUST be the currently known next hop toward the claimed originating node. This is checked on EVERY transit hop, before
       * relay/application parsing (including remote-admin).
       *
       * Future mesh routing must replace this tree-path assertion with a mesh-aware origin/route validation, NOT remove origin validation. The origin station
       * vouches for its authenticated username; a transit peer cannot substitute a user from a different branch. */
      const bool revocation = !strcmp(dict_get(d, "kind", ""), "identity-revocation");

      if ((!route || strcmp(route, session->node)) && !revocation) {
         char peer_label[192], origin_label[192], route_label[192];
         Log(LOG_WARN, "link", "Origin mismatch: peer=%s claimed-origin=%s expected-ingress=%s",
             rrserver_links_format_node(session->node, peer_label, sizeof(peer_label)), rrserver_links_format_node(origin, origin_label, sizeof(origin_label)),
             route ? rrserver_links_format_node(route, route_label, sizeof(route_label)) : "(unreachable)");
         rr_mesh_verify_record(session->node, RR_MESH_VERIFY_BAD_ROUTE);
         fail(session, "Message claims to originate from a server outside this peer's network branch");
      } else {
         if (!sync_marker) {
            rr_mesh_verify_record(session->node, RR_MESH_VERIFY_VALID);
         }
         dict_add(d, "_ingress", session->node);
         event_emit_dict("server.link.application", NULL, d);
      }
   } else {
      fail(session, "Unexpected link operation");
   }
   dict_free(d);
}

struct link_session *new_session(void) {
   if (links.session_count == MAX_SESSIONS) {
      return NULL;
   }
   struct link_session *session = calloc(1, sizeof(*session));

   if (session) {
      session->started = session->last_ping = session->last_seen = mono_ms();
      session->next = links.sessions;
      links.sessions = session;
      links.session_count++;
   }

   return session;
}

void close_session(struct link_session *session) {
   if (session->established && links.mesh) {
      rr_mesh_remove_edge(links.mesh, links.node, session->node);
   }

   bool planned_peer_shutdown = session->close_cause && !strcmp(session->close_cause, "peer-graceful-shutdown");

   if (session->established && session->peer && planned_peer_shutdown && !links.stopping) {
      Log(LOG_INFO, "link", "Peer %s [%s] completed graceful WebSocket shutdown; withdrawing its topology without counting a transport fault",
          session->peer->site, session->node);
   }

   if (session->established && session->peer && !links.stopping && !session->peer->manually_closed && !planned_peer_shutdown) {
      health_window(session->peer);
      session->peer->health_flaps++;
      long long now = mono_ms();
      long long connected_ms = session->established_at ? now - session->established_at : 0;
      long long silent_ms = session->last_seen ? now - session->last_seen : 0;
      char reason[512];
      snprintf(reason, sizeof(reason),
               "cause=%s unexpected disconnect: peer=%s node=%s direction=%s connected=%llds "
               "last-message=%llds ago reason=%s",
               session->close_cause ? session->close_cause : "transport-closed-unknown", session->peer->site, *session->node ? session->node : "unknown",
               session->outbound ? "outbound" : "inbound", connected_ms > 0 ? connected_ms / 1000 : 0, silent_ms > 0 ? silent_ms / 1000 : 0,
               *session->close_reason ? session->close_reason : "remote close or transport termination (no reason provided)");
      health_record(session->peer, "link", session->peer->health_flaps >= 3 ? 2 : 1, session->peer->health_flaps, reason);
      session->peer->health_rtt_ms = 0;
   }

   if (session->admitted) {
      remember_topology_sites();
      rr_link_tree_remove(links.tree, session->node, session->node);
      links.generation++;

      if (session->established) {
         dict *d = message("link.withdraw");

         if (d) {
            dict_add(d, "node", session->node);
            broadcast(session, d);
            dict_free(d);
         }
         Log(LOG_INFO, "link", "Unlinked site %s [%s], servers %zu", session->peer->site, session->node, rr_link_tree_count(links.tree));
      }
   }

   if (session->peer && session->peer->session == session) {
      session->peer->session = NULL;
      /* Independent random holdoff avoids synchronized reconnect storms after a common network outage. retry-seconds is the maximum, not a fixed delay; never
       * retry in a tight loop. */
      unsigned delay_ms = (unsigned)g_random_int_range(1000, (gint)session->peer->retry_seconds * 1000 + 1);
      session->peer->retry_at = mono_ms() + delay_ms;

      if (!links.stopping) {
         const struct link_peer *peer = session->peer;

         if (peer->manually_closed || peer->policy_blocked) {
            Log(LOG_WARN, "link", "Peer %s [%s] reconnect suppressed: manual-close=%s topology-blocked=%s autoconnect=%s url-configured=%s; %s", peer->site,
                peer->section, peer->manually_closed ? "yes" : "no", peer->policy_blocked ? "yes" : "no", peer->autoconnect ? "yes" : "no",
                peer->url[0] ? "yes" : "no", "use /link open to resume");
         } else if (peer->autoconnect && peer->url[0]) {
            Log(LOG_INFO, "link", "Peer %s [%s] disconnected; randomized autoconnect retry in %u s (maximum %u s)", peer->site, peer->section,
                (delay_ms + 999u) / 1000u, peer->retry_seconds);
         }
      }
   }
   event_emit("server.link.lost", NULL, session->node);
   struct link_session **p = &links.sessions;
   while (*p && *p != session) {
      p = &(*p)->next;
   }

   if (*p) {
      *p = session->next;
   }

   if (session->deferred_messages) {
      g_queue_free_full(session->deferred_messages, free);
   }
   free(session);
   links.session_count--;
}

void handle_pong(struct link_session *session) {
   if (!session->ping_pending || !session->peer) {
      return;
   }
   long long rtt = mono_ms() - session->ping_sent;
   session->ping_pending = false;

   if (rtt >= 0 && rtt <= 30000) {
      struct link_peer *peer = session->peer;
      peer->health_rtt_ms = rtt;
      peer->rtt_ring[peer->rtt_next] = rtt;
      peer->rtt_next = (peer->rtt_next + 1) % 30;

      if (peer->rtt_count < 30) {
         peer->rtt_count++;
      }

      if (rtt >= 250) {
         if (peer->rtt_high_streak < 30) {
            peer->rtt_high_streak++;
         }
      } else {
         peer->rtt_high_streak = 0;
      }

      /* Two high samples enter degraded; three clean samples exit. One-off spikes remain in the trend, not as a lasting warning. */
      if (!peer->rtt_degraded && peer->rtt_high_streak >= 2) {
         peer->rtt_degraded = true;
         health_record(peer, "latency", rtt >= 1000 ? 2 : 1, rtt, "link RTT degraded (two consecutive high pings)");
      } else if (peer->rtt_degraded && rtt < 200) {
         /* Recovery after three consecutive healthy responses. */
         if (++peer->rtt_recovery_streak >= 3) {
            peer->rtt_degraded = false;
            peer->rtt_recovery_streak = 0;
            health_record(peer, "latency", 0, rtt, "link RTT recovered");
         }
      } else if (rtt >= 200) {
         peer->rtt_recovery_streak = 0;
      }
   }
}

static bool invalid_peer(const char *section, const char *key, const char *reason) {
   Log(LOG_CRIT, "link", "Invalid [%s] %s: %s", section, key, reason);

   return false;
}

static bool load_peer(const char *section) {
   const char *enabled = peer_value(section, "enabled");

   if (!enabled || !strcasecmp(enabled, "false")) {
      return true;
   }

   if (strcasecmp(enabled, "true")) {
      return invalid_peer(section, "enabled", "must be true or false");
   }

   if (links.peer_count == MAX_PEERS) {
      return invalid_peer(section, "enabled", "configured peer limit exceeded");
   }
   struct link_peer *peer = &links.peers[links.peer_count++];
   snprintf(peer->section, sizeof(peer->section), "%s", section);
   const char *site = peer_value(section, "site.name"), *node = peer_value(section, "node.uuid");

   if (!site || !*site || strlen(site) >= sizeof(peer->site)) {
      return invalid_peer(section, "site.name", "expected remote station name is required (1-127 characters)");
   }

   if (!strcmp(site, links.site)) {
      char reason[256];
      snprintf(reason, sizeof(reason), "must name the remote server; local station.name is %s", links.site);

      return invalid_peer(section, "site.name", reason);
   }
   strcpy(peer->site, site);

   if (node && *node) {
      if (!rr_object_uuid_valid(node)) {
         return invalid_peer(section, "node.uuid", "must be empty or a valid remote server UUID");
      }
      snprintf(peer->node, sizeof(peer->node), "%s", node);
   }

   for (size_t i = 0; i + 1 < links.peer_count; i++) {
      if (!strcmp(links.peers[i].site, site)) {
         return invalid_peer(section, "site.name", "another enabled peer already uses this remote station name");
      }
   }

   const char *url = peer_value(section, "server.url"), *password = peer_value(section, "password"), *autoconnect = peer_value(section, "autoconnect");

   if (password && strlen(password) > 256) {
      return invalid_peer(section, "password", "maximum 256 characters");
   }

   if (url && *url && strncmp(url, "wss://", 6)) {
      return invalid_peer(section, "server.url", "server-to-server links require wss:// (TLS is mandatory)");
   }
   /* Missing trust means pending enrollment, never permission to skip TLS checks. */
   const char *peer_trust = peer_value(section, "tls-trust");
   const char *catalog_key = peer_value(section, "catalog-key");

   if (peer_trust && *peer_trust && catalog_key && *catalog_key) {
      if (strlen(catalog_key) != 44) {
         return invalid_peer(section, "catalog-key", "expected 44-character Ed25519 public key base64");
      }
      char *pin = rr_crypto_cert_spki_sha256(peer_trust);

      if (!pin) {
         return invalid_peer(section, "tls-trust", "cannot read TLS SPKI");
      }
      snprintf(peer->spki, sizeof(peer->spki), "%s", pin);
      free(pin);
      peer->catalog_key = strdup(catalog_key);

      if (!peer->catalog_key) {
         return invalid_peer(section, "tls-trust", "cannot read enrolled certificate");
      }
   } else {
      Log(LOG_INFO, "mesh.identity", "Peer %s is pending enrollment; normal server link will remain disabled", peer->site);
   }
   peer->url = strdup(url ? url : "");
   peer->password = strdup(password ? password : "");

   if (autoconnect && strcasecmp(autoconnect, "true") && strcasecmp(autoconnect, "false")) {
      return invalid_peer(section, "autoconnect", "must be true or false");
   }
   peer->autoconnect = autoconnect && !strcasecmp(autoconnect, "true");
   const char *leaf = peer_value(section, "leaf-only");

   if (leaf && strcasecmp(leaf, "true") && strcasecmp(leaf, "false")) {
      return invalid_peer(section, "leaf-only", "must be true or false");
   }
   peer->leaf_only = leaf && !strcasecmp(leaf, "true");
   const char *allowed = peer_value(section, "allowed-sites");
   peer->allowed_sites = strdup(allowed ? allowed : "");
   const char *max_text = peer_value(section, "max-depth");
   char *max_end = NULL;
   long max_depth = max_text && *max_text ? strtol(max_text, &max_end, 10) : cfg_get_int("links.max-depth", 5);

   if (max_depth < 0 || max_depth > 255 || (max_end && *max_end)) {
      return invalid_peer(section, "max-depth", "must be 0-255 (0 is unlimited)");
   }
   peer->max_depth = peer->leaf_only ? 0 : (unsigned)max_depth;
   const char *retry_text = peer_value(section, "retry-seconds");
   char *retry_end = NULL;
   long retry = retry_text && *retry_text ? strtol(retry_text, &retry_end, 10) : cfg_get_int("links.retry-seconds", 60);

   if (retry < 1 || retry > 3600 || (retry_end && *retry_end)) {
      return invalid_peer(section, "retry-seconds", "must be 1-3600 seconds");
   }
   peer->retry_seconds = (unsigned)retry;
   /* Opt-in on each configured peer, not a global relaxation. */
   const char *clock_limit = peer_value(section, "clock-tolerance-seconds");
   char *clock_end = NULL;
   long clock_secs = clock_limit && *clock_limit ? strtol(clock_limit, &clock_end, 10) : 0;

   if (clock_secs < 0 || clock_secs > 86400 || (clock_end && *clock_end)) {
      return invalid_peer(section, "clock-tolerance-seconds", "must be 0-86400 seconds (24 hours); 0 disables compensation");
   }
   peer->clock_tolerance_seconds = (unsigned)clock_secs;

   if (!peer->url || !peer->password || !peer->allowed_sites) {
      return invalid_peer(section, "credentials", "out of memory while loading peer");
   }

   return true;
}

bool rrserver_links_init(void) {
   memset(&links, 0, sizeof(links));
   int startup_delay = cfg_get_int("links.startup-delay-seconds", 5);

   if (startup_delay < 0 || startup_delay > 300) {
      Log(LOG_CRIT, "link", "links.startup-delay-seconds must be between 0 and 300");

      return false;
   }
   links.autoconnect_after = mono_ms() + (long long)startup_delay * 1000LL;
   const char *node = rr_rig_registry_node(rig.rigs);

   if (!node || !*node) {
      Log(LOG_CRIT, "link", "Cannot initialize mesh links: rig registry has no server UUID; check registry/database initialization");
      return false;
   }
   snprintf(links.node, sizeof(links.node), "%s", node);
   Log(LOG_INFO, "mesh.identity",
       "This server UUID is %s. To join an existing cluster, give this UUID to "
       "a cluster administrator; they must issue /link invite %s on an existing member.",
       links.node, links.node);
   const char *domain = cfg_get("domain");
   size_t domain_len = domain ? strlen(domain) : 0;

   if (!domain_len || domain_len >= sizeof(links.domain)) {
      Log(LOG_CRIT, "link", "domain must be a nonempty name of at most 253 characters");

      return false;
   }

   for (const unsigned char *p = (const unsigned char *)domain; *p; ++p) {
      if (!(g_ascii_isalnum(*p) || *p == '.' || *p == '-' || *p == '_')) {
         Log(LOG_CRIT, "link", "domain must contain only ASCII letters, digits, dots, hyphens or underscores");

         return false;
      }
   }

   for (size_t i = 0; i < domain_len; ++i) {
      links.domain[i] = g_ascii_tolower(domain[i]);
   }

   links.domain[domain_len] = '\0';

   /* --revoke-certs intentionally locks the server until a local rotation. Never silently generate a replacement credential for a revoked host. */
   const char *identity_dir = config_value("path.identity", "/var/lib/rustyrig/identity");
   char *revoked_lock = g_build_filename(identity_dir, "revoked.lock", NULL);
   bool suspended = revoked_lock && g_file_test(revoked_lock, G_FILE_TEST_EXISTS);
   g_free(revoked_lock);

   if (suspended) {
      Log(LOG_CRIT, "mesh.identity", "Server identity has been revoked locally; run rrserver --rotate-certs before restarting");

      return false;
   }

   /* The signing identity is local, durable, and independent of link sessions. */
   if (!rr_identity_init(config_value("path.identity", "/var/lib/rustyrig/identity"))) {
      Log(LOG_CRIT, "link", "Cannot securely load or create server Ed25519 identity");

      return false;
   }
   snprintf(links.site, sizeof(links.site), "%s", config_value("station.name", "rustyrig"));

   if (cfg_get_bool("net.http.tls-auto-generate", true)) {
      const char *cert = cfg_get("net.http.tls-cert");
      const char *key = cfg_get("net.http.tls-key");
      const char *name = cfg_get("station.name");
      /* TLS identity is the logical station name in the configured mesh domain. This name need not resolve in DNS: clients may dial an IP address while
       * verifying the certificate against this DNS SAN. */
      char tls_name[254];
      const char *site = name;

      if (!site || !*site || strchr(site, '.') || strlen(site) > 63) {
         Log(LOG_CRIT, "mesh.identity", "station.name must be a single DNS label (1-63 characters) for TLS naming");

         return false;
      }

      for (const unsigned char *p = (const unsigned char *)site; *p; ++p) {
         if (!(g_ascii_isalnum(*p) || *p == '-') || (p == (const unsigned char *)site && *p == '-') || (!p[1] && *p == '-')) {
            Log(LOG_CRIT, "mesh.identity", "Invalid station.name for TLS DNS identity: %s", site);

            return false;
         }
      }

      int name_length = snprintf(tls_name, sizeof(tls_name), "%s.%s", site, links.domain);

      if (name_length < 1 || (size_t)name_length >= sizeof(tls_name)) {
         Log(LOG_CRIT, "mesh.identity", "TLS hostname exceeds DNS length: %s.%s", site, links.domain);

         return false;
      }
      name = tls_name;
      Log(LOG_INFO, "mesh.identity", "Expected TLS identity %s (station.name + configured domain; no DNS resolution required)", name);

      if (!cert || !*cert || !key || !*key) {
         Log(LOG_CRIT, "mesh.identity", "TLS identity paths not configured: cert=%s key=%s", cert ? cert : "(unset)", key ? key : "(unset)");

         return false;
      }

      if (!rr_crypto_tls_identity_ensure(cert, key, name)) {
         struct stat cert_st, key_st;
         bool cert_exists = lstat(cert, &cert_st) == 0;
         int cert_errno = errno;
         bool key_exists = lstat(key, &key_st) == 0;
         int key_errno = errno;
         Log(LOG_CRIT, "mesh.identity",
             "TLS identity provisioning failed: cert=%s (%s), key=%s (%s), SAN=%s; "
             "check directory ownership, existing partial/mismatched pair and key mode 0600",
             cert, cert_exists ? "exists" : g_strerror(cert_errno), key, key_exists ? "exists" : g_strerror(key_errno), name);

         if (cert_exists && S_ISREG(cert_st.st_mode)) {
            tls_log_existing_certificate(cert, name);
         }

         if (key_exists && S_ISREG(key_st.st_mode) && (key_st.st_mode & 0077)) {
            Log(LOG_CRIT, "mesh.identity", "TLS private key mode %04o is too permissive; expected 0600", (unsigned)(key_st.st_mode & 07777));
         }

         return false;
      }
      char *spki = rr_crypto_cert_spki_sha256(cert);

      if (spki) {
         char *binding = rr_identity_tls_binding_signature(links.domain, links.node, spki);

         if (!binding) {
            Log(LOG_CRIT, "mesh.identity", "Unable to sign TLS-to-catalog identity binding");
            free(spki);

            return false;
         }
         Log(LOG_INFO, "mesh.identity", "TLS identity ready: node=%s domain=%s SPKI SHA256(base64)=%s; signed catalog binding available", links.node,
             links.domain, spki);
         g_free(binding);
         free(spki);
      } else {
         Log(LOG_CRIT, "mesh.identity", "Unable to compute TLS certificate SPKI fingerprint");

         return false;
      }
   }
   /* Discover [peer] and [peer:name] sections without duplicating config state. */
   int rank = 0;
   const char *key;
   char *value;
   char sections[MAX_PEERS][128];
   size_t count = 0;
   while ((rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (strncmp(key, "peer.", 5) && strncmp(key, "peer:", 5)) {
         continue;
      }
      const char *end = strchr(key, '.');

      if (!end || (size_t)(end - key) >= 128) {
         continue;
      }
      char section[128];
      memcpy(section, key, end - key);
      section[end - key] = 0;
      /* Default NULL template entries don't enable an unconfigured peer. */

      bool exists = false;

      for (size_t i = 0; i < count; i++) {
         if (!strcmp(sections[i], section)) {
            exists = true;
         }
      }

      if (exists) {
         continue;
      }

      if (count == MAX_PEERS) {
         Log(LOG_CRIT, "link", "Too many configured peer sections: limit=%u; excess section [%s]", (unsigned)MAX_PEERS, section);
         return false;
      }
      strcpy(sections[count++], section);
   }

   for (size_t i = 0; i < count; i++) {
      if (!load_peer(sections[i])) {
         Log(LOG_CRIT, "link", "Invalid peer configuration in [%s]", sections[i]);

         return false;
      }
   }

#ifdef USE_SQLITE

   /* Import durable, explicitly enrolled issuer coordinates and trust. */
   if (masterdb && cfg_get_bool("net.mesh-linking", true)) {
      sqlite3_stmt *stmt = NULL;
      unsigned eligible = 0, imported = 0, rejected = 0;

      /* Upgrade old enrollment databases without changing identity trust. */
      if (sqlite3_table_column_metadata(masterdb, NULL, "mesh_bootstrap_peers", "node_uuid", NULL, NULL, NULL, NULL, NULL) == SQLITE_OK &&
          sqlite3_table_column_metadata(masterdb, NULL, "mesh_bootstrap_peers", "site", NULL, NULL, NULL, NULL, NULL) != SQLITE_OK) {
         if (sqlite3_exec(masterdb, "ALTER TABLE mesh_bootstrap_peers ADD COLUMN site TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL) != SQLITE_OK) {
            Log(LOG_WARN, "mesh.bootstrap", "Cannot migrate enrolled peer names: %s", sqlite3_errmsg(masterdb));
         }
      }
      bool have_site = sqlite3_table_column_metadata(masterdb, NULL, "mesh_bootstrap_peers", "site", NULL, NULL, NULL, NULL, NULL) == SQLITE_OK;
      int prepared = sqlite3_prepare_v2(
         masterdb,
         have_site ? "SELECT node_uuid,url,catalog_pubkey,tls_spki_sha256,site FROM mesh_bootstrap_peers WHERE domain=?1 AND state='enrolled'"
                   : "SELECT node_uuid,url,catalog_pubkey,tls_spki_sha256,'' FROM mesh_bootstrap_peers WHERE domain=?1 AND state='enrolled'",
         -1, &stmt, NULL);

      if (prepared == SQLITE_OK) {
         sqlite3_bind_text(stmt, 1, links.domain, -1, SQLITE_TRANSIENT);
         int step;

         while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
            eligible++;
            const char *uuid = (const char *)sqlite3_column_text(stmt, 0);
            const char *url = (const char *)sqlite3_column_text(stmt, 1);
            const char *pub = (const char *)sqlite3_column_text(stmt, 2);
            const char *pin = (const char *)sqlite3_column_text(stmt, 3);

            if (!uuid || !rr_object_uuid_valid(uuid) || !strcmp(uuid, links.node) || !url || strncmp(url, "wss://", 6) || !pub || strlen(pub) != 44 || !pin ||
                strlen(pin) != 44 || !rr_identity_trust_verify(masterdb, links.domain, uuid, pub, pin)) {
               rejected++;
               Log(LOG_WARN, "mesh.bootstrap", "Ignoring malformed/untrusted issuer bootstrap entry for domain %s", links.domain);
               continue;
            }
            bool already_known = false;

            for (size_t i = 0; i < links.peer_count; ++i) {
               if (!strcmp(links.peers[i].node, uuid)) {
                  already_known = true;
               }
            }

            if (already_known) {
               continue;
            }

            if (links.peer_count == MAX_PEERS) {
               Log(LOG_WARN, "mesh.bootstrap", "Peer limit reached; cannot import enrolled bootstrap issuer %s", uuid);
               break;
            }
            struct link_peer *peer = &links.peers[links.peer_count];
            memset(peer, 0, sizeof(*peer));
            snprintf(peer->section, sizeof(peer->section), "enrolled:%s", uuid);
            const char *site = (const char *)sqlite3_column_text(stmt, 4);
            if (site && *site && strlen(site) < sizeof(peer->site)) {
               snprintf(peer->site, sizeof(peer->site), "%s", site);
            } else {
               snprintf(peer->site, sizeof(peer->site), "enrolled-%s", uuid);
            }
            snprintf(peer->node, sizeof(peer->node), "%s", uuid);
            peer->url = rr_mesh_bootstrap_url(masterdb, links.domain, uuid, url);
            snprintf(peer->spki, sizeof(peer->spki), "%s", pin);
            peer->enrolled = true;
            peer->catalog_key = strdup(pub);
            peer->password = strdup("");
            peer->allowed_sites = strdup("");

            if (!peer->url || !peer->catalog_key || !peer->password || !peer->allowed_sites) {
               free(peer->url);
               free(peer->catalog_key);
               free(peer->password);
               free(peer->allowed_sites);
               memset(peer, 0, sizeof(*peer));
               Log(LOG_CRIT, "mesh.bootstrap", "Out of memory importing enrolled issuer");
               sqlite3_finalize(stmt);

               return false;
            }
            peer->retry_seconds = cfg_get_int("links.retry-seconds", 60);

            if (peer->retry_seconds < 1 || peer->retry_seconds > 3600) {
               peer->retry_seconds = 60;
            }
            peer->max_depth = (unsigned)cfg_get_int("links.max-depth", 5);
            peer->autoconnect = true;
            ++links.peer_count;
            imported++;
            Log(LOG_INFO, "mesh.bootstrap", "Loaded enrolled issuer %s: historical enrollment URL %s; mesh dial target %s (SPKI %s)", uuid, url, peer->url,
                pin);
         }

         if (step != SQLITE_DONE) {
            Log(LOG_WARN, "mesh.bootstrap", "Reading enrolled issuers failed: %s", sqlite3_errmsg(masterdb));
         }
         sqlite3_finalize(stmt);
         Log(LOG_INFO, "mesh.bootstrap", "Domain %s: %u enrolled issuer row(s), %u imported, %u rejected", links.domain, eligible, imported, rejected);

         if (!eligible) {
            sqlite3_stmt *domains = NULL;

            if (sqlite3_prepare_v2(masterdb, "SELECT domain, count(*) FROM mesh_bootstrap_peers WHERE state='enrolled' GROUP BY domain", -1, &domains, NULL) ==
                SQLITE_OK) {
               bool other_domains = false;
               while (sqlite3_step(domains) == SQLITE_ROW) {
                  const char *stored = (const char *)sqlite3_column_text(domains, 0);
                  int count = sqlite3_column_int(domains, 1);

                  if (stored && strcmp(stored, links.domain)) {
                     other_domains = true;
                     Log(LOG_WARN, "mesh.bootstrap", "Enrolled issuer(s) found for another domain %s (%d); current domain is %s", stored, count, links.domain);
                  }
               }

               if (!other_domains) {
                  Log(LOG_INFO, "mesh.bootstrap", "No enrolled issuer records found; autoconnect requires a trusted peer");
               }
               sqlite3_finalize(domains);
            }
         }
      } else {
         Log(LOG_WARN, "mesh.bootstrap", "Cannot query enrolled peers: %s (database may predate mesh enrollment)", sqlite3_errmsg(masterdb));
      }
   } else if (!cfg_get_bool("net.mesh-linking", true)) {
      Log(LOG_INFO, "mesh.bootstrap", "Database enrolled-peer import disabled by net.mesh-linking=false");
   } else {
      Log(LOG_WARN, "mesh.bootstrap", "No master database; enrolled-peer autoconnect unavailable");
   }
#endif

   const char *listen = cfg_get("links.listen");

   /* Even without configured peers, this node must accept /link for invitation-based enrollment and future mesh admissions. */
   int retry = cfg_get_int("links.retry-seconds", 60), timeout = cfg_get_int("links.handshake-seconds", 10);

   if (retry < 1 || retry > 3600 || timeout < 1 || timeout > 120) {
      Log(LOG_CRIT, "link", "Invalid mesh timing: links.retry-seconds=%d (allowed 1..3600), links.handshake-seconds=%d (allowed 1..120)", retry, timeout);
      return false;
   }
   links.tree = rr_link_tree_new(node, cfg_get_int("links.max-servers", 128));
   links.mesh = rr_mesh_new(node);

   if (!links.mesh) {
      Log(LOG_CRIT, "mesh", "Cannot allocate local mesh adjacency graph");

      return false;
   }

   if (links.tree && !rr_link_tree_set_local_site(links.tree, links.site)) {
      Log(LOG_CRIT, "link", "Invalid station.name: expected 1-127 printable characters");
      rr_link_tree_free(links.tree);
      links.tree = NULL;
   }

   if (!links.tree) {
      Log(LOG_CRIT, "link", "Cannot initialize mesh topology tree: links.max-servers=%d; verify configured limit and available memory",
          cfg_get_int("links.max-servers", 128));
      return false;
   }

   if (listen && *listen) {
      Log(LOG_CRIT, "link", "links.listen is retired; configure links.native.bind/port and use the HTTPS identity certificate");

      return false;
   }
   /* Enrollment stays on HTTPS regardless of the old shared-link switch. */

   if (links.peer_count) {
      Log(LOG_INFO, "link", "Server link node %s [%s], %zu configured peers", links.site, links.node, links.peer_count);
   }

   event_on("link.cmd", link_command, NULL);

   return true;
}

bool rrserver_links_clock_offset(const char *node, long long *offset_seconds) {
   if (!node || !*node || !offset_seconds) {
      return false;
   }

   for (size_t i = 0; i < links.peer_count; ++i) {
      const struct link_peer *peer = &links.peers[i];

      if (!peer->session || !peer->session->established || strcmp(peer->session->node, node) || !peer->clock_offset_valid || !peer->clock_tolerance_seconds) {
         continue;
      }
      long long offset = peer->clock_offset_seconds;

      if (offset > (long long)peer->clock_tolerance_seconds || offset < -(long long)peer->clock_tolerance_seconds) {
         return false;
      }
      *offset_seconds = offset;

      return true;
   }

   return false;
}

void rrserver_links_poll(void) {
   if (!links.tree || links.stopping) {
      return;
   }
   long long at = mono_ms();

   for (struct link_session *s = links.sessions; s; s = s->next) {
      drain_deferred(s);

      if (s->revocation_depart_after && at >= s->revocation_depart_after && (!rr_transport_queued_bytes(s->transport) || at >= s->revocation_depart_deadline)) {
         s->revocation_depart_after = 0;
         s->close_cause = "trust-revoked";
         snprintf(s->close_reason, sizeof(s->close_reason), "Signing identity revoked; goodbye");
         s->closing = true;
         rr_transport_close(s->transport);
         continue;
      }

      if (!s->established && at - s->started > cfg_get_int("links.handshake-seconds", 10) * 1000LL) {
         fail_cause(s, "handshake-timeout", "Connection setup timed out; check network reachability, TLS and peer configuration");
      }

      if (s->established && at - s->last_seen > 30000) {
         fail_cause(s, "heartbeat-timeout", "No response from linked server for 30 seconds; check network connectivity");
      }

      if (s->established && at - s->last_ping > 10000) {
         uint8_t pin[32];
         bool trusted = rr_transport_peer_spki_sha256(s->transport, pin);

         if (trusted) {
            char *encoded = g_base64_encode(pin, sizeof(pin));
            trusted = native_identity_trusted(s->auth.node, s->auth.public_key, encoded);
            g_free(encoded);
         }

         if (!trusted) {
            fail_cause(s, "trust-revoked", "Enrolled identity trust revoked or changed");
            continue;
         }

         if (!s->ping_pending) {
            rr_mesh_wss_ping(s->transport);
            s->ping_sent = at;
            s->ping_pending = true;
         }
         s->last_ping = at;
      }
   }

   for (size_t i = 0; i < links.peer_count; i++) {
      struct link_peer *peer = &links.peers[i];

      if (!peer->spki[0] || !peer->catalog_key) {
         continue;
      }

      if ((at < links.autoconnect_after && !peer->startup_override) || peer->manually_closed || peer->policy_blocked || !peer->autoconnect || !peer->url[0] ||
          peer->session || at < peer->retry_at) {
         continue;
      }

      struct link_session *s = new_session();

      if (!s) {
         continue;
      }
      s->peer = peer;
      s->outbound = true;
      peer->session = s;
      GUri *target = g_uri_parse(peer->url, G_URI_FLAGS_NONE, NULL);
      const char *host = target ? g_uri_get_host(target) : NULL;
      int port = target ? g_uri_get_port(target) : -1;
      Log(LOG_INFO, "link", "Autoconnect dialing peer %s [%s] at %s:%d (mesh WSS; retry maximum %u s)", peer->site, peer->section, host ? host : "invalid-host",
          port, peer->retry_seconds);

      if (target) {
         g_uri_unref(target);
      }
      s->dedicated = true;
      s->transport = rr_mesh_wss_connect(peer->url, peer->spki, native_callback, s);

      if (!s->transport) {
         Log(LOG_WARN, "mesh.native", "Cannot dial %s: native transport unavailable or invalid WSS URL/pin", peer->section);
         close_session(s);
      }
   }
}

void rrserver_links_fini(void) {
   links.stopping = true;
   event_off("link.cmd", link_command, NULL);
   /* Native driver CLOSE callbacks have already reclaimed sessions. */
   rr_link_tree_free(links.tree);
   links.tree = NULL;
   rr_mesh_free(links.mesh);
   links.mesh = NULL;

   for (size_t i = 0; i < links.peer_count; i++) {
      free(links.peers[i].url);
      free(links.peers[i].password);
      free(links.peers[i].catalog_key);
      free(links.peers[i].allowed_sites);
   }
}
