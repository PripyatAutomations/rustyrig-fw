//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned SpyServer directory snapshot cache and on-demand protocol. Never adds unconnected receivers to Resource Explorer and never probes them. A
 * connected client receives bounded chunks and verifies the digest itself.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <curl/curl.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <librustyaxe/core.h>
#include <librustyaxe/json.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/server.events.h>
#include <rrserver/receiver.spyserver.h>
#include <rrclient/directory.sources.edit.h>

#define DIR_MAX_BODY (8u * 1024u * 1024u)
#define DIR_CHUNK 12000u
#define DIR_TTL (24 * 3600)
#define DIR_RETRY (3600)
#define DIR_STALE (48 * 3600) /* Upstream publication warning threshold */
static sqlite3 *db;
static char *snapshot, *source_url, *validator, *modified;
static char digest[65];
static time_t next_fetch, fetched_at, published_at, last_attempt;
static long last_http_status;
static CURLcode last_curl_result;
static guint64 generation;
static struct {
   GThread *thread;
   gint done;
   char *url, *etag, *modified, *data, *new_etag, *new_modified;
   size_t length, capacity;
   long http_status;
   CURLcode result;
   bool overflow;
} request;
static char *db_path;

static bool source_allowed(const char *url) {
   if (!url || !g_str_has_prefix(url, "https://")) {
      return false;
   }
   GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);

   if (!uri) {
      return false;
   }
   const char *host = g_uri_get_host(uri);
   bool ok = host && *host && !g_str_has_suffix(host, "kiwisdr.com") && !g_str_has_suffix(host, ".kiwisdr.com") && !g_uri_get_userinfo(uri) &&
             !g_uri_get_fragment(uri);
   g_uri_unref(uri);

   return ok;
}

static void make_digest(void) {
   if (!snapshot) {
      digest[0] = 0;

      return;
   }
   char *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, snapshot, -1);
   g_strlcpy(digest, hex ? hex : "", sizeof(digest));
   g_free(hex);
}

/* SpyServer status.json does not publish a fetched_at timestamp; our cache records its own verified HTTP revalidation time. */
static time_t publication_time(const char *data) {
   if (!data) {
      return 0;
   }
   dict *doc = json2dict(data);

   if (!doc) {
      return 0;
   }
   const char *stamp = dict_get(doc, "fetched_at", "");
   GDateTime *date = *stamp ? g_date_time_new_from_iso8601(stamp, NULL) : NULL;
   time_t value = date ? (time_t)g_date_time_to_unix(date) : 0;

   if (date) {
      g_date_time_unref(date);
   }
   dict_free(doc);

   return value;
}

static time_t publication_age(time_t now) {
   return published_at > 0 && published_at <= now ? now - published_at : 0;
}

static void save_snapshot(void) {
   if (!db) {
      return;
   }
   sqlite3_stmt *stmt = NULL;

   if (sqlite3_prepare_v2(db,
                          "INSERT OR REPLACE INTO snapshots(id,source,payload,digest,generation,fetched,next_fetch,etag,modified) VALUES(1,?,?,?,?,?,?,?,?)",
                          -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, source_url ? source_url : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 2, snapshot ? snapshot : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 3, digest, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(stmt, 4, (sqlite3_int64)generation);
      sqlite3_bind_int64(stmt, 5, fetched_at);
      sqlite3_bind_int64(stmt, 6, next_fetch);
      sqlite3_bind_text(stmt, 7, validator ? validator : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 8, modified ? modified : "", -1, SQLITE_TRANSIENT);

      if (sqlite3_step(stmt) != SQLITE_DONE) {
         Log(LOG_WARN, "receiver.spyserver", "Unable to save server directory: %s", sqlite3_errmsg(db));
      }
   }
   sqlite3_finalize(stmt);
}

static bool body_valid(const char *data, size_t len) {
   if (!data || len < 20 || len > DIR_MAX_BODY || memchr(data, 0, len) || !g_utf8_validate(data, len, NULL)) {
      Log(LOG_WARN, "receiver.spyserver", "Directory schema rejected: invalid size, encoding or embedded NUL (bytes=%zu)", len);
      return false;
   }
   const char *start = data;
   while (*start && g_ascii_isspace(*start)) {
      start++;
   }

   if (*start != '{') {
      Log(LOG_WARN, "receiver.spyserver", "Directory schema rejected: expected JSON object");
      return false;
   }
   dict *json = json2dict(data);

   if (!json) {
      Log(LOG_WARN, "receiver.spyserver", "Directory schema rejected: JSON parser failed");
      return false;
   }
   bool valid = dict_get_llong(json, "schema", -1) == 1 && !strcmp(dict_get(json, "provider", ""), "spyserver") && strstr(data, "\"receivers\"") != NULL;
   if (!valid) Log(LOG_WARN, "receiver.spyserver", "Directory schema rejected: expected schema=1, matching provider and receivers array (schema=%lld, receivers key=%s)", (long long)dict_get_llong(json, "schema", -1), strstr(data, "\"receivers\"") ? "present" : "absent");
   const char *key;
   dict_value_t value;
   val_type_t type;
   int pos = 0;
   while (valid && (pos = dict_enumerate_typed(json, pos, &key, &value, &type)) >= 0) {
      if (strncmp(key, "receivers[", 10)) {
         continue;
      }
      const char *digits = key + 10;
      char *end = NULL;
      unsigned long n = strtoul(digits, &end, 10);

      if (end == digits || *end != ']' || (end[1] != '.' && end[1] != '[' && end[1] != '\0') || n >= 10000) {
         Log(LOG_WARN, "receiver.spyserver", "Directory schema rejected: malformed receiver index or row limit exceeded");
         valid = false;
         break;
      }
   }
   dict_free(json);

   return valid;
}

static size_t receive_body(char *ptr, size_t sz, size_t count, void *unused) {
   (void)unused;

   if (sz && count > G_MAXSIZE / sz) {
      return 0;
   }
   size_t bytes = sz * count;

   if (bytes > DIR_MAX_BODY - request.length) {
      request.overflow = true;

      return 0;
   }
   char *data = g_realloc(request.data, request.length + bytes + 1);
   request.data = data;
   memcpy(data + request.length, ptr, bytes);
   request.length += bytes;
   data[request.length] = 0;

   return bytes;
}

static gpointer downloader(gpointer unused) {
   (void)unused;
   CURL *curl = curl_easy_init();

   if (curl) {
      struct curl_slist *headers = NULL;

      if (request.etag && *request.etag) {
         char *h = g_strdup_printf("If-None-Match: %s", request.etag);
         headers = curl_slist_append(headers, h);
         g_free(h);
      } else if (request.modified && *request.modified) {
         char *h = g_strdup_printf("If-Modified-Since: %s", request.modified);
         headers = curl_slist_append(headers, h);
         g_free(h);
      }
      curl_easy_setopt(curl, CURLOPT_URL, request.url);
      curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
      curl_easy_setopt(curl, CURLOPT_PROXY, "");
      curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
      curl_easy_setopt(curl, CURLOPT_TIMEOUT, 25L);
      curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
      curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
      curl_easy_setopt(curl, CURLOPT_USERAGENT, "RustyRig ReceiverDirectory");
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body);
#if LIBCURL_VERSION_NUM >= 0x075500
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
#else
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
#endif
      curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
      request.result = curl_easy_perform(curl);
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &request.http_status);
      char *content_type = NULL;
      curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type);
      Log(LOG_INFO, "receiver.spyserver", "Directory HTTP response: HTTP=%ld bytes=%zu content-type=%.100s", request.http_status, request.length, content_type ? content_type : "(none)");
      curl_slist_free_all(headers);
      curl_easy_cleanup(curl);
   } else {
      request.result = CURLE_FAILED_INIT;
   }
   g_atomic_int_set(&request.done, 1);

   return NULL;
}

/* Airspy's status.json is a metadata-only directory, not an API bridge.
 * Never contact individual hosts during import. Reject malformed endpoint
 * identities, cap output, and retain existing snapshots on a bad response. */
/* json_escape() returns a quoted JSON literal; these builders already
 * include quotes in their format strings, so retain only its escaped data. */
static char *directory_json_fragment(const char *value) {
   char *quoted = json_escape(value);
   if (!quoted) return NULL;
   size_t len = strlen(quoted);
   if (len < 2 || quoted[0] != '"' || quoted[len - 1] != '"') {
      free(quoted);
      return NULL;
   }
   memmove(quoted, quoted + 1, len - 2);
   quoted[len - 2] = '\0';
   return quoted;
}

static char *spyserver_normalize(const char *data) {
   if (!data || strlen(data) > DIR_MAX_BODY) {
      Log(LOG_WARN, "receiver.spyserver", "SpyServer normalization failed: absent or oversized payload");
      return NULL;
   }
   dict *src = json2dict(data);
   if (!src) {
      Log(LOG_WARN, "receiver.spyserver", "SpyServer normalization failed: invalid JSON");
      return NULL;
   }
   if (!strstr(data, "\"servers\"") || dict_get_type(src, "servers[0].streamingHost") == VAL_END) {
      Log(LOG_WARN, "receiver.spyserver", "SpyServer normalization failed: missing servers[0].streamingHost (empty feed or changed schema)");
      dict_free(src);
      return NULL;
   }
   GString *out = g_string_new("{\"schema\":1,\"provider\":\"spyserver\",\"receivers\":[");
   unsigned count = 0;
   for (unsigned i = 0; i < 10000; i++) {
      char prefix[64], key[128];
      g_snprintf(prefix, sizeof(prefix), "servers[%u]", i);
      g_snprintf(key, sizeof(key), "%s.streamingHost", prefix);
      if (dict_get_type(src, key) == VAL_END) {
         break;
      }
      const char *host = dict_get(src, key, "");
      g_snprintf(key, sizeof(key), "%s.streamingPort", prefix);
      long long port = dict_get_llong(src, key, 0);
      if (!*host || strlen(host) > 253 || port < 1 || port > 65535 ||
          strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(host)) {
         continue;
      }
      g_snprintf(key, sizeof(key), "%s.generalDescription", prefix);
      const char *name = dict_get(src, key, host);
      g_snprintf(key, sizeof(key), "%s.deviceType", prefix);
      const char *hw = dict_get(src, key, "");
      g_snprintf(key, sizeof(key), "%s.antennaType", prefix);
      const char *antenna = dict_get(src, key, "");
      if (strlen(name) > 512 || strlen(hw) > 512 || strlen(antenna) > 512) {
         continue;
      }
      char *n = directory_json_fragment(name), *h = directory_json_fragment(hw), *a = directory_json_fragment(antenna);
      g_snprintf(key, sizeof(key), "%s.currentClientCount", prefix);
      long long clients = CLAMP(dict_get_llong(src, key, 0), 0, 2147483647);
      g_snprintf(key, sizeof(key), "%s.maxClients", prefix);
      long long maximum = CLAMP(dict_get_llong(src, key, 0), 0, 2147483647);
      g_snprintf(key, sizeof(key), "%s.minimumFrequency", prefix);
      long long low = dict_get_llong(src, key, 0);
      g_snprintf(key, sizeof(key), "%s.maximumFrequency", prefix);
      long long high = dict_get_llong(src, key, 0);
      g_snprintf(key, sizeof(key), "%s.antennaLocation.lat", prefix);
      bool have_lat = dict_get_type(src, key) != VAL_END;
      double lat = dict_get_double(src, key, 0);
      g_snprintf(key, sizeof(key), "%s.antennaLocation.long", prefix);
      bool have_lon = dict_get_type(src, key) != VAL_END;
      double lon = dict_get_double(src, key, 0);
      char lat_text[G_ASCII_DTOSTR_BUF_SIZE], lon_text[G_ASCII_DTOSTR_BUF_SIZE];
      bool coords = have_lat && have_lon && lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
      if (coords) {
         g_ascii_dtostr(lat_text, sizeof(lat_text), lat);
         g_ascii_dtostr(lon_text, sizeof(lon_text), lon);
      }
      g_snprintf(key, sizeof(key), "%s.online", prefix);
      bool online = dict_get_type(src, key) == VAL_BOOL && dict_get_bool(src, key, false);
      g_snprintf(key, sizeof(key), "%s.fullControlAllowed", prefix);
      bool control = dict_get_type(src, key) == VAL_BOOL && dict_get_bool(src, key, false);
      if (n && h && a) {
         g_string_append_printf(out,
                                "%s{\"url\":\"spyserver://%s:%lld\",\"driver\":\"spyserver\","
                                "\"name\":\"%s\",\"sdr_hw\":\"%s\",\"antenna\":\"%s\","
                                "\"users\":%lld,\"users_max\":%lld,\"offline\":%s,"
                                "\"ext_api\":0,\"full_control_allowed\":%s",
                                count ? "," : "", host, port, n, h, a, clients, maximum, online ? "false" : "true", control ? "true" : "false");
         if (coords) {
            g_string_append_printf(out, ",\"loc\":\"%s, %s\",\"latitude\":%s,\"longitude\":%s", lat_text, lon_text, lat_text, lon_text);
         }
         if (low >= 0 && high > low && high <= 1000000000000LL) {
            g_string_append_printf(out, ",\"bands\":[%lld,%lld]", low, high);
         }
         g_string_append_c(out, '}');
         count++;
      }
      free(n);
      free(h);
      free(a);
      if (out->len > DIR_MAX_BODY) {
         break;
      }
   }
   dict_free(src);
   g_string_append(out, "]}");
   if (!count || out->len > DIR_MAX_BODY) {
      Log(LOG_WARN, "receiver.spyserver", "SpyServer normalization failed: accepted=%u bytes=%zu (check streamingHost and streamingPort) ", count, out->len);
      g_string_free(out, TRUE);
      return NULL;
   }
   return g_string_free(out, FALSE);
}

static void complete_download(void) {
   if (!request.thread || !g_atomic_int_get(&request.done)) {
      return;
   }
   g_thread_join(request.thread);
   request.thread = NULL;
   time_t current = time(NULL);
   last_attempt = current;
   last_http_status = request.http_status;
   last_curl_result = request.result;

   if (request.result == CURLE_OK && request.http_status == 200 && request.data) {
      char *normalized = spyserver_normalize(request.data);
      if (normalized) {
         g_free(request.data);
         request.data = normalized;
         request.length = strlen(normalized);
      }
   }
   bool accepted = request.result == CURLE_OK && request.http_status == 200 && body_valid(request.data, request.length);

   if (accepted) {
      g_free(snapshot);
      snapshot = g_steal_pointer(&request.data);
      g_free(source_url);
      source_url = g_strdup(request.url);
      fetched_at = current;
      published_at = publication_time(snapshot);
      generation++;
      make_digest();
      Log(LOG_INFO, "receiver.spyserver", "Directory fetch succeeded: provider=spyserver HTTP=200 generation %llu: %zu bytes, upstream publication %lld seconds old", (unsigned long long)generation,
          strlen(snapshot), (long long)publication_age(current));
   } else if (request.result == CURLE_OK && request.http_status == 304 && snapshot) {
      fetched_at = current; /* Revalidated cache, not newly published data. */
      Log(LOG_INFO, "receiver.spyserver", "Directory fetch succeeded: provider=spyserver HTTP=304: cached generation %llu revalidated, publication age %lld seconds",
          (unsigned long long)generation, (long long)publication_age(current));
   } else {
      Log(LOG_WARN, "receiver.spyserver", "Directory fetch failed: provider=spyserver curl=%d (%s) HTTP=%ld cache=%s%s", (int)request.result, curl_easy_strerror(request.result), request.http_status, snapshot ? "retained" : "absent", request.result == CURLE_OK && request.http_status == 200 ? " (invalid payload)" : "");
   }
   /* A successful 200 or 304 validation starts a fresh daily window. Failed downloads retain the old snapshot and retry after one hour. */
   bool verified = accepted || (request.result == CURLE_OK && request.http_status == 304 && snapshot);
   /* No publication timestamp is normally supplied; HTTP validation governs TTL. */
   bool stale = published_at > 0 && publication_age(current) > DIR_STALE;

   if (verified && stale) {
      Log(LOG_WARN, "receiver.spyserver", "Upstream SpyServer directory published %lld minutes ago (source %s, HTTP %ld); retrying in one hour",
          (long long)(publication_age(current) / 60), source_url ? source_url : "(unknown)", request.http_status);
   }

   next_fetch = current + (verified && !stale ? DIR_TTL : DIR_RETRY);
   save_snapshot();
   g_clear_pointer(&request.url, g_free);
   g_clear_pointer(&request.etag, g_free);
   g_clear_pointer(&request.modified, g_free);
   g_clear_pointer(&request.data, g_free);
   request.length = 0;
}

static void start_fetch(bool forced) {
   if (request.thread) {
      return;
   }

   g_autofree char *directory_url = rr_directory_source_url("spyserver", cfg_get("receiver-directory.spyserver-url"));
   if (!source_allowed(directory_url)) {
      /* Don't spin in server.poll when the operator disables the URL or supplies an invalid origin; keep existing cached data. */
      if (next_fetch <= time(NULL)) {
         Log(LOG_WARN, "receiver.spyserver", "SDR directory upstream URL disabled/invalid; keeping cached snapshot");
         next_fetch = time(NULL) + DIR_RETRY;
      }

      return;
   }
   static gsize curl_ready;

   if (g_once_init_enter(&curl_ready)) {
      CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
      g_once_init_leave(&curl_ready, rc == CURLE_OK ? 1 : 2);
   }

   if (curl_ready != 1) {
      Log(LOG_WARN, "receiver.spyserver", "Unable to initialize libcurl for server catalog fetch");

      return;
   }

   if (!forced && !snapshot && next_fetch > time(NULL)) {
      return;
   }
   const char *url = directory_url;

   if (snapshot && source_url && strcmp(source_url, url)) {
      /* Keep the old snapshot as fallback, but never serve it as the new source's current generation. */
   }
   request.url = g_strdup(url);
   /* Do not rely on conditional 304s while the upstream publication is already stale: request a full payload to distinguish CDN freshness from an unchanged old
    * body. */
   bool fresh = !published_at || publication_age(time(NULL)) <= DIR_STALE;
   request.etag = fresh && source_url && !strcmp(source_url, url) ? g_strdup(validator) : NULL;
   request.modified = fresh && source_url && !strcmp(source_url, url) ? g_strdup(modified) : NULL;
   request.result = CURLE_FAILED_INIT;
   request.http_status = 0;
   request.overflow = false;
   g_atomic_int_set(&request.done, 0);
   Log(LOG_INFO, "receiver.spyserver", "Directory fetch start: provider=spyserver forced=%s", forced ? "yes" : "no");
   request.thread = g_thread_try_new("rr-directory-fetch", downloader, NULL, NULL);

   if (!request.thread) {
      Log(LOG_WARN, "receiver.spyserver", "Unable to start SDR directory HTTP worker: %s", request.url ? request.url : "(none)");
      g_clear_pointer(&request.url, g_free);
      next_fetch = time(NULL) + DIR_RETRY;
   }
}

static void respond(rrconn_t *client, const char *cmd, const char *nonce) {
   dict *d = dict_new();

   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "receiver-directory");
   dict_add(d, "directory.cmd", cmd);
   dict_add(d, "directory.provider", "spyserver");

   if (nonce && *nonce) {
      dict_add(d, "directory.request", nonce);
   }
   dict_add(d, "directory.digest", digest);
   dict_add(d, "directory.source", source_url ? source_url : "");
   dict_add_ullong(d, "directory.generation", generation);
   dict_add_llong(d, "directory.fetched", fetched_at);
   dict_add_llong(d, "directory.published", published_at);
   dict_add_llong(d, "directory.published-age", publication_age(time(NULL)));
   dict_add_llong(d, "directory.last-attempt", last_attempt);
   dict_add_llong(d, "directory.last-http", last_http_status);
   dict_add_llong(d, "directory.last-curl", last_curl_result);
   dict_add_llong(d, "directory.next-refresh", next_fetch);
   dict_add_bool(d, "directory.fetching", request.thread != NULL);
   ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}

static void request_handler(const char *event, const void *data, size_t length, rrconn_t *client, void *unused) {
   (void)event;
   (void)unused;

   if (!client || !client->authenticated || length != sizeof(rr_server_io_t)) {
      return;
   }
   rr_server_io_t *io = (rr_server_io_t *)data;

   if (strcmp(dict_get(io->message, "msg.type", ""), "receiver-directory") || strcmp(dict_get(io->message, "directory.provider", "kiwi"), "spyserver")) {
      return;
   }
   io->handled = true;
   io->result = true;
   const char *cmd = dict_get(io->message, "directory.cmd", "");
   const char *nonce = dict_get(io->message, "directory.request", "");

   if (strlen(nonce) > 64) {
      return;
   }
   complete_download();

   if (!strcmp(cmd, "status") || !strcmp(cmd, "list")) {
      if (!request.thread && time(NULL) >= next_fetch) {
         start_fetch(false);
      }
      respond(client, "status", nonce);

      if (strcmp(cmd, "list") || !snapshot) {
         return;
      }
      size_t len = strlen(snapshot), chunks = (len + DIR_CHUNK - 1) / DIR_CHUNK;

      if (chunks > 1024) {
         return;
      }
      /* Page the catalog: at most eight <=12KiB chunks per command. The receiver sends the next page only when explicitly requested, keeping large inventories
       * out of the control queue. */
      unsigned page = dict_get_uint(io->message, "directory.page", 0);

      if (page > 127 || (size_t)page * 8 >= chunks) {
         return;
      }
      size_t start = (size_t)page * 8;
      size_t stop = MIN(start + 8, chunks);

      for (size_t i = start; i < stop; i++) {
         size_t offset = i * DIR_CHUNK;
         size_t length = MIN(DIR_CHUNK, len - offset);
         char *encoded = g_base64_encode((const guchar *)snapshot + offset, length);
         dict *row = dict_new();

         if (!row) {
            g_free(encoded);
            break;
         }
         dict_add(row, "msg.type", "receiver-directory");
         dict_add(row, "directory.cmd", "chunk");
         dict_add(row, "directory.provider", "spyserver");
         dict_add(row, "directory.request", nonce);
         dict_add(row, "directory.digest", digest);
         dict_add_ullong(row, "directory.generation", generation);
         dict_add_uint(row, "directory.sequence", (unsigned)i);
         dict_add_uint(row, "directory.total", (unsigned)chunks);
         dict_add_uint(row, "directory.page", page);
         dict_add(row, "directory.encoding", "base64");
         dict_add(row, "directory.data", encoded);
         ws_send_dict(NULL, client, row, WEBSOCKET_OP_TEXT);
         dict_free(row);
         g_free(encoded);
      }
   } else if (!strcmp(cmd, "refresh")) {
      /* Never trust the frontend for authorization. Cached list/status remain
       * readable to all authenticated clients; only designated operators can
       * bypass the upstream TTL. */
      if (!client->user || !has_priv(client->user->uid, "owner|admin|kiwi.dir.refresh")) {
         dict *denied = dict_new();
         if (denied) {
            dict_add(denied, "msg.type", "receiver-directory");
            dict_add(denied, "directory.cmd", "denied");
            dict_add(denied, "directory.provider", "spyserver");
            dict_add(denied, "directory.request", nonce);
            dict_add(denied, "directory.error", "Owner, admin or kiwi.dir.refresh privilege required");
            ws_send_dict(NULL, client, denied, WEBSOCKET_OP_TEXT);
            dict_free(denied);
         }
         return;
      }
      /* Bypass the daily TTL, but coalesce concurrent requests and bound
       * deliberate repeats to avoid turning the directory into a fetch storm. */
      if (!request.thread && time(NULL) - last_attempt >= 60) {
         start_fetch(true);
      }
      respond(client, "status", nonce);
   }
}

static void poll_dir(const char *event, const char *data, rrconn_t *client, void *unused) {
   (void)event;
   (void)data;
   (void)client;
   (void)unused;
   complete_download();

   /* The server must refresh upstream without requiring a client to open the directory or press Refresh. This work runs in its existing worker. */
   if (db && !request.thread && time(NULL) >= next_fetch) {
      start_fetch(false);
   }
}

bool rrserver_receiver_spyserver_init(void) {
   const char *configured = cfg_get("receiver-directory.spyserver-cache");
   /* Expand configured paths before creating directories or opening SQLite. */
   db_path = configured && *configured ? expand_path(configured) : g_build_filename(g_get_user_cache_dir(), "rustyrig", "server-spyserver.sqlite3", NULL);

   if (!db_path || !g_path_is_absolute(db_path)) {
      g_free(db_path);
      db_path = NULL;
      Log(LOG_WARN, "receiver.spyserver", "Invalid receiver-directory cache path");

      return false;
   }
   char *parent = g_path_get_dirname(db_path);
   bool ok = !g_mkdir_with_parents(parent, 0700) && sqlite3_open(db_path, &db) == SQLITE_OK;
   g_free(parent);

   if (!ok) {
      Log(LOG_WARN, "receiver.spyserver", "Cannot open %s", db_path);

      return false;
   }
   g_chmod(db_path, 0600);

   if (sqlite3_exec(db,
                    "CREATE TABLE IF NOT EXISTS snapshots(id INTEGER PRIMARY KEY CHECK(id=1),source TEXT,payload TEXT,digest TEXT,generation INTEGER,fetched "
                    "INTEGER,next_fetch INTEGER,etag TEXT,modified TEXT)",
                    NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_stmt *stmt = NULL;

   if (sqlite3_prepare_v2(db, "SELECT source,payload,digest,generation,fetched,next_fetch,etag,modified FROM snapshots WHERE id=1", -1, &stmt, NULL) ==
          SQLITE_OK &&
       sqlite3_step(stmt) == SQLITE_ROW) {
      source_url = g_strdup((const char *)sqlite3_column_text(stmt, 0));
      snapshot = g_strdup((const char *)sqlite3_column_text(stmt, 1));
      generation = sqlite3_column_int64(stmt, 3);
      fetched_at = sqlite3_column_int64(stmt, 4);
      next_fetch = sqlite3_column_int64(stmt, 5);
      validator = g_strdup((const char *)sqlite3_column_text(stmt, 6));
      modified = g_strdup((const char *)sqlite3_column_text(stmt, 7));

      if (snapshot && !body_valid(snapshot, strlen(snapshot))) {
         Log(LOG_WARN, "receiver.spyserver", "Rejecting invalid persisted SDR catalog snapshot");
         g_clear_pointer(&snapshot, g_free);
         generation = 0;
         next_fetch = 0;
      }
      make_digest();
      published_at = publication_time(snapshot);
      g_autofree char *configured_url = rr_directory_source_url("spyserver", cfg_get("receiver-directory.spyserver-url"));

      if (snapshot && next_fetch > time(NULL) &&
          ((!source_url || g_strcmp0(configured_url, source_url)) || (published_at && publication_age(time(NULL)) > DIR_STALE))) {
         next_fetch = time(NULL); /* Revalidate stale/unverifiable or changed origins. */
      }

      if (snapshot) {
         Log(LOG_INFO, "receiver.spyserver", "Loaded server directory generation %llu from SQLite", (unsigned long long)generation);
      }
   }
   sqlite3_finalize(stmt);
   Log(LOG_INFO, "receiver.spyserver", "SDR directory cache %s: generation=%llu, fetched=%lld, upstream-published=%lld (%lld minutes old), next-check=%lld",
       db_path, (unsigned long long)generation, (long long)fetched_at, (long long)published_at, (long long)(publication_age(time(NULL)) / 60),
       (long long)next_fetch);
   event_on_binary(RR_SERVER_ROUTE_EVENT, request_handler, NULL);
   event_on("server.poll", poll_dir, NULL);

   return true;
}

void rrserver_receiver_spyserver_shutdown(void) {
   if (request.thread) {
      g_thread_join(request.thread);
      request.thread = NULL;
   }

   if (db) {
      sqlite3_close(db);
      db = NULL;
   }
   g_free(snapshot);
   snapshot = NULL;
   g_free(source_url);
   source_url = NULL;
   g_free(validator);
   validator = NULL;
   g_free(modified);
   modified = NULL;
   g_free(db_path);
   db_path = NULL;
}
