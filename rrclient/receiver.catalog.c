//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned SDR directory snapshot client. Shared by GTK/TUI; JSON requests are suitable for the browser WebUI as well. No GTK dependencies. */
#include <glib.h>
#include <string.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/connman.h>
#include <rrclient/ui.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.catalog.h>
#include <rrclient/receiver.catalog.openwebrx.h>
#include <rrclient/receiver.catalog.spyserver.h>
#include <rrclient/receiver.catalog.public.h>
#include <rrclient/rrclient.h>
#define CATALOG_MAX (8u * 1024u * 1024u)
#define CATALOG_CHUNK 12000u
typedef struct {
   rrconn_t *connection;
   GPtrArray *chunks;
   guint total, received, requested_page;
   char digest[65], token[65];
   guint retry;
   guint64 generation;
   GString *body;
} catalog_download_t;
typedef struct {
   GPtrArray *chunks; /* owned by worker; immutable GBytes */
   guint total;
   guint64 generation;
   char digest[65];
   GMainContext *context;
} catalog_job_t;
typedef struct {
   char *body;
   gsize len;
   bool verified;
   guint total;
   guint64 generation;
   GMainContext *context;
} catalog_result_t;
static gboolean catalog_apply(gpointer data) {
   catalog_result_t *r = data;

   if (r->verified && receiver_directory_import_snapshot(r->body, r->len, "rrserver")) {
      Log(LOG_INFO, "receiver.directory", "Applied %u verified chunks of server SDR catalog (generation %llu)", r->total, (unsigned long long)r->generation);
   } else {
      Log(LOG_WARN, "receiver.directory", "Rejected incomplete or invalid server directory digest");
   }
   g_free(r->body);
   g_main_context_unref(r->context);
   g_free(r);

   return G_SOURCE_REMOVE;
}

static gpointer catalog_verify_worker(gpointer data) {
   catalog_job_t *job = data;
   GString *body = g_string_sized_new(MIN(CATALOG_MAX, (size_t)job->total * CATALOG_CHUNK));
   bool valid = true;

   for (guint i = 0; i < job->total; i++) {
      GBytes *chunk = g_ptr_array_index(job->chunks, i);
      gsize len = 0;
      const void *mem = chunk ? g_bytes_get_data(chunk, &len) : NULL;

      if (!mem || body->len + len > CATALOG_MAX) {
         valid = false;
         break;
      }
      g_string_append_len(body, mem, len);
   }

   char *sum = valid ? g_compute_checksum_for_string(G_CHECKSUM_SHA256, body->str, body->len) : NULL;
   catalog_result_t *result = g_new0(catalog_result_t, 1);
   result->verified = sum && !strcmp(sum, job->digest);
   result->len = body->len;
   result->body = g_string_free(body, FALSE);
   result->total = job->total;
   result->generation = job->generation;
   result->context = job->context;
   g_main_context_invoke(job->context, catalog_apply, result);
   g_free(sum);
   g_ptr_array_free(job->chunks, TRUE);
   g_free(job);

   return NULL;
}

static catalog_download_t transfer;
static rr_event_token_t catalog_token;
static guint timer_id;
static unsigned serial;
static void free_chunk(gpointer chunk) {
   if (chunk) {
      g_bytes_unref(chunk);
   }
}

static void reset(void) {
   if (transfer.chunks) {
      g_ptr_array_free(transfer.chunks, TRUE);
   }
   memset(&transfer, 0, sizeof(transfer));
}

static bool send_request(rrconn_t *connection, const char *command, guint page) {
   if (!connection || !connection->is_ws || !connection->authenticated) {
      return false;
   }
   dict *d = dict_new();

   if (!d) {
      return false;
   }
   dict_add(d, "msg.type", "receiver-directory");
   dict_add(d, "directory.provider", "kiwi");
   dict_add(d, "directory.cmd", command);
   dict_add(d, "directory.request", transfer.token);

   if (!strcmp(command, "list")) {
      dict_add_uint(d, "directory.page", page);
   }
   bool sent = ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   Log(sent ? LOG_INFO : LOG_WARN, "receiver.catalog", "Directory request: provider=kiwi command=%s page=%u result=%s", command, page, sent ? "sent" : "send failed");
   dict_free(d);

   return sent;
}

static gboolean expire(gpointer unused) {
   (void)unused;
   timer_id = 0;

   if (!transfer.connection) {
      return G_SOURCE_REMOVE;
   }

   if (++transfer.retry <= 5) {
      /* Server may be fetching its initial cache asynchronously. */
      if (send_request(transfer.connection, "list", transfer.requested_page)) {
         GSource *retry = g_timeout_source_new_seconds(3);
         g_source_set_callback(retry, expire, NULL, NULL);
         timer_id = g_source_attach(retry, rrclient_core_context());
         g_source_unref(retry);

         return G_SOURCE_REMOVE;
      }
   }
   Log(LOG_WARN, "receiver.directory", "Server catalog unavailable; keeping local cached receivers");
   reset();

   return G_SOURCE_REMOVE;
}

static void arm(void) {
   if (timer_id) {
      rrclient_core_source_cancel(&timer_id);
   }
   GSource *timeout = g_timeout_source_new_seconds(3);
   g_source_set_callback(timeout, expire, NULL, NULL);
   timer_id = g_source_attach(timeout, rrclient_core_context());
   g_source_unref(timeout);
}

rrconn_t *rrclient_receiver_catalog_connection(void) {
   rrconn_t *preferred=rrclient_active_connection();
   if (preferred && preferred->is_ws && preferred->authenticated &&
       rrclient_connection_state(rrclient_connection_name(preferred))==1)
      return preferred;
   for (unsigned i=0;;++i) {
      const char *name=rrclient_connection_iter(i);
      if (!name) break;
      rrconn_t *candidate=rrclient_connection_find(name);
      if (candidate && candidate->is_ws && candidate->authenticated &&
          rrclient_connection_state(name)==1) return candidate;
   }
   return NULL;
}

bool rrclient_receiver_catalog_request(bool force) {
   rrconn_t *connection = rrclient_receiver_catalog_connection();
   Log(LOG_INFO, "receiver.catalog", "Cluster directory request: forced=%s connection=%s", force ? "yes" : "no", connection ? "available" : "none");

   if (!connection || !connection->is_ws || !connection->authenticated) {
      return false;
   }

   if (timer_id) {
      rrclient_core_source_cancel(&timer_id);
      timer_id = 0;
   }
   reset();
   transfer.connection = connection;
   snprintf(transfer.token, sizeof(transfer.token), "client-%u", ++serial);

   /* Only an explicit network update sends the privileged command. A list
    * request still follows so denied operators can use the cached catalog. */
   if (force && !send_request(connection, "refresh", 0)) {
      reset();
      return false;
   }
   if (!send_request(connection, "list", 0)) {
      reset();
      return false;
   }
   arm();
   rrclient_openwebrx_catalog_request(force);
   rrclient_spyserver_catalog_request(force);
   rrclient_public_catalog_request(force);

   return true;
}

static void received(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;

   if (!data || !transfer.connection || transfer.connection != connection) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   if (strcmp(dict_get(d, "directory.provider", "kiwi"), "kiwi")) {
      goto done;
   }
   const char *token = dict_get(d, "directory.request", "");
   const char *command = dict_get(d, "directory.cmd", "");

   if (strcmp(token, transfer.token)) {
      goto done;
   }

   if (!strcmp(command, "unavailable")) {
      const char *error = dict_get(d, "directory.error", "Server directory provider unavailable");
      Log(LOG_WARN, "receiver.directory", "Server directory unavailable: %s (will not retry this transfer)", error);
      ui_print(NULL, "SDR directory unavailable: %s", error);
      if (timer_id) {
         rrclient_core_source_cancel(&timer_id);
         timer_id = 0;
      }
      reset();
   } else if (!strcmp(command, "denied")) {
      const char *error = dict_get(d, "directory.error", "Not permitted to force-refresh the server SDR directory");
      Log(LOG_WARN, "receiver.directory", "Server refused directory update: %s", error);
      ui_print(NULL, "SDR directory: %s", error);
   } else if (!strcmp(command, "status")) {
      /* Preserve the distinction between the server's revalidation time and the timestamp published by the upstream directory provider. */
      time_t age = (time_t)dict_get_llong(d, "directory.published-age", 0);
      time_t checked = (time_t)dict_get_llong(d, "directory.fetched", 0);
      time_t last_attempt = (time_t)dict_get_llong(d, "directory.last-attempt", 0);

      if (age > 6 * 3600) {
         Log(LOG_WARN, "receiver.directory",
             "Server directory upstream payload is %lld minutes old; server last HTTP check %lld seconds ago, last attempt %lld seconds ago (HTTP %lld, curl "
             "%lld)",
             (long long)(age / 60), checked ? (long long)MAX(0, time(NULL) - checked) : -1LL,
             last_attempt ? (long long)MAX(0, time(NULL) - last_attempt) : -1LL, (long long)dict_get_llong(d, "directory.last-http", 0),
             (long long)dict_get_llong(d, "directory.last-curl", 0));
      }
      const char *digest = dict_get(d, "directory.digest", "");

      if (strlen(digest) != 64) {
         goto done; /* Empty cache; server still fetching. */
      }

      if (transfer.total == 0) {
         snprintf(transfer.digest, sizeof(transfer.digest), "%s", digest);
         transfer.generation = dict_get_ullong(d, "directory.generation", 0);
      }
   } else if (!strcmp(command, "chunk")) {
      const char *hex = dict_get(d, "directory.digest", "");
      const char *encoded = dict_get(d, "directory.data", "");
      const char *encoding = dict_get(d, "directory.encoding", "");
      guint count = dict_get_uint(d, "directory.total", 0);
      guint seq = dict_get_uint(d, "directory.sequence", G_MAXUINT);
      guint64 generation = dict_get_ullong(d, "directory.generation", 0);

      if (strcmp(encoding, "base64") || !count || count > 1024 || seq >= count || !encoded || strlen(encoded) > 4 * ((CATALOG_CHUNK + 2) / 3) + 4 ||
          (transfer.total && (transfer.total != count || transfer.generation != generation)) || (transfer.digest[0] && strcmp(transfer.digest, hex))) {
         goto done;
      }

      if (strlen(hex) != 64 || (transfer.total && transfer.requested_page * 8 > seq)) {
         goto done;
      }

      if (!transfer.chunks) {
         transfer.total = count;
         transfer.generation = generation;
         snprintf(transfer.digest, sizeof(transfer.digest), "%s", hex);
         transfer.chunks = g_ptr_array_new_with_free_func(free_chunk);
         g_ptr_array_set_size(transfer.chunks, count);
      }

      if (g_ptr_array_index(transfer.chunks, seq)) {
         goto done;
      }
      gsize bytes = 0;
      guchar *decoded = g_base64_decode(encoded, &bytes);

      if (!decoded || !bytes || bytes > CATALOG_CHUNK) {
         g_free(decoded);
         goto done;
      }

      if (transfer.received * CATALOG_CHUNK + bytes > CATALOG_MAX) {
         g_free(decoded);
         goto done;
      }
      g_ptr_array_index(transfer.chunks, seq) = g_bytes_new_take(decoded, bytes);
      /* GPtrArray free func is overridden below before completion. */
      transfer.received++;

      if (timer_id) {
         rrclient_core_source_cancel(&timer_id);
         timer_id = 0;
      }

      if (transfer.received == transfer.total) {
         catalog_job_t *job = g_new0(catalog_job_t, 1);
         job->chunks = transfer.chunks;
         transfer.chunks = NULL;
         job->total = transfer.total;
         job->generation = transfer.generation;
         snprintf(job->digest, sizeof(job->digest), "%s", transfer.digest);
         job->context = g_main_context_ref(g_main_context_default());
         reset();
         GThread *worker = g_thread_try_new("sdr-catalog-verify", catalog_verify_worker, job, NULL);

         if (worker) {
            g_thread_unref(worker);
         } else {
            /* No worker available: retain correct behavior, including ownership and checksum validation. */
            catalog_verify_worker(job);
         }
      } else if (transfer.received % 8 == 0) {
         transfer.requested_page = transfer.received / 8;

         if (send_request(connection, "list", transfer.requested_page)) {
            arm();
         }
      } else {
         arm();
      }
   }
done:
   dict_free(d);
}

static void disconnected(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)unused;

   if (transfer.connection == connection) {
      if (timer_id) {
         rrclient_core_source_cancel(&timer_id);
         timer_id = 0;
      }
      reset();
   }

   /* The catalog belongs to the RustyRig network, not the last-used profile. */
   for (unsigned i = 0;; ++i) {
      const char *name = rrclient_connection_iter(i);

      if (!name) {
         break;
      }
      rrconn_t *peer = rrclient_connection_find(name);

      if (peer && peer != connection && peer->is_ws && peer->authenticated && peer->connected && peer->active) {
         return;
      }
   }

   receiver_directory_clear_server_snapshot();
}

void rrclient_receiver_catalog_init(void) {
   if (catalog_token) {
      return;
   }
   catalog_token = event_on_token("ws.msg.receiver-directory", received, NULL);
   rrclient_openwebrx_catalog_init();
   rrclient_spyserver_catalog_init();
   rrclient_public_catalog_init();
   event_on("disconnected", disconnected, NULL);
}

void rrclient_receiver_catalog_shutdown(void) {
   rrclient_openwebrx_catalog_shutdown();
   rrclient_spyserver_catalog_shutdown();
   rrclient_public_catalog_shutdown();
   if (timer_id) {
      rrclient_core_source_cancel(&timer_id);
      timer_id = 0;
   }
   reset();

   if (catalog_token) {
      event_off_token(catalog_token);
      catalog_token = 0;
   }
}
