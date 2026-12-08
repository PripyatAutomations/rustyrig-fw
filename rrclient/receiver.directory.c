//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// RustyRig directory metadata service: no receiver probes or implicit streams.
#include "build_config.h" /* Application profile: VERSION and feature flags. */
#include <glib.h>
#include <sqlite3.h>
#include <errno.h>
#include <limits.h>
#include <glib/gstdio.h>
#include <curl/curl.h>
#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/json.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.favorite-groups.h>
#include <rrclient/config.layers.h>
#include <librustyaxe/config.h>
#include <rrclient/receiver.sources.h>
#include <rrclient/directory.sources.edit.h>
#include <rrclient/receiver.catalog.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/local.bridge.h>
#include <rrclient/connman.h>
#include <rrclient/rrclient.h>
#include <rrclient/database.h>

#define DIRECTORY_MAX_BODY (8 * 1024 * 1024)
#define DIRECTORY_MAX_ROWS 10000
#define DIRECTORY_INTERVAL (24 * 3600) /* One automatic upstream check each day. */
extern time_t now;
static GPtrArray *receivers;
static char *payload, *source, *etag, *modified;
static char *published_at;
static bool published_known;
static char last_fetch_error[512];
static time_t next_request;
static char status_text[512] = "No directory loaded. Import a list or configure a permitted mirror.";
static bool initialized;
static sqlite3 *cache_db;
static sqlite3 *preferences_db;
/* Directory cache and SQLite operations belong to the client core context, not GLib's process-default context (which runs GTK when threaded). */
static guint directory_attach_source(GSource *source) {
   guint id = g_source_attach(source, rrclient_core_context());
   g_source_unref(source);

   return id;
}

static guint completion_source, learn_source;
static GHashTable *pending_learn;
static GHashTable *manual_passwords, *manual_usernames;
static rr_event_token_t manual_add_token;
static void manual_add_request(const rr_event_message_t *message, void *unused);

struct directory_job {
   char *url, *etag, *modified;
   char *provider;
   char *proxy;
   GString *body;
   GPtrArray *parsed;
   char *response_etag, *response_modified;
   long status;
   time_t started;
   unsigned delay, retry_after;
   CURLcode result;
   gint done, cancel;
   GThread *thread;
};
static struct directory_job *job;
static bool force_openwebrx_next, force_openwebrx_after_kiwi;
static bool force_spyserver_next, force_spyserver_after_kiwi;
static bool force_fmdx_next, force_ubersdr_next, force_sdrlist_next, force_sdrx_next;

static void changed(void) {
   /* Log source status transitions at the model layer too: TUI users and
    * headless bug reports must not depend on an open GTK Directory tab. */
   static char last_logged_status[sizeof(status_text)];
   if (status_text[0] && strcmp(last_logged_status,status_text)) {
      g_strlcpy(last_logged_status,status_text,sizeof(last_logged_status));
      Log(strstr(status_text,"failed") || strstr(status_text,"Invalid") ||
          strstr(status_text,"Unable") || strstr(status_text,"error") ?
          LOG_WARN : LOG_INFO,"receiver.directory.status","%s",status_text);
   }
   event_emit("client.receiver-directory.changed", NULL, NULL);
}

static void receiver_free(gpointer value) {
   receiver_directory_entry_t *r = value;
   g_free(r->url);
   g_free(r->catalog);
   g_free(r->name);
   g_free(r->description);
   g_free(r->location);
   g_free(r->country);
   g_free(r->contact);
   g_free(r->antenna);
   g_free(r->hardware);
   g_free(r->grid);
   g_free(r->profile);
   g_free(r->profile_summary);
   g_free(r->properties);
   g_free(r->local_state);
   g_free(r->local_reason);
   g_free(r);
}

static char *field(dict *d, const char *key) {
   const char *text = dict_get(d, key, "");
   char *valid = g_utf8_make_valid(text ? text : "", -1);

   if (g_utf8_strlen(valid, -1) > 512) {
      *g_utf8_offset_to_pointer(valid, 512) = 0;
   }

   for (char *p = valid; *p; p++) {
      if ((unsigned char)*p < 32 || *p == 127) {
         *p = ' ';
      }
   }

   return valid;
}

static char *receiver_properties(dict *d, const char *prefix) {
   dict *one = dict_new();
   size_t n = strlen(prefix);
   int at = 0;
   const char *key;
   dict_value_t v;
   val_type_t t;
   while ((at = dict_enumerate_typed(d, at, &key, &v, &t)) >= 0) {
      if (strncmp(key, prefix, n) || key[n] != '.') {
         continue;
      }
      const char *name = key + n + 1;

      switch (t) {
         case VAL_STR: {
            dict_add(one, name, v.s);
            break;
         }
         case VAL_NULL: {
            dict_add_null(one, name);
            break;
         }
         case VAL_BOOL: {
            dict_add_bool(one, name, v.i != 0);
            break;
         }
         case VAL_INT: {
            dict_add_int(one, name, v.i);
            break;
         }
         case VAL_UINT: {
            dict_add_uint(one, name, v.ui);
            break;
         }
         case VAL_LONG: {
            dict_add_long(one, name, v.l);
            break;
         }
         case VAL_ULONG: {
            dict_add_ulong(one, name, v.ul);
            break;
         }
         case VAL_LLONG: {
            dict_add_llong(one, name, v.ll);
            break;
         }
         case VAL_ULLONG: {
            dict_add_ullong(one, name, v.ull);
            break;
         }
         case VAL_FLOAT: {
            dict_add_float(one, name, v.f);
            break;
         }
         case VAL_DOUBLE: {
            dict_add_double(one, name, v.d);
            break;
         }
         default: {
            break;
         }
      }
   }
   char *json = dict2json(one);
   dict_free(one);

   return json ? json : g_strdup("{}");
}

/* Country is optional in Kiwi's directory. Only infer from distinctive whole country names or unambiguous comma-delimited country codes. Don't guess a country
 * from a city, US state or amateur grid square. */
static char *country_from_text(const char *text) {
   static const struct {
      const char *name, *canonical;
   } names[] = {{"United States of America", "United States"},
                {"United States", "United States"},
                {"USA", "United States"},
                {"United Kingdom", "United Kingdom"},
                {"Great Britain", "United Kingdom"},
                {"Scotland", "United Kingdom"},
                {"Northern Ireland", "United Kingdom"},
                {"Canada", "Canada"},
                {"Australia", "Australia"},
                {"New Zealand", "New Zealand"},
                {"Germany", "Germany"},
                {"France", "France"},
                {"Italy", "Italy"},
                {"Spain", "Spain"},
                {"Portugal", "Portugal"},
                {"Netherlands", "Netherlands"},
                {"Belgium", "Belgium"},
                {"Switzerland", "Switzerland"},
                {"Austria", "Austria"},
                {"Denmark", "Denmark"},
                {"Sweden", "Sweden"},
                {"Norway", "Norway"},
                {"Finland", "Finland"},
                {"Iceland", "Iceland"},
                {"Ireland", "Ireland"},
                {"Poland", "Poland"},
                {"Czech Republic", "Czech Republic"},
                {"Czechia", "Czechia"},
                {"Slovakia", "Slovakia"},
                {"Hungary", "Hungary"},
                {"Romania", "Romania"},
                {"Bulgaria", "Bulgaria"},
                {"Greece", "Greece"},
                {"Croatia", "Croatia"},
                {"Slovenia", "Slovenia"},
                {"Serbia", "Serbia"},
                {"Ukraine", "Ukraine"},
                {"Estonia", "Estonia"},
                {"Latvia", "Latvia"},
                {"Lithuania", "Lithuania"},
                {"Turkey", "Turkey"},
                {"Türkiye", "Turkey"},
                {"Israel", "Israel"},
                {"Japan", "Japan"},
                {"China", "China"},
                {"Taiwan", "Taiwan"},
                {"South Korea", "South Korea"},
                {"India", "India"},
                {"Pakistan", "Pakistan"},
                {"Thailand", "Thailand"},
                {"Malaysia", "Malaysia"},
                {"Singapore", "Singapore"},
                {"Indonesia", "Indonesia"},
                {"Philippines", "Philippines"},
                {"Vietnam", "Vietnam"},
                {"South Africa", "South Africa"},
                {"Egypt", "Egypt"},
                {"Morocco", "Morocco"},
                {"Nigeria", "Nigeria"},
                {"Kenya", "Kenya"},
                {"Brazil", "Brazil"},
                {"Argentina", "Argentina"},
                {"Chile", "Chile"},
                {"Colombia", "Colombia"},
                {"Peru", "Peru"},
                {"Mexico", "Mexico"},
                {"Costa Rica", "Costa Rica"}};

   if (!text || !*text) {
      return NULL;
   }
   char *folded = g_utf8_casefold(text, -1);
   char *matched = NULL;

   for (unsigned i = 0; i < G_N_ELEMENTS(names); i++) {
      char *word = g_utf8_casefold(names[i].name, -1);
      size_t length = strlen(word);

      for (const char *p = folded; p && (p = strstr(p, word)); p += length) {
         /* Casefolded UTF-8: ASCII delimiters around complete names. */
         bool left = p == folded || !(g_ascii_isalnum((guchar)p[-1]) || (guchar)p[-1] >= 128);
         bool right = !p[length] || !(g_ascii_isalnum((guchar)p[length]) || (guchar)p[length] >= 128);

         if (left && right) {
            matched = g_strdup(names[i].canonical);
            break;
         }
      }

      g_free(word);

      if (matched) {
         break;
      }
   }

   g_free(folded);

   return matched;
}

static void infer_country(receiver_directory_entry_t *r, const char *description) {
   if (!r || (r->country && *r->country)) {
      return;
   }
   char *country = country_from_text(r->location);

   if (!country) {
      country = country_from_text(description);
   }

   if (country) {
      g_free(r->country);
      r->country = country;
   }
}

static long long integer(dict *d, const char *key, long long fallback) {
   return dict_get_llong(d, key, fallback);
}

static bool flag(dict *d, const char *key) {
   val_type_t type = dict_get_type(d, key);

   if (type == VAL_END || type == VAL_NULL) {
      return false;
   }

   if (type == VAL_BOOL) {
      return dict_get_bool(d, key, false);
   }
   const char *v = dict_get(d, key, NULL);

   return !v || (g_ascii_strcasecmp(v, "false") && g_ascii_strcasecmp(v, "no") && strcmp(v, "0"));
}

static void entry_key(char out[128], const char *prefix, const char *name) {
   g_snprintf(out, 128, "%s.%s", prefix, name);
}

static char *entry_field(dict *d, const char *prefix, const char *name) {
   char key[128];
   entry_key(key, prefix, name);

   return field(d, key);
}

static long long entry_integer(dict *d, const char *prefix, const char *name, long long fallback) {
   char key[128];
   entry_key(key, prefix, name);

   return integer(d, key, fallback);
}

static bool entry_flag(dict *d, const char *prefix, const char *name) {
   char key[128];
   entry_key(key, prefix, name);

   return flag(d, key);
}

static GUri *http_uri(const char *url) {
   if (!url || !*url || strlen(url) > 2048) {
      return NULL;
   }

   for (const char *p = url; *p; p++) {
      if ((unsigned char)*p <= 32 || *p == 127) {
         return NULL;
      }
   }

   GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);

   if (uri && (!g_uri_get_host(uri) || !*g_uri_get_host(uri) || g_uri_get_userinfo(uri) ||
               (g_ascii_strcasecmp(g_uri_get_scheme(uri), "http") && g_ascii_strcasecmp(g_uri_get_scheme(uri), "https")))) {
      g_uri_unref(uri);
      uri = NULL;
   }

   return uri;
}

/* rtl_tcp is the conventional endpoint spelling, but RFC3986/GUri
 * disallows underscores in schemes. Translate only for URI parsing;
 * persist and display the original rtl_tcp:// identity unchanged. */
static GUri *receiver_native_uri(const char *url) {
   if (url && g_str_has_prefix(url, "rtl_tcp://")) {
      char *valid = g_strconcat("rtl-tcp://", url + 10, NULL);
      GUri *uri = g_uri_parse(valid, G_URI_FLAGS_NONE, NULL);
      g_free(valid);
      return uri;
   }
   return url ? g_uri_parse(url, G_URI_FLAGS_NONE, NULL) : NULL;
}
static bool spyserver_url_valid(const char *url);
static bool rtl_tcp_url_valid(const char *url);
static char *canonical_url(const char *url) {
   if (spyserver_url_valid(url) || rtl_tcp_url_valid(url)) {
      return g_strdup(url);
   }
   GUri *uri = http_uri(url);

   if (!uri) {
      return NULL;
   }
   char *scheme = g_ascii_strdown(g_uri_get_scheme(uri), -1), *host = g_ascii_strdown(g_uri_get_host(uri), -1);
   const char *path = g_uri_get_path(uri);
   int port = g_uri_get_port(uri);

   if ((port == 80 && !strcmp(scheme, "http")) || (port == 443 && !strcmp(scheme, "https"))) {
      port = -1;
   }
   char *result = g_uri_join(G_URI_FLAGS_NONE, scheme, NULL, host, port, path && strcmp(path, "/") ? path : "", g_uri_get_query(uri), g_uri_get_fragment(uri));
   g_free(scheme);
   g_free(host);
   g_uri_unref(uri);

   return result;
}

static bool directory_url_allowed(const char *url) {
   GUri *uri = http_uri(url);

   if (!uri) {
      return false;
   }
   const char *host = g_uri_get_host(uri);
   char *lower = g_ascii_strdown(host, -1);
   bool loopback = !strcmp(lower, "localhost") || !strcmp(lower, "127.0.0.1") || !strcmp(lower, "::1");
   bool ok = (loopback || !g_ascii_strcasecmp(g_uri_get_scheme(uri), "https")) && strcmp(lower, "kiwisdr.com") && !g_str_has_suffix(lower, ".kiwisdr.com");
   g_free(lower);
   g_uri_unref(uri);

   return ok;
}

/* A server may expose unrelated 80m, 2m and broadcast profiles.
 * Store separate named passbands, never pretend they form a tunable range.
 * Profiles without an explicit identifier are informational only; their
 * display name is NOT a valid OpenWebRX selectprofile ID. */
static char *profile_summary(dict *json, const char *prefix, int *total) {
   GString *summary = g_string_sized_new(192);
   *total = 0;
   for (unsigned i = 0; i < 64; i++) {
      char key[180], base[140];
      g_snprintf(base, sizeof(base), "%s.profiles[%u]", prefix, i);
      g_snprintf(key, sizeof(key), "%s.name", base);
      if (dict_get_type(json, key) == VAL_END) {
         break;
      }
      const char *name = dict_get(json, key, "Profile");
      g_snprintf(key, sizeof(key), "%s.center_freq", base);
      long long center = dict_get_llong(json, key, 0);
      g_snprintf(key, sizeof(key), "%s.sample_rate", base);
      long long span = dict_get_llong(json, key, 0);
      if (span <= 0) {
         g_snprintf(key, sizeof(key), "%s.samp_rate", base);
         span = dict_get_llong(json, key, 0);
      }
      if (center <= 0 || span <= 0 || span > 1000000000LL || center < span / 2) {
         continue;
      }
      g_snprintf(key, sizeof(key), "%s.id", base);
      const char *id = dict_get(json, key, "");
      char *valid = g_utf8_make_valid(name, -1);
      for (char *p = valid; *p; p++) {
         if ((unsigned char)*p < 32 || *p == 127) {
            *p = ' ';
         }
      }
      if (summary->len) {
         g_string_append_c(summary, '\n');
      }
      g_string_append_printf(summary, "%.*s: %.6f–%.6f MHz", 70, valid, (double)(center - span / 2) / 1000000.0, (double)(center + span / 2) / 1000000.0);
      if (id && *id && strlen(id) < 160 && strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") == strlen(id)) {
         g_string_append_printf(summary, " (profile %s)", id);
      }
      g_free(valid);
      (*total)++;
   }
   return g_string_free(summary, FALSE);
}

/* SpyServer endpoints are not HTTP streams. Keep their native scheme
 * intact; only verified listings can populate these unconnectable rows. */
static bool spyserver_url_valid(const char *url) {
   if (!url || strlen(url) > 512 || !g_str_has_prefix(url, "spyserver://")) {
      return false;
   }
   GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
   if (!uri) {
      return false;
   }
   const char *host = g_uri_get_host(uri);
   int port = g_uri_get_port(uri);
   const char *path = g_uri_get_path(uri);
   bool ok = host && *host && port > 0 && port <= 65535 && !g_uri_get_userinfo(uri) && !g_uri_get_query(uri) && !g_uri_get_fragment(uri) &&
             (!path || !*path || !strcmp(path, "/"));
   g_uri_unref(uri);
   return ok;
}

static bool rtl_tcp_url_valid(const char *url) {
   if (!url || strlen(url) > 512 || !g_str_has_prefix(url, "rtl_tcp://")) {
      return false;
   }
   GUri *uri = receiver_native_uri(url);
   if (!uri) {
      return false;
   }
   const char *host = g_uri_get_host(uri);
   const char *path = g_uri_get_path(uri);
   int port = g_uri_get_port(uri);
   bool ok = host && *host && strlen(host) <= 253 && strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == strlen(host) &&
             (port == -1 || (port > 0 && port <= 65535)) && !g_uri_get_userinfo(uri) && !g_uri_get_query(uri) && !g_uri_get_fragment(uri) &&
             (!path || !*path || !strcmp(path, "/"));
   g_uri_unref(uri);
   return ok;
}

static GPtrArray *parse_kiwi(const char *data, size_t length) {
   if (!data || !length || length > DIRECTORY_MAX_BODY || memchr(data, 0, length)) {
      Log(LOG_WARN, "receiver.directory", "Directory schema rejected: absent, empty, oversized or embedded-NUL payload (bytes=%zu)", length);
      return NULL;
   }
   const char *begin = data;
   while (*begin && g_ascii_isspace(*begin)) {
      begin++;
   }

   if (*begin != '{') {
      Log(LOG_WARN, "receiver.directory", "Directory schema rejected: expected JSON object");
      return NULL;
   }
   dict *json = json2dict(data);

   if (!json) {
      Log(LOG_WARN, "receiver.directory", "Directory schema rejected: JSON parser failed");
      return NULL;
   }

   const char *provider = dict_get(json, "provider", "kiwi");
   if (integer(json, "schema", -1) != 1 || (strcmp(provider, "kiwi") && strcmp(provider, "openwebrx") && strcmp(provider, "spyserver") && strcmp(provider, "fmdx") && strcmp(provider, "ubersdr") && strcmp(provider, "sdrlist") && strcmp(provider, "receiverbook") && strcmp(provider, "sdrx") && strcmp(provider, "cqdx") && strcmp(provider, "receiverbook-kiwi")) ||
       !strstr(data, "\"receivers\"")) {
      Log(LOG_WARN, "receiver.directory", "Directory schema rejected: expected schema=1, supported provider and receivers array (schema=%lld, receivers key=%s)", (long long)integer(json, "schema", -1), strstr(data, "\"receivers\"") ? "present" : "absent");
      dict_free(json);

      return NULL;
   }
   GPtrArray *list = g_ptr_array_new_with_free_func(receiver_free);
   size_t count = 0, bad_driver = 0, bad_url = 0, web_only = 0;

   for (; count < DIRECTORY_MAX_ROWS; count++) {
      char prefix[64], urlkey[128];
      g_snprintf(prefix, sizeof(prefix), "receivers[%zu]", count);
      entry_key(urlkey, prefix, "url");

      if (dict_get_type(json, urlkey) == VAL_END) {
         break;
      }
      receiver_directory_entry_t *r = g_new0(receiver_directory_entry_t, 1);
      char driver_key[128];
      entry_key(driver_key, prefix, "driver");
      const char *driver = dict_get(json, driver_key, provider);
      if (strcmp(driver, "kiwi") && strcmp(driver, "openwebrx") && strcmp(driver, "spyserver") && strcmp(driver, "rtl_tcp") && strcmp(driver, "fmdx") && strcmp(driver, "ubersdr") && strcmp(driver, "sdrlist") && strcmp(driver, "novasdr") && strcmp(driver, "ubersdr")) {
         bad_driver++;
         g_free(r);
         continue;
      }
      r->driver = !strcmp(driver, "openwebrx") ? "openwebrx" : !strcmp(driver, "spyserver") ? "spyserver" : !strcmp(driver, "rtl_tcp") ? "rtl_tcp" : !strcmp(driver, "fmdx") ? "fmdx" : !strcmp(driver, "ubersdr") ? "ubersdr" : !strcmp(driver, "sdrlist") ? "sdrlist" : !strcmp(driver, "novasdr") ? "novasdr" : "kiwi";
      r->url = entry_field(json, prefix, "url");
      if (!strcmp(r->driver, "spyserver") || !strcmp(r->driver, "rtl_tcp")) {
         if ((!strcmp(r->driver, "spyserver") && !spyserver_url_valid(r->url)) || (!strcmp(r->driver, "rtl_tcp") && !rtl_tcp_url_valid(r->url))) {
            bad_url++;
            g_free(r->url);
            g_free(r);
            continue;
         }
      } else {
         GUri *uri = http_uri(r->url);
         if (!uri) {
            bad_url++;
            g_free(r->url);
            g_free(r);
            continue;
         }
         g_uri_unref(uri);
         char *normalized = canonical_url(r->url);
         g_free(r->url);
         r->url = normalized;
      }
      r->name = entry_field(json, prefix, "name");
      r->location = entry_field(json, prefix, "loc");
      r->country = entry_field(json, prefix, "country");
      r->contact = entry_field(json, prefix, "contact");

      if (!*r->contact) {
         g_free(r->contact);
         r->contact = entry_field(json, prefix, "email");
      }
      r->antenna = entry_field(json, prefix, "antenna");
      r->hardware = entry_field(json, prefix, "sdr_hw");
      r->grid = entry_field(json, prefix, "grid");
      r->profile = entry_field(json, prefix, "profile");
      r->users = CLAMP(entry_integer(json, prefix, "users", 0), 0, INT_MAX);
      r->users_max = CLAMP(entry_integer(json, prefix, "users_max", 0), 0, INT_MAX);
      /* API opt-in is provider policy, not a display field: reject a
       * quoted number instead of silently coercing untrusted JSON text. */
      char ext_api_key[128];
      entry_key(ext_api_key, prefix, "ext_api");
      val_type_t api_type = dict_get_type(json, ext_api_key);
      bool numeric_api =
         api_type == VAL_INT || api_type == VAL_UINT || api_type == VAL_LONG || api_type == VAL_ULONG || api_type == VAL_LLONG || api_type == VAL_ULLONG;
      r->ext_api = numeric_api ? CLAMP(entry_integer(json, prefix, "ext_api", -1), -1, INT_MAX) : -1;
      if (!strcmp(r->driver, "spyserver") && !strcmp(provider, "spyserver")) {
         r->ext_api = 0; /* Public SpyServer metadata does not grant receiver control. */
      }
      r->offline = entry_flag(json, prefix, "offline");
      r->flagged = entry_flag(json, prefix, "flagged");
      long long low = entry_integer(json, prefix, "bands[0]", -1), high = entry_integer(json, prefix, "bands[1]", -1);

      if (low >= 0 && high > low) {
         r->low_hz = low;
         r->high_hz = high;
      }
      r->properties = receiver_properties(json, prefix);
      if (!strcmp(r->driver, "openwebrx")) {
         r->profile_summary = profile_summary(json, prefix, &r->profile_count);
         if (r->profile_count > 1) {
            /* Do not advertise disjoint hardware profiles as one VFO range. */
            r->low_hz = 0;
            r->high_hz = 0;
         }
      }
      char *description = entry_field(json, prefix, "description");

      if (!*description) {
         g_free(description);
         description = entry_field(json, prefix, "desc");
      }
      infer_country(r, description);
      r->description = description;
      if (r->ext_api == 0) web_only++;
      g_ptr_array_add(list, r);
   }

   if (count == DIRECTORY_MAX_ROWS) {
      char extra[128];
      entry_key(extra, "receivers[10000]", "url");

      if (dict_get_type(json, extra) != VAL_END) {
         Log(LOG_WARN, "receiver.directory", "Directory schema rejected: receiver row limit exceeded");
         g_ptr_array_free(list, TRUE);
         dict_free(json);

         return NULL;
      }
   }
   /* Parsing cached single-record rows is routine; don't emit hundreds of
    * identical INFO entries after every directory refresh. */
   if (count > 1 || bad_driver || bad_url) {
      Log(LOG_INFO, "receiver.directory", "Directory parsed: provider=%s rows=%zu accepted=%u unsupported-driver=%zu invalid-url=%zu web-only=%zu",
          provider, count, list->len, bad_driver, bad_url, web_only);
   }
   dict_free(json);

   return list;
}

/* Provider dispatch is intentionally separate from transport/cache/UI. Add other WebSDR adapters here with their own schema and operator-policy rules. */
static GPtrArray *parse(const char *data, size_t length) {
   return parse_kiwi(data, length);
}

bool receiver_directory_entry_web_only(const receiver_directory_entry_t *r) {
   return r && r->ext_api == 0;
}

bool receiver_directory_entry_listed_available(const receiver_directory_entry_t *r) {
   if (!r || !r->driver || receiver_directory_entry_web_only(r) || r->flagged || r->offline || r->deleted ||
       (r->local_state && strcmp(r->local_state, "unknown") && strcmp(r->local_state, "good"))) {
      return false;
   }
   /* The default directory filter hides Kiwi/OpenWebRX receivers with
    * fewer API slots than their advertised total user capacity. They may
    * still be connected by an explicit operator action: can_retry() and
    * accessible() intentionally do not inherit this visibility filter.
    * Favorites also bypass the listing filter in the UI. */
   if ((!strcmp(r->driver, "kiwi") || !strcmp(r->driver, "openwebrx")) &&
       r->users_max > 0 && r->ext_api > 0 && r->ext_api < r->users_max) {
      return false;
   }
   if (!strcmp(r->driver, "spyserver")) {
      return true; /* Public metadata, including browser-only receivers. */
   }
   return receiver_directory_entry_accessible(r);
}

bool receiver_directory_entry_can_retry(const receiver_directory_entry_t *r) {
   return r && !receiver_directory_entry_web_only(r) && r->driver &&
          (!strcmp(r->driver, "kiwi") || !strcmp(r->driver, "openwebrx") || !strcmp(r->driver, "fmdx") || !strcmp(r->driver, "novasdr") || !strcmp(r->driver, "ubersdr") ||
           ((!strcmp(r->driver, "rtl_tcp") || !strcmp(r->driver, "spyserver")) && r->manual)) &&
          r->ext_api > 0 && !r->flagged && !r->deleted && (!r->local_state || strcmp(r->local_state, "restricted"));
}

bool receiver_directory_entry_accessible(const receiver_directory_entry_t *r) {
   return receiver_directory_entry_can_retry(r) && !r->offline && (!r->local_state || !strcmp(r->local_state, "unknown") || !strcmp(r->local_state, "good"));
}

char *receiver_directory_bridge_config(const receiver_directory_entry_t *r) {
   if (!receiver_directory_entry_accessible(r)) {
      return NULL;
   }
   bool rtl = !strcmp(r->driver, "rtl_tcp");
   bool spy = !strcmp(r->driver, "spyserver");
   GUri *uri = ((rtl && rtl_tcp_url_valid(r->url)) || (spy && spyserver_url_valid(r->url))) ? receiver_native_uri(r->url) : http_uri(r->url);
   if (!uri) {
      return NULL;
   }
   const char *host = g_uri_get_host(uri), *path = g_uri_get_path(uri);
   const char *scheme = g_uri_get_scheme(uri);
   bool kiwi = !strcmp(r->driver, "kiwi");
   bool fmdx = !strcmp(r->driver, "fmdx");
   bool nova = !strcmp(r->driver, "novasdr");
   bool uber = !strcmp(r->driver, "ubersdr");
   bool secure = !g_ascii_strcasecmp(scheme, "https");

   for (const char *p = host; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '.' && *p != '-') {
         g_uri_unref(uri);
         return NULL;
      }
   }
   if ((kiwi && secure) || strchr(host, ':') || (path && *path && strcmp(path, "/")) || g_uri_get_query(uri) || g_uri_get_fragment(uri)) {
      g_uri_unref(uri);
      return NULL;
   }
   const char *profile = r->profile ? r->profile : "";
   if (*profile && (kiwi || strspn(profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") != strlen(profile))) {
      g_uri_unref(uri);
      return NULL;
   }
   int port = g_uri_get_port(uri);
   if (port < 0) {
      port = rtl ? 1234 : spy ? 5555 : secure ? 443 : 80;
   }
   char *coverage =
      r->high_hz ? g_strdup_printf("rx-min-hz = %" G_GUINT64_FORMAT "\nrx-max-hz = %" G_GUINT64_FORMAT "\n", r->low_hz, r->high_hz) : g_strdup("");
   char *config = g_strdup_printf("; Receiver-selected SDR; operator limits still apply.\n"
                                  "[bridge:receiver-selected]\nenabled = true\ndriver = %s\n"
                                  "host = %s\nport = %d\nsecure = %s\n"
                                  "profile = %s\nrig = receiver-selected\n"
                                  "%srx-modes = %s\nrx-audio = true\ntx-supported = false\n",
                                  r->driver, host, port, secure ? "true" : "false", profile, coverage,
                                  uber           ? "USB LSB AM SAM FM CWU CWL"
                                  : nova           ? "USB LSB AM FM SAM"
                                  : fmdx      ? "WFM"
                                  : kiwi       ? "USB USN LSB LSN AM AMN AMW SAM SAL SAU SAS QAM CW CWN NBFM NNFM IQ"
                                  : (rtl || spy) ? "AM NFM FM USB LSB CW"
                                                 : "USB LSB AM NFM WFM CW");
   g_free(coverage);
   g_uri_unref(uri);
   return config;
}

static char *cache_path(void) {
   const char *configured = cfg_get("receiver-directory.cache");

   /* Cache paths are user-configurable. Never pass a literal ~/ prefix to mkdir/sqlite: GLib path helpers do not expand shell syntax. */
   return configured && *configured ? expand_path(configured) : g_build_filename(g_get_user_cache_dir(), "rustyrig", "receivers.sqlite3", NULL);
}

/* Separate connection to client.db keeps directory transactions isolated
 * from unrelated settings writes. */
static char *preferences_path(void) {
#ifdef RR_DIRECTORY_TEST_PREFERENCES_PATH
   return RR_DIRECTORY_TEST_PREFERENCES_PATH();
#else
   return g_build_filename(g_get_user_state_dir(), "rustyrig", "client.db", NULL);
#endif
}

static bool migrate_preferences(void) {
   if (!cache_db || !preferences_db) {
      return false;
   }
   const char *queries[] = {"SELECT url FROM receiver_favorites", "SELECT url,state,reason,updated_at FROM receiver_state",
                            "SELECT url,last_connected FROM receiver_connections"};
   const char *inserts[] = {"INSERT OR IGNORE INTO receiver_favorites VALUES(?)", "INSERT OR IGNORE INTO receiver_state VALUES(?,?,?,?)",
                            "INSERT OR IGNORE INTO receiver_connections VALUES(?,?)"};
   if (sqlite3_exec(preferences_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_stmt *check = NULL;
   bool ok = sqlite3_prepare_v2(preferences_db, "SELECT 1 FROM receiver_preference_migration WHERE id=1", -1, &check, NULL) == SQLITE_OK;
   int status = ok ? sqlite3_step(check) : SQLITE_ERROR;
   sqlite3_finalize(check);
   if (status == SQLITE_ROW) {
      return sqlite3_exec(preferences_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   ok = ok && status == SQLITE_DONE;
   for (unsigned i = 0; ok && i < G_N_ELEMENTS(queries); i++) {
      sqlite3_stmt *read = NULL, *write = NULL;
      ok = sqlite3_prepare_v2(cache_db, queries[i], -1, &read, NULL) == SQLITE_OK &&
           sqlite3_prepare_v2(preferences_db, inserts[i], -1, &write, NULL) == SQLITE_OK;
      int rc = SQLITE_DONE;
      while (ok && (rc = sqlite3_step(read)) == SQLITE_ROW) {
         for (int col = 0; ok && col < sqlite3_column_count(read); col++) {
            ok = sqlite3_bind_value(write, col + 1, sqlite3_column_value(read, col)) == SQLITE_OK;
         }
         if (ok) {
            ok = sqlite3_step(write) == SQLITE_DONE;
         }
         sqlite3_reset(write);
         sqlite3_clear_bindings(write);
      }
      ok = ok && rc == SQLITE_DONE;
      sqlite3_finalize(read);
      sqlite3_finalize(write);
   }
   if (ok) {
      ok = sqlite3_exec(preferences_db, "INSERT INTO receiver_preference_migration VALUES(1);COMMIT;", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(preferences_db, "ROLLBACK", NULL, NULL, NULL);
   }
   return ok;
}

static void open_preferences(void) {
   char *path = preferences_path();
   char *parent = g_path_get_dirname(path);
   if (g_mkdir_with_parents(parent, 0700) == 0 &&
       sqlite3_open_v2(path, &preferences_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL) == SQLITE_OK) {
      g_chmod(path, 0600);
      sqlite3_busy_timeout(preferences_db, 2000);
      if (sqlite3_exec(preferences_db,
                       "CREATE TABLE IF NOT EXISTS receiver_favorites(url TEXT PRIMARY KEY);"
                       "CREATE TABLE IF NOT EXISTS receiver_state(url TEXT PRIMARY KEY,state TEXT NOT NULL CHECK(state IN "
                       "('unknown','unreachable','restricted','good')),reason TEXT NOT NULL,updated_at INTEGER NOT NULL);"
                       "CREATE TABLE IF NOT EXISTS receiver_connections(url TEXT PRIMARY KEY,last_connected INTEGER NOT NULL);"
                       "CREATE TABLE IF NOT EXISTS receiver_preference_migration(id INTEGER PRIMARY KEY CHECK(id=1));",
                       NULL, NULL, NULL) == SQLITE_OK) {
         if (cache_db && !migrate_preferences()) {
            Log(LOG_WARN, "receiver.directory", "SDR preference migration failed; will retry on restart");
         } else {
            g_free(parent);
            g_free(path);
            return;
         }
      }
   }
   Log(LOG_WARN, "receiver.directory", "Cannot open persistent SDR preferences in %s", path);
   if (preferences_db) {
      sqlite3_close(preferences_db);
      preferences_db = NULL;
   }
   g_free(parent);
   g_free(path);
}

/* Per-provider refresh state. Keeping this separate from directory_cache
 * prevents an OpenWebRX check from resetting the independent Kiwi deadline.
 * Persist the attempt BEFORE starting HTTP, including on failures/restarts. */
static char *spyserver_directory_url(void) {
   return rr_directory_source_url("spyserver", "https://airspy.com/directory/status.json");
}
static char *openwebrx_directory_url(void) {
   const char *url = g_getenv("RRCLIENT_OPENWEBRX_DIRECTORY_URL");
   return url && *url ? g_strdup(url) : rr_directory_source_url("openwebrx", cfg_get("receiver-directory.openwebrx-url"));
}
static char *fmdx_directory_url(void) {
   return rr_directory_source_url("fmdx", "https://servers.fmdx.org/api/");
}
static char *sdrlist_directory_url(void) {
   return rr_directory_source_url("sdrlist", "https://sdr-list.xyz/api/v1/receivers");
}
static char *sdrx_directory_url(void) {
   return rr_directory_source_url("sdrx", ""); /* disabled unless explicitly re-enabled */
}
static char *ubersdr_directory_url(void) {
   return rr_directory_source_url("ubersdr", "https://instances.ubersdr.org/api/instances");
}
static char *kiwi_directory_url(void) {
   const char *url = g_getenv("RRCLIENT_RECEIVER_DIRECTORY_URL");
   return url && *url ? g_strdup(url) : rr_directory_source_url("kiwi", cfg_get("receiver-directory.url"));
}
/* Back off failed feeds for one hour; a failed attempt must not make an
 * empty directory look fresh for an entire day. */
#define DIRECTORY_FAILURE_RETRY (60 * 60)
static time_t provider_next_request(const char *provider, const char *url) {
   (void)url;
   if (!cache_db) {
      return LLONG_MAX;
   }
   sqlite3_stmt *statement = NULL;
   time_t due = 0;
   if (sqlite3_prepare_v2(cache_db, "SELECT source,next_request,last_attempt,last_success FROM directory_provider_cache WHERE provider=?", -1, &statement, NULL) == SQLITE_OK) {
      sqlite3_bind_text(statement, 1, provider, -1, SQLITE_TRANSIENT);
      if (sqlite3_step(statement) == SQLITE_ROW) {
         /* An automatic source URL change must not bypass the per-provider
          * 24-hour request limit. Force Refresh explicitly may do so. */
         due = (time_t)sqlite3_column_int64(statement, 1);
         time_t attempted = (time_t)sqlite3_column_int64(statement, 2);
         time_t succeeded = (time_t)sqlite3_column_int64(statement, 3);
         if (!succeeded && attempted && strcmp(provider, "receiverbook")) {
            time_t retry = attempted + DIRECTORY_FAILURE_RETRY;
            if (retry < due) due = retry;
         }
      }
   }
   sqlite3_finalize(statement);
   return due;
}
/* Explicit Update may retry an uncached source, but never hammer it with
 * repeated clicks. Receiverbook keeps its strict daily policy. */
static bool provider_manual_retry_allowed(const char *provider) {
   if (!strcmp(provider, "receiverbook")) return false;
   if (!cache_db) return false;
   sqlite3_stmt *stmt = NULL;
   bool allowed = true;
   if (sqlite3_prepare_v2(cache_db,
       "SELECT last_attempt,last_success FROM directory_provider_cache WHERE provider=?",
       -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, provider, -1, SQLITE_TRANSIENT);
      if (sqlite3_step(stmt) == SQLITE_ROW) {
         time_t attempt = (time_t)sqlite3_column_int64(stmt, 0);
         time_t success = (time_t)sqlite3_column_int64(stmt, 1);
         allowed = !success && (!attempt || time(NULL) - attempt >= 60);
      }
   }
   sqlite3_finalize(stmt);
   return allowed;
}
static bool provider_record_attempt(const char *provider, const char *url, time_t next) {
   if (!cache_db) {
      return false;
   }
   sqlite3_stmt *statement = NULL;
   bool ok = sqlite3_prepare_v2(cache_db,
                                "INSERT INTO directory_provider_cache(provider,source,next_request,last_attempt)"
                                " VALUES(?,?,?,?) ON CONFLICT(provider) DO UPDATE SET "
                                "source=excluded.source,next_request=excluded.next_request,"
                                "last_attempt=excluded.last_attempt",
                                -1, &statement, NULL) == SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(statement, 1, provider, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(statement, 2, url, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(statement, 3, next);
      sqlite3_bind_int64(statement, 4, time(NULL));
      ok = sqlite3_step(statement) == SQLITE_DONE;
   }
   sqlite3_finalize(statement);
   return ok;
}
static void provider_record_success(const char *provider, const char *url, const char *json, size_t size) {
   if (!cache_db) {
      return;
   }
   sqlite3_stmt *statement = NULL;
   if (sqlite3_prepare_v2(cache_db,
                          "UPDATE directory_provider_cache SET payload=?,last_success=?"
                          " WHERE provider=? AND source=?",
                          -1, &statement, NULL) == SQLITE_OK) {
      sqlite3_bind_text(statement, 1, json, (int)size, SQLITE_TRANSIENT);
      sqlite3_bind_int64(statement, 2, time(NULL));
      sqlite3_bind_text(statement, 3, provider, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(statement, 4, url, -1, SQLITE_TRANSIENT);
      if (sqlite3_step(statement) != SQLITE_DONE) {
         Log(LOG_WARN, "receiver.directory", "Cannot persist %s directory payload", provider);
      }
   }
   sqlite3_finalize(statement);
}
static void cache_write(void) {
   if (!cache_db) {
      return;
   }
   sqlite3_stmt *statement = NULL;

   if (sqlite3_prepare_v2(cache_db, "INSERT OR REPLACE INTO directory_cache VALUES(1,?,?,?,?,?)", -1, &statement, NULL) == SQLITE_OK) {
      sqlite3_bind_text(statement, 1, source ? source : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(statement, 2, payload ? payload : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(statement, 3, etag ? etag : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(statement, 4, modified ? modified : "", -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(statement, 5, next_request);

      if (sqlite3_step(statement) != SQLITE_DONE) {
         Log(LOG_WARN, "receiver.directory", "Cannot save directory cache: %s", sqlite3_errmsg(cache_db));
      }
   }
   sqlite3_finalize(statement);
}

static const char *detail_keys[] = {"name", "location", "contact", "antenna", "hardware", "grid", "profile", "low_hz", "high_hz", "ext_api"};
static bool detail_set(const char *url, const char *key, const char *value, bool live, time_t stamp) {
   if (!cache_db || !url || !key) {
      return false;
   }

   if (!value || !*value) {
      return true;
   }
   sqlite3_stmt *statement = NULL;
   const char *sql = "INSERT INTO receiver_details VALUES(?,?,?,?,?) ON CONFLICT(url,key) DO UPDATE SET "
                     "value=excluded.value,origin=excluded.origin,updated_at=excluded.updated_at "
                     "WHERE (excluded.origin='live' AND (receiver_details.origin!='live' OR excluded.updated_at>=receiver_details.updated_at)) OR "
                     "(excluded.origin='directory' AND receiver_details.origin!='live')";
   bool ok = sqlite3_prepare_v2(cache_db, sql, -1, &statement, NULL) == SQLITE_OK;

   if (ok) {
      ok = sqlite3_bind_text(statement, 1, url, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_bind_text(statement, 2, key, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
           sqlite3_bind_text(statement, 3, value, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
           sqlite3_bind_text(statement, 4, live ? "live" : "directory", -1, SQLITE_STATIC) == SQLITE_OK &&
           sqlite3_bind_int64(statement, 5, stamp) == SQLITE_OK && sqlite3_step(statement) == SQLITE_DONE;
   }
   sqlite3_finalize(statement);

   return ok;
}

static void apply_details(receiver_directory_entry_t *r, sqlite3_stmt *statement) {
   if (!statement) {
      return;
   }
   sqlite3_bind_text(statement, 1, r->url, -1, SQLITE_TRANSIENT);
   while (sqlite3_step(statement) == SQLITE_ROW) {
      const char *key = (const char *)sqlite3_column_text(statement, 0);
      const char *value = (const char *)sqlite3_column_text(statement, 1);
      char **field = !strcmp(key, "name")       ? &r->name
                     : !strcmp(key, "location") ? &r->location
                     : !strcmp(key, "contact")  ? &r->contact
                     : !strcmp(key, "antenna")  ? &r->antenna
                     : !strcmp(key, "hardware") ? &r->hardware
                     : !strcmp(key, "grid")     ? &r->grid
                     : !strcmp(key, "profile")  ? &r->profile
                                                : NULL;

      if (field) {
         g_free(*field);
         *field = g_strdup(value);
      } else if (!strcmp(key, "low_hz")) {
         r->low_hz = g_ascii_strtoull(value, NULL, 10);
      } else if (!strcmp(key, "high_hz")) {
         r->high_hz = g_ascii_strtoull(value, NULL, 10);
      } else if (!strcmp(key, "ext_api")) {
         r->ext_api = CLAMP(g_ascii_strtoll(value, NULL, 10), -1, INT_MAX);
      }

      if (!strcmp((const char *)sqlite3_column_text(statement, 2), "live")) {
         r->learned_at = MAX(r->learned_at, sqlite3_column_int64(statement, 3));
      }
   }
   sqlite3_reset(statement);
   sqlite3_clear_bindings(statement);
}

static void reload_records(void) {
   if (!cache_db) {
      return;
   }
   sqlite3_stmt *statement = NULL;

   if (sqlite3_prepare_v2(
          cache_db, "SELECT record,last_seen,deleted,offline,provider,missing_upstream FROM receiver_records ORDER BY deleted,last_seen DESC,url LIMIT 10000",
          -1, &statement, NULL) != SQLITE_OK) {
      return;
   }
   /* Reuse one detail query for all rows rather than preparing a new SQL statement for every receiver during initial cache load. */
   sqlite3_stmt *details = NULL;

   if (sqlite3_prepare_v2(cache_db, "SELECT key,value,origin,updated_at FROM receiver_details WHERE url=?", -1, &details, NULL) != SQLITE_OK) {
      details = NULL;
   }
   GPtrArray *list = g_ptr_array_new_with_free_func(receiver_free);
   while (sqlite3_step(statement) == SQLITE_ROW) {
      const char *record = (const char *)sqlite3_column_text(statement, 0);
      char *wrapped = g_strdup_printf(
         "{\"schema\":1,\"provider\":\"%s\",\"receivers\":[%s]}",
         !g_strcmp0((const char *)sqlite3_column_text(statement, 4), "manual") ? "kiwi" : (const char *)sqlite3_column_text(statement, 4), record);
      GPtrArray *entry = parse(wrapped, strlen(wrapped));

      if (entry && entry->len == 1) {
         receiver_directory_entry_t *r = g_ptr_array_steal_index(entry, 0);
         const char *provider = (const char *)sqlite3_column_text(statement, 4);
         r->catalog = g_strdup(provider ? provider : "");
         r->manual = !g_strcmp0(provider, "manual");
         r->last_seen = sqlite3_column_int64(statement, 1);
         r->deleted = sqlite3_column_int(statement, 2);
         r->offline = sqlite3_column_int(statement, 3);
         r->missing_upstream = sqlite3_column_int(statement, 5) != 0;
         apply_details(r, details);
         infer_country(r, NULL);
         g_ptr_array_add(list, r);
      }

      if (entry) {
         g_ptr_array_free(entry, TRUE);
      }
      g_free(wrapped);
   }
   sqlite3_finalize(statement);
   sqlite3_finalize(details);
   g_ptr_array_free(receivers, TRUE);
   receivers = list;
}

static void merge_records(const char *refreshed_provider) {
   if (!cache_db) {
      return;
   }

   if (sqlite3_exec(cache_db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_exec(cache_db, "ROLLBACK", NULL, NULL, NULL);
      Log(LOG_WARN, "receiver.directory", "Cannot merge directory cache: %s", sqlite3_errmsg(cache_db));

      return;
   }
   sqlite3_stmt *statement = NULL;
   const char *provider = refreshed_provider && *refreshed_provider ? refreshed_provider : "kiwi";

   bool ok = sqlite3_prepare_v2(
                cache_db, "UPDATE receiver_records SET missing_upstream=1,deleted=CASE WHEN pinned=1 THEN 0 ELSE 1 END WHERE provider=? AND provider!='manual'",
                -1, &statement, NULL) == SQLITE_OK;

   if (ok) {
      ok = sqlite3_bind_text(statement, 1, provider, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(statement) == SQLITE_DONE;
   }
   sqlite3_finalize(statement);
   statement = NULL;
   if (ok) {
      ok =
         sqlite3_prepare_v2(
            cache_db,
            "INSERT INTO receiver_records(url,record,last_seen,deleted,offline,provider,missing_upstream) VALUES(?,?,?,0,?,?,0) ON CONFLICT(url) DO UPDATE SET "
            "record=excluded.record,last_seen=MAX(receiver_records.last_seen,excluded.last_seen),deleted=0,offline=excluded.offline,provider=excluded.provider,"
            "missing_upstream=0 WHERE receiver_records.provider!='manual'",
            -1, &statement, NULL) == SQLITE_OK;
   }

   /* A public catalog must not replace a manually entered receiver's
    * operator-maintained name or details even when URLs collide. */
   sqlite3_stmt *is_manual = NULL;
   if (ok) {
      ok = sqlite3_prepare_v2(cache_db, "SELECT 1 FROM receiver_records WHERE url=? AND provider='manual'", -1, &is_manual, NULL) == SQLITE_OK;
   }
   for (guint i = 0; ok && i < receivers->len; i++) {
      receiver_directory_entry_t *r = g_ptr_array_index(receivers, i);
      ok = sqlite3_bind_text(statement, 1, r->url, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
           sqlite3_bind_text(statement, 2, r->properties, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_bind_int64(statement, 3, now) == SQLITE_OK &&
           sqlite3_bind_int(statement, 4, r->offline) == SQLITE_OK && sqlite3_bind_text(statement, 5, provider, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
           sqlite3_step(statement) == SQLITE_DONE;
      sqlite3_reset(statement);
      sqlite3_clear_bindings(statement);
      sqlite3_bind_text(is_manual, 1, r->url, -1, SQLITE_TRANSIENT);
      bool keep_local = sqlite3_step(is_manual) == SQLITE_ROW;
      sqlite3_reset(is_manual);
      sqlite3_clear_bindings(is_manual);
      /* Provider API opt-out takes precedence over manually learned metadata.
       * Preserve the operator's name and other details, but permanently
       * carry forward explicit web-only policy even for older manual entries. */
      if (receiver_directory_entry_web_only(r)) {
         if (!detail_set(r->url, "ext_api", "0", true, now)) {
            ok = false;
         }
      }
      if (keep_local) {
         continue;
      }
      const char *values[] = {r->name, r->location, r->contact, r->antenna, r->hardware, r->grid};

      for (unsigned key = 0; key < G_N_ELEMENTS(values); key++) {
         if (!detail_set(r->url, detail_keys[key], values[key], false, now)) {
            ok = false;
         }
      }

      if (r->high_hz) {
         char low[32], high[32];
         g_snprintf(low, sizeof(low), "%" G_GUINT64_FORMAT, r->low_hz);
         g_snprintf(high, sizeof(high), "%" G_GUINT64_FORMAT, r->high_hz);

         if (!detail_set(r->url, "low_hz", low, false, now)) {
            ok = false;
         }

         if (!detail_set(r->url, "high_hz", high, false, now)) {
            ok = false;
         }
      }
   }

   sqlite3_finalize(statement);
   sqlite3_finalize(is_manual);

   if (!ok) {
      sqlite3_exec(cache_db, "ROLLBACK", NULL, NULL, NULL);
      Log(LOG_WARN, "receiver.directory", "Directory cache merge failed; preserving previous records");

      return;
   }
   // Keep historical offline/missing entries until absent for ninety days.
   char *purge = sqlite3_mprintf(
      "DELETE FROM receiver_details WHERE url IN(SELECT url FROM receiver_records WHERE deleted=1 AND pinned=0 AND provider!='manual' AND last_seen<%lld);"
      "DELETE FROM receiver_records WHERE deleted=1 AND pinned=0 AND provider!='manual' AND last_seen<%lld;COMMIT;",
      (long long)now - 90 * 86400, (long long)now - 90 * 86400);

   if (!purge || sqlite3_exec(cache_db, purge, NULL, NULL, NULL) != SQLITE_OK) {
      Log(LOG_WARN, "receiver.directory", "Directory cache purge/commit failed: %s", sqlite3_errmsg(cache_db));
      sqlite3_exec(cache_db, "ROLLBACK", NULL, NULL, NULL);
      sqlite3_free(purge);

      return;
   }
   sqlite3_free(purge);
   reload_records();
}

/* Favorite protection lives with cached receiver records so a mirror
 * refresh cannot delete or age-purge entries selected by the operator. */
static bool receiver_record_pin(const char *url, bool favorite) {
   if (!cache_db || !url) {
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   bool ok = sqlite3_prepare_v2(cache_db,
                                "UPDATE receiver_records SET pinned=CASE WHEN provider='manual' THEN 1 ELSE ? END,"
                                "deleted=CASE WHEN ? THEN 0 ELSE deleted END WHERE url=?",
                                -1, &stmt, NULL) == SQLITE_OK;
   if (ok) {
      sqlite3_bind_int(stmt, 1, favorite ? 1 : 0);
      sqlite3_bind_int(stmt, 2, favorite ? 1 : 0);
      sqlite3_bind_text(stmt, 3, url, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);
   return ok;
}

static void restore_states(void) {
   if (!preferences_db) {
      return;
   }
   /* Scan each metadata table once rather than performing three indexed
    * queries per receiver. Keep all local marks separate from mirror data. */
   GHashTable *by_url = g_hash_table_new(g_str_hash, g_str_equal);
   for (guint i = 0; i < receivers->len; i++) {
      receiver_directory_entry_t *r = g_ptr_array_index(receivers, i);
      g_clear_pointer(&r->local_state, g_free);
      g_clear_pointer(&r->local_reason, g_free);
      r->state_updated = r->last_connected = 0;
      r->favorite = false;
      g_hash_table_insert(by_url, r->url, r);
   }
   sqlite3_stmt *statement = NULL;
   if (sqlite3_prepare_v2(preferences_db, "SELECT url,state,reason,updated_at FROM receiver_state", -1, &statement, NULL) == SQLITE_OK) {
      while (sqlite3_step(statement) == SQLITE_ROW) {
         receiver_directory_entry_t *r = g_hash_table_lookup(by_url, sqlite3_column_text(statement, 0));
         if (r) {
            r->local_state = g_strdup((const char *)sqlite3_column_text(statement, 1));
            r->local_reason = g_strdup((const char *)sqlite3_column_text(statement, 2));
            r->state_updated = sqlite3_column_int64(statement, 3);
         }
      }
   }
   sqlite3_finalize(statement);
   statement = NULL;
   if (sqlite3_prepare_v2(preferences_db, "SELECT url,last_connected FROM receiver_connections", -1, &statement, NULL) == SQLITE_OK) {
      while (sqlite3_step(statement) == SQLITE_ROW) {
         receiver_directory_entry_t *r = g_hash_table_lookup(by_url, sqlite3_column_text(statement, 0));
         if (r) {
            r->last_connected = sqlite3_column_int64(statement, 1);
         }
      }
   }
   sqlite3_finalize(statement);
   statement = NULL;
   if (sqlite3_prepare_v2(preferences_db, "SELECT url FROM receiver_favorites", -1, &statement, NULL) == SQLITE_OK) {
      while (sqlite3_step(statement) == SQLITE_ROW) {
         receiver_directory_entry_t *r = g_hash_table_lookup(by_url, sqlite3_column_text(statement, 0));
         if (r) {
            r->favorite = true;
            r->deleted = false;
         }
         receiver_record_pin((const char *)sqlite3_column_text(statement, 0), true);
      }
   }
   sqlite3_finalize(statement);
   g_hash_table_unref(by_url);
}

static bool read_bounded(const char *path, size_t limit, char **data, size_t *length) {
   FILE *file = fopen(path, "rb");

   if (!file) {
      return false;
   }
   GString *body = g_string_new(NULL);
   char buffer[8192];
   size_t bytes;
   bool ok = true;
   while ((bytes = fread(buffer, 1, sizeof(buffer), file))) {
      if (body->len + bytes > limit) {
         ok = false;
         break;
      }
      g_string_append_len(body, buffer, bytes);
   }
   ok &= !ferror(file);
   fclose(file);
   *length = body->len;
   *data = g_string_free(body, !ok);

   return ok;
}

static const char *directory_published_at(void) {
   if (!published_known) {
      dict *json = payload ? json2dict(payload) : NULL;
      published_at = json ? field(json, "fetched_at") : g_strdup("");
      dict_free(json);
      published_known = true;
   }
   return published_at;
}

static void directory_invalidate_published(void) {
   g_clear_pointer(&published_at, g_free);
   published_known = false;
}

static void ensure(void) {
   if (initialized) {
      return;
   }
   gint64 loading_since = g_get_monotonic_time();
   initialized = true;
   manual_add_token = event_on_message_domain_token(RR_RECEIVER_MANUAL_ADD_EVENT, manual_add_request, NULL, "core");
   receivers = g_ptr_array_new_with_free_func(receiver_free);
   char *path = cache_path(), *parent = g_path_get_dirname(path);

   if (!g_mkdir_with_parents(parent, 0700) && sqlite3_open(path, &cache_db) == SQLITE_OK) {
      g_chmod(path, 0600);
      sqlite3_busy_timeout(cache_db, 100);
      sqlite3_limit(cache_db, SQLITE_LIMIT_LENGTH, DIRECTORY_MAX_BODY + 8192);

      if (sqlite3_exec(cache_db,
                       "CREATE TABLE IF NOT EXISTS directory_cache(id INTEGER PRIMARY KEY CHECK(id=1),source TEXT,payload TEXT,etag TEXT,modified "
                       "TEXT,next_request INTEGER);"
                       "CREATE TABLE IF NOT EXISTS receiver_records(url TEXT PRIMARY KEY,record TEXT NOT NULL,last_seen INTEGER NOT NULL,deleted INTEGER NOT "
                       "NULL DEFAULT 0,offline INTEGER NOT NULL DEFAULT 0,provider TEXT NOT NULL DEFAULT 'kiwi',pinned INTEGER NOT NULL DEFAULT "
                       "0,missing_upstream INTEGER NOT NULL DEFAULT 0);"
                       "CREATE TABLE IF NOT EXISTS directory_provider_cache(provider TEXT PRIMARY KEY,source TEXT NOT NULL,next_request INTEGER NOT NULL "
                       "DEFAULT 0,last_attempt INTEGER NOT NULL DEFAULT 0,last_success INTEGER NOT NULL DEFAULT 0,payload TEXT);"
                       "CREATE TABLE IF NOT EXISTS receiver_details(url TEXT,key TEXT,value TEXT NOT NULL,origin TEXT NOT NULL,updated_at INTEGER NOT "
                       "NULL,PRIMARY KEY(url,key));"
                       "CREATE TABLE IF NOT EXISTS receiver_state(url TEXT PRIMARY KEY,state TEXT NOT NULL CHECK(state IN "
                       "('unknown','unreachable','restricted','good')),reason TEXT NOT NULL,updated_at INTEGER NOT NULL);"
                       "CREATE TABLE IF NOT EXISTS receiver_connections(url TEXT PRIMARY KEY,last_connected INTEGER NOT NULL);"
                       "CREATE TABLE IF NOT EXISTS receiver_favorites(url TEXT PRIMARY KEY);",
                       NULL, NULL, NULL) != SQLITE_OK) {
         sqlite3_close(cache_db);
         cache_db = NULL;
      }
   } else if (cache_db) {
      sqlite3_close(cache_db);
      cache_db = NULL;
   }

   if (cache_db) {
      sqlite3_exec(cache_db, "ALTER TABLE receiver_records ADD COLUMN offline INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL);
      sqlite3_exec(cache_db, "ALTER TABLE receiver_records ADD COLUMN provider TEXT NOT NULL DEFAULT 'kiwi'", NULL, NULL, NULL);
      sqlite3_exec(cache_db, "ALTER TABLE receiver_records ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL);
      sqlite3_exec(cache_db, "ALTER TABLE receiver_records ADD COLUMN missing_upstream INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL);
      /* Only migrate the old CHECK constraint once. Modern caches need no
       * table rewrite (or write transaction) on every startup. */
      sqlite3_stmt *schema = NULL;
      bool legacy = false;
      if (sqlite3_prepare_v2(cache_db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='receiver_state'", -1, &schema, NULL) == SQLITE_OK &&
          sqlite3_step(schema) == SQLITE_ROW) {
         const char *sql = (const char *)sqlite3_column_text(schema, 0);
         legacy = sql && !strstr(sql, "'good'");
      }
      sqlite3_finalize(schema);
      if (legacy && sqlite3_exec(cache_db,
                                 "BEGIN IMMEDIATE;"
                                 "CREATE TABLE receiver_state_new(url TEXT PRIMARY KEY,state TEXT NOT NULL CHECK(state IN "
                                 "('unknown','unreachable','restricted','good')),reason TEXT NOT NULL,updated_at INTEGER NOT NULL);"
                                 "INSERT INTO receiver_state_new SELECT * FROM receiver_state;"
                                 "DROP TABLE receiver_state;ALTER TABLE receiver_state_new RENAME TO receiver_state;COMMIT;",
                                 NULL, NULL, NULL) != SQLITE_OK) {
         sqlite3_exec(cache_db, "ROLLBACK", NULL, NULL, NULL);
         Log(LOG_WARN, "receiver.directory", "Cannot migrate legacy receiver state table");
      }
   }
   open_preferences();
   sqlite3_stmt *statement = NULL;

   if (cache_db &&
       sqlite3_prepare_v2(cache_db, "SELECT source,payload,etag,modified,next_request FROM directory_cache WHERE id=1", -1, &statement, NULL) == SQLITE_OK &&
       sqlite3_step(statement) == SQLITE_ROW) {
      source = g_strdup((const char *)sqlite3_column_text(statement, 0));
      payload = g_strdup((const char *)sqlite3_column_text(statement, 1));
      etag = g_strdup((const char *)sqlite3_column_text(statement, 2));
      modified = g_strdup((const char *)sqlite3_column_text(statement, 3));
      next_request = sqlite3_column_int64(statement, 4);
      /* receiver_records contains the normalized cached listing. Re-parsing the entire JSON here only to discard it in reload_records() doubles first-open work
       * on the GTK thread. Fall back to JSON after querying the records, for older/partially populated cache files. */
   }
   sqlite3_finalize(statement);
   reload_records();

   if (!receivers->len && payload && *payload) {
      GPtrArray *fallback = parse(payload, strlen(payload));

      if (fallback) {
         g_ptr_array_free(receivers, TRUE);
         receivers = fallback;
      } else {
         directory_invalidate_published();
         g_clear_pointer(&payload, g_free);
         g_clear_pointer(&etag, g_free);
         g_clear_pointer(&modified, g_free);
      }
   }

   if (receivers->len) {
      g_snprintf(status_text, sizeof(status_text), "Loaded %u locally cached receivers (no network request).", receivers->len);
   }
   restore_states();
   (void)directory_published_at();
   Log(LOG_INFO, "receiver.directory", "Loaded %u locally cached receivers from %s in %.1f ms; no directory HTTP request made", receivers->len, path,
       (g_get_monotonic_time() - loading_since) / 1000.0);
   g_free(path);
   g_free(parent);
}

/* SDR List's ext_api=0 means "no confirmed native API", not an
 * operator-published KiwiSDR API opt-out. Permit an explicit manual Kiwi
 * override only for receiver families advertising optional Kiwi emulation.
 * Explicit Kiwi ext_api=0 and all other published opt-outs stay forbidden. */
static bool manual_kiwi_compatibility(const receiver_directory_entry_t *existing, const char *driver) {
   return existing && existing->driver && !strcmp(existing->driver,"sdrlist") &&
      driver && !strcmp(driver,"kiwi") && !existing->flagged && !existing->deleted &&
      ((existing->description && (strstr(existing->description,"PhantomSDR") ||
                                  strstr(existing->description,"Web-888"))) ||
       (existing->name && (strstr(existing->name,"PhantomSDR") ||
                           strstr(existing->name,"Web-888"))));
}
bool receiver_directory_learn(const char *endpoint, dict *fields) {
   ensure();
   char *url = canonical_url(endpoint);
   const char *driver = fields ? dict_get(fields, "driver", "kiwi") : "kiwi";

   if (strcmp(driver, "kiwi") && strcmp(driver, "openwebrx") && strcmp(driver, "rtl_tcp") && strcmp(driver, "spyserver") && strcmp(driver, "fmdx") && strcmp(driver, "novasdr") && strcmp(driver, "ubersdr")) {
      g_free(url);

      return false;
   } // Only registered receiver adapters are accepted.
   GUri *uri = (rtl_tcp_url_valid(url) || spyserver_url_valid(url)) ? receiver_native_uri(url) : http_uri(url);

   if (!cache_db || !uri || !fields) {
      if (uri) {
         g_uri_unref(uri);
      }
      g_free(url);

      return false;
   }
   g_uri_unref(uri);
   time_t stamp = (time_t)dict_get_llong(fields, "connected_at", now);

   if (stamp <= 0 || stamp > now) {
      stamp = now;
   }
   bool manual = fields && !g_strcmp0(dict_get(fields, "manual", ""), "1");
   if (manual && receiver_directory_entry_web_only(receiver_directory_find_url(url)) &&
       !manual_kiwi_compatibility(receiver_directory_find_url(url),driver)) {
      Log(LOG_WARN, "receiver.directory", "Refusing to overwrite web-only directory policy for %s", url);
      g_free(url);
      return false;
   }
   bool ok = sqlite3_exec(cache_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
   sqlite3_stmt *statement = NULL;
   char *escaped = json_escape(url);
   char *record = escaped ? (manual ? g_strdup_printf("{\"url\":\"%s\",\"name\":\"Manual SDR\",\"driver\":\"%s\",\"ext_api\":1}", escaped, driver)
                                    : g_strdup_printf("{\"url\":\"%s\",\"driver\":\"%s\"}", escaped, driver))
                          : NULL;
   free(escaped);

   if (ok && record) {
      ok = sqlite3_prepare_v2(cache_db,
                              manual ? "INSERT INTO receiver_records(url,record,last_seen,deleted,offline,provider,pinned,missing_upstream) "
                                       "VALUES(?,?,?,0,0,'manual',1,0) ON CONFLICT(url) DO UPDATE SET "
                                       "record=excluded.record,deleted=0,offline=0,provider='manual',pinned=1,missing_upstream=0,last_seen=excluded.last_seen"
                                     : "INSERT INTO receiver_records(url,record,last_seen,deleted,offline) VALUES(?,?,?,1,0) ON CONFLICT(url) DO UPDATE SET "
                                       "last_seen=MAX(receiver_records.last_seen,excluded.last_seen)",
                              -1, &statement, NULL) == SQLITE_OK;

      if (ok) {
         ok = sqlite3_bind_text(statement, 1, url, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
              sqlite3_bind_text(statement, 2, record, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_bind_int64(statement, 3, stamp) == SQLITE_OK &&
              sqlite3_step(statement) == SQLITE_DONE;
      }
   } else {
      ok = false;
   }
   sqlite3_finalize(statement);
   g_free(record);

   for (unsigned i = 0; ok && i < G_N_ELEMENTS(detail_keys); i++) {
      const char *value = dict_get(fields, detail_keys[i], NULL);

      if (value && strlen(value) <= 512) {
         ok = detail_set(url, detail_keys[i], value, true, stamp);
      }
   }

   if (ok) {
      ok = sqlite3_exec(cache_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }

   if (!ok) {
      Log(LOG_WARN, "receiver.directory", "Cannot persist learned receiver: %s", sqlite3_errmsg(cache_db));
      sqlite3_exec(cache_db, "ROLLBACK", NULL, NULL, NULL);
      g_free(url);

      return false;
   }
   reload_records();
   restore_states();
   changed();
   g_free(url);

   return true;
}

const char *receiver_directory_manual_password(const char *url) {
   return manual_passwords && url ? g_hash_table_lookup(manual_passwords, url) : NULL;
}
const char *receiver_directory_manual_username(const char *url) {
   return manual_usernames && url ? g_hash_table_lookup(manual_usernames, url) : NULL;
}

bool receiver_directory_add_manual(const rr_receiver_manual_add_t *request) {
   if (!request || !memchr(request->url, 0, sizeof(request->url)) || !memchr(request->name, 0, sizeof(request->name)) ||
       !memchr(request->driver, 0, sizeof(request->driver)) || !memchr(request->profile, 0, sizeof(request->profile)) ||
       !memchr(request->username, 0, sizeof(request->username)) || !memchr(request->password, 0, sizeof(request->password)) ||
       !memchr(request->proxy_profile, 0, sizeof(request->proxy_profile)) ||
       !memchr(request->user_group, 0, sizeof(request->user_group))) {
      return false;
   }
   /* Subgroup names are operator preferences, not untrusted INI syntax. */
   if (!g_utf8_validate(request->user_group,-1,NULL) || strlen(request->user_group)>80)
      return false;
   for (const unsigned char *p=(const unsigned char *)request->user_group; *p; ++p)
      if (*p<32 || *p==127) return false;
   const char *driver = request->driver[0] ? request->driver : "kiwi";
   bool owrx = !strcmp(driver, "openwebrx");
   bool rtl = !strcmp(driver, "rtl_tcp");
   bool spy = !strcmp(driver, "spyserver");
   bool fm = !strcmp(driver, "fmdx");
   bool ns = !strcmp(driver, "novasdr");
   bool uber = !strcmp(driver, "ubersdr");
   char *url = canonical_url(request->url);
   if ((strcmp(driver, "kiwi") && !owrx && !rtl && !spy && !fm && !ns && !uber) || !url || strlen(url) > 511 || !*request->url ||
       ((owrx || rtl || spy || fm || ns || uber) && (request->username[0] || request->password[0])) ||
       (request->profile[0] &&
        (!owrx || strspn(request->profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") != strlen(request->profile))) ||
       strlen(request->password) > 128 || strpbrk(request->password, " \r\n") || strpbrk(request->username, "\r\n") ||
       (request->proxy && request->password[0])) {
      g_free(url);
      return false;
   }
   /* A catalog's web-only declaration is a hard policy. Manual Add may
    * create new entries but may not rewrite an existing opt-out as ext_api=1. */
   const receiver_directory_entry_t *existing = receiver_directory_find_url(url);
   if (receiver_directory_entry_web_only(existing) && !manual_kiwi_compatibility(existing,driver)) {
      Log(LOG_WARN, "receiver.directory", "Refusing manual SDR add for web-only receiver %s", url);
      g_free(url);
      return false;
   }
   /* Kiwi supports a password for the local bridge. Its user name is an
    * informational label, not HTTP basic authentication. */
   dict *fields = dict_new();
   if (!fields) {
      g_free(url);
      return false;
   }
   dict_add(fields, "driver", driver);
   dict_add(fields, "manual", "1");
   if (request->profile[0]) {
      dict_add(fields, "profile", request->profile);
   }
   dict_add(fields, "name", request->name[0] ? request->name : url);
   dict_add(fields, "ext_api", "1");
   bool ok = receiver_directory_learn(url, fields);
   dict_free(fields);
   if (ok && request->user_group[0]) {
      GPtrArray *groups = rr_receiver_user_groups();
      gboolean found = FALSE;
      for (guint i = 0; i < groups->len; ++i)
         if (!strcmp(g_ptr_array_index(groups, i), request->user_group)) { found = TRUE; break; }
      g_ptr_array_unref(groups);
      if (found || rr_receiver_user_group_create(request->user_group))
         ok = rr_receiver_user_group_assign(url, request->user_group);
      else ok = false;
   }
   if (ok) {
      /* receiver_directory_learn() broadcasts before folder assignment;
       * notify GTK again so the new receiver immediately appears in the
       * requested User SDR subgroup instead of remaining Ungrouped. */
      changed();
      if (!manual_passwords) {
         manual_passwords = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      }
      g_hash_table_replace(manual_passwords, g_strdup(url), g_strdup(request->password));
      if (!manual_usernames) {
         manual_usernames = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      }
      g_hash_table_replace(manual_usernames, g_strdup(url), g_strdup(request->username));
   }
   g_free(url);
   return ok;
}

static void manual_add_request(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_receiver_manual_add_t)) {
      return;
   }
   const rr_receiver_manual_add_t *req = message->payload;
   if (!receiver_directory_add_manual(req)) {
      event_emit("client.receiver-directory.failed", NULL,
                 "Cannot add SDR: invalid endpoint/credentials, or this receiver is listed as web-only (API access forbidden).");
      return;
   }
   if (req->connect) {
      if (req->proxy) {
         if (req->proxy_profile[0] && !rrclient_connection_select(req->proxy_profile)) {
            event_emit("client.receiver-directory.failed", NULL, "Selected rrserver proxy is not available.");
            return;
         }
         rrclient_receiver_connect_room_ex(req->url, false, NULL, true);
      } else {
         rrclient_local_bridge_connect_driver(req->url, req->driver[0] ? req->driver : "kiwi");
      }
   }
}

static gboolean flush_learn(gpointer unused) {
   (void)unused;
   learn_source = 0;
   GHashTable *pending = pending_learn;
   pending_learn = NULL;
   GHashTableIter iter;
   gpointer url, fields;
   g_hash_table_iter_init(&iter, pending);
   while (g_hash_table_iter_next(&iter, &url, &fields)) {
      receiver_directory_learn(url, fields);
   }
   g_hash_table_destroy(pending);

   return G_SOURCE_REMOVE;
}

void receiver_directory_queue_learn(const char *url, dict *fields) {
   if (!url || !*url || !fields) {
      return;
   }

   if (!pending_learn) {
      pending_learn = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)dict_free);
   }
   dict *copy = g_hash_table_lookup(pending_learn, url);

   if (!copy) {
      copy = dict_new();
      g_hash_table_insert(pending_learn, g_strdup(url), copy);
   }
   dict_merge(copy, fields);

   if (!learn_source) {
      GSource *source = g_idle_source_new();
      g_source_set_callback(source, flush_learn, NULL, NULL);
      learn_source = directory_attach_source(source);
   }
}

bool receiver_directory_record_connection(const char *endpoint) {
   ensure();
   char *url = endpoint ? canonical_url(endpoint) : NULL;

   if (!preferences_db || !url) {
      g_free(url);

      return false;
   }
   sqlite3_stmt *statement = NULL;
   bool ok = sqlite3_prepare_v2(preferences_db,
                                "INSERT INTO receiver_connections(url,last_connected) VALUES(?,?) "
                                "ON CONFLICT(url) DO UPDATE SET last_connected=excluded.last_connected",
                                -1, &statement, NULL) == SQLITE_OK;
   time_t stamp = time(NULL);

   if (ok) {
      sqlite3_bind_text(statement, 1, url, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(statement, 2, stamp);
      ok = sqlite3_step(statement) == SQLITE_DONE;
   }
   sqlite3_finalize(statement);

   if (ok) {
      for (guint i = 0; i < receivers->len; i++) {
         receiver_directory_entry_t *r = g_ptr_array_index(receivers, i);

         if (!strcmp(r->url, url)) {
            r->last_connected = stamp;
         }
      }

      changed();
   }
   g_free(url);

   return ok;
}

bool receiver_directory_set_favorite(const char *endpoint, bool favorite) {
   ensure();
   char *url = endpoint ? canonical_url(endpoint) : NULL;

   if (!url || !preferences_db) {
      Log(LOG_WARN, "receiver.directory", "Cannot save favorite: invalid URL or unavailable preferences database");
      g_free(url);

      return false;
   }
   sqlite3_stmt *stmt = NULL;
   bool ok =
      sqlite3_prepare_v2(preferences_db, favorite ? "INSERT OR IGNORE INTO receiver_favorites(url) VALUES(?)" : "DELETE FROM receiver_favorites WHERE url=?",
                         -1, &stmt, NULL) == SQLITE_OK;

   if (ok) {
      sqlite3_bind_text(stmt, 1, url, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   if (!ok) {
      Log(LOG_WARN, "receiver.directory", "Cannot save favorite: %s", sqlite3_errmsg(preferences_db));
   }
   sqlite3_finalize(stmt);
   if (ok) {
      ok = receiver_record_pin(url, favorite);
   }

   if (ok) {
      for (guint i = 0; i < receivers->len; i++) {
         receiver_directory_entry_t *r = g_ptr_array_index(receivers, i);

         if (!strcmp(r->url, url)) {
            r->favorite = favorite;
            if (favorite) {
               r->deleted = false;
            }
         }
      }

      changed();
   }
   g_free(url);

   return ok;
}

bool receiver_directory_set_state(const char *endpoint, const char *state, const char *reason) {
   ensure();

   if (!preferences_db || !endpoint || !state ||
       (strcmp(state, "unknown") && strcmp(state, "unreachable") && strcmp(state, "restricted") && strcmp(state, "good"))) {
      return false;
   }
   char *url = canonical_url(endpoint);

   if (!url) {
      return false;
   }
   sqlite3_stmt *statement = NULL;
   bool clearing = !strcmp(state, "unknown");
   bool ok = sqlite3_prepare_v2(preferences_db, clearing ? "DELETE FROM receiver_state WHERE url=?" : "INSERT OR REPLACE INTO receiver_state VALUES(?,?,?,?)",
                                -1, &statement, NULL) == SQLITE_OK;

   if (ok) {
      sqlite3_bind_text(statement, 1, url, -1, SQLITE_TRANSIENT);

      if (!clearing) {
         sqlite3_bind_text(statement, 2, state, -1, SQLITE_TRANSIENT);
         sqlite3_bind_text(statement, 3, reason ? reason : "User report", -1, SQLITE_TRANSIENT);
         sqlite3_bind_int64(statement, 4, time(NULL));
      }
      ok = sqlite3_step(statement) == SQLITE_DONE;
   }
   sqlite3_finalize(statement);

   if (ok) {
      restore_states();
      changed();
   } else {
      Log(LOG_WARN, "receiver.directory", "Cannot save receiver mark: %s", sqlite3_errmsg(preferences_db));
   }
   g_free(url);

   return ok;
}

size_t receiver_directory_count(void) {
   ensure();

   return receivers->len;
}

const receiver_directory_entry_t *receiver_directory_receiver(size_t index) {
   ensure();

   return index < receivers->len ? g_ptr_array_index(receivers, index) : NULL;
}

const char *receiver_directory_status(void) {
   ensure();

   return status_text;
}

bool receiver_directory_busy(void) {
   return job != NULL;
}

const char *receiver_directory_fetch_url(void) {
   return job ? job->url : NULL;
}

const char *receiver_directory_last_error(void) {
   return last_fetch_error;
}

const char *receiver_directory_source_url(void) {
   const char *url = g_getenv("RRCLIENT_RECEIVER_DIRECTORY_URL");

   return url && *url ? url : cfg_get("receiver-directory.url");
}

char *receiver_directory_info(void) {
   ensure();
   const char *published = directory_published_at();
   GDateTime *date = *published ? g_date_time_new_from_iso8601(published, NULL) : NULL;
   char *age = date ? g_strdup_printf("%lld minutes old", (long long)MAX(0, (now - g_date_time_to_unix(date)) / 60)) : g_strdup("age unknown");
   GString *info = g_string_new(NULL);
   g_string_append_printf(info,"Kiwi/AetherSDR: %s (published %s, %s; next check %s)",
      source && *source ? source : "not yet cached",
      *published ? published : "unknown",age,
      next_request > time(NULL) ? "scheduled" : "due");
   /* The old status only showed the Kiwi source and made all other active
    * catalogs invisible to listeners. Present every provider's cache state
    * without initiating network I/O when the Directory opens. */
   const char *const providers[] = {"openwebrx","spyserver","fmdx","ubersdr",
                                     "sdrlist","receiverbook","sdrx","cqdx","receiverbook-kiwi"};
   if (cache_db) {
      sqlite3_stmt *query=NULL;
      if (sqlite3_prepare_v2(cache_db,
            "SELECT last_attempt,last_success,next_request FROM directory_provider_cache WHERE provider=?",
            -1,&query,NULL)==SQLITE_OK) {
         for (guint i=0;i<G_N_ELEMENTS(providers);++i) {
            sqlite3_bind_text(query,1,providers[i],-1,SQLITE_STATIC);
            if (sqlite3_step(query)==SQLITE_ROW) {
               time_t attempted=(time_t)sqlite3_column_int64(query,0);
               time_t received=(time_t)sqlite3_column_int64(query,1);
               time_t next=(time_t)sqlite3_column_int64(query,2);
               g_string_append_printf(info,"\n%s: %s%s; next %s",
                  providers[i],received ? "cached" : attempted ? "attempted, no valid cache" : "not fetched",
                  received ? " (last successful import)" : "",
                  next>time(NULL)?"scheduled":"due");
            } else {
               g_string_append_printf(info,"\n%s: not fetched yet",providers[i]);
            }
            sqlite3_reset(query);
            sqlite3_clear_bindings(query);
         }
      } else {
         Log(LOG_WARN,"receiver.directory","Unable to read provider cache status: %s",sqlite3_errmsg(cache_db));
      }
      sqlite3_finalize(query);
   }
   if (last_fetch_error[0]) g_string_append_printf(info,"\nLast mirror error: %s",last_fetch_error);

   if (date) {
      g_date_time_unref(date);
   }
   g_free(age);

   return g_string_free(info,FALSE);
}

static size_t receive_body(char *data, size_t size, size_t count, void *user) {
   struct directory_job *j = user;

   if (size && count > DIRECTORY_MAX_BODY / size) {
      return 0;
   }
   size_t bytes = size * count;

   if (j->body->len + bytes > DIRECTORY_MAX_BODY) {
      return 0;
   }
   g_string_append_len(j->body, data, bytes);

   return bytes;
}

static size_t receive_header(char *data, size_t size, size_t count, void *user) {
   struct directory_job *j = user;
   size_t bytes = size * count;

   if (bytes > 8192) {
      return 0;
   }
   char *line = g_strndup(data, bytes);
   g_strchomp(line);

   if (g_str_has_prefix(line, "HTTP/")) {
      g_clear_pointer(&j->response_etag, g_free);
      g_clear_pointer(&j->response_modified, g_free);
      j->delay = DIRECTORY_INTERVAL;
   } else if (!g_ascii_strncasecmp(line, "ETag:", 5) && strlen(line + 5) < 512) {
      g_free(j->response_etag);
      j->response_etag = g_strdup(g_strstrip(line + 5));
   } else if (!g_ascii_strncasecmp(line, "Last-Modified:", 14) && strlen(line + 14) < 128) {
      g_free(j->response_modified);
      j->response_modified = g_strdup(g_strstrip(line + 14));
   } else if (!g_ascii_strncasecmp(line, "Cache-Control:", 14)) {
      char *lower = g_ascii_strdown(line, -1), *age = strstr(lower, "max-age=");

      if (age) {
         j->delay = MAX(j->delay, MIN(g_ascii_strtoull(age + 8, NULL, 10), 604800));
      }
      g_free(lower);
   } else if (!g_ascii_strncasecmp(line, "Retry-After:", 12)) {
      char *value = g_strstrip(line + 12), *end;
      unsigned long seconds = strtoul(value, &end, 10);

      if (*end) {
         time_t date = curl_getdate(value, NULL);
         seconds = date > j->started ? date - j->started : 0;
      }
      j->retry_after = MIN(seconds, 604800);
      j->delay = MAX(j->delay, j->retry_after);
   }
   g_free(line);

   return bytes;
}

static int cancel_fetch(void *user, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
   (void)a;
   (void)b;
   (void)c;
   (void)d;

   return g_atomic_int_get(&((struct directory_job *)user)->cancel);
}

static bool safe_validator(const char *value) {
   if (!value || strlen(value) > 512) {
      return false;
   }

   for (const char *p = value; *p; p++) {
      if ((unsigned char)*p < 32 || *p == 127) {
         return false;
      }
   }

   return true;
}

/* Temporary, explicitly configured test source. The public map embeds a JSON
 * array of sites; do not execute JavaScript or contact individual receivers.
 * A listing is not consent to third-party streaming, nor a hardware profile. */
#define RECEIVERBOOK_TEST_URL "https://www.receiverbook.de/map?type=openwebrx"
static bool receiverbook_test_url(const char *url) {
   return !g_strcmp0(url, RECEIVERBOOK_TEST_URL);
}

/* json_escape() includes surrounding JSON quotes. The legacy registry
 * formatters already supply those quotes around each %s placeholder.
 * Remove just the wrapper, keeping the JSON-escaped inner bytes. */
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

static GString *receiverbook_normalize(const char *html) {
   GRegex *regex = g_regex_new("\\bvar\\s+receivers\\s*=\\s*(\\[.*?\\])\\s*;", G_REGEX_DOTALL, 0, NULL);
   GMatchInfo *match = NULL;
   char *array = NULL;
   if (regex && g_regex_match(regex, html, 0, &match)) {
      array = g_match_info_fetch(match, 1);
   }
   if (match) {
      g_match_info_free(match);
   }
   if (regex) {
      g_regex_unref(regex);
   }
   if (!array) {
      Log(LOG_WARN, "receiver.directory", "Receiverbook normalization failed: expected embedded var receivers array not found");
      return NULL;
   }
   char *wrapped = g_strdup_printf("{\"sites\":%s}", array);
   g_free(array);
   dict *data = json2dict(wrapped);
   g_free(wrapped);
   if (!data) {
      Log(LOG_WARN, "receiver.directory", "Receiverbook normalization failed: embedded receiver array is not valid JSON");
      return NULL;
   }
   GString *out = g_string_new("{\"schema\":1,\"provider\":\"openwebrx\",\"receivers\":[");
   unsigned count = 0;
   for (unsigned i = 0; i < DIRECTORY_MAX_ROWS && count < DIRECTORY_MAX_ROWS; i++) {
      char site[64], key[128];
      g_snprintf(site, sizeof(site), "sites[%u]", i);
      entry_key(key, site, "label");
      if (dict_get_type(data, key) == VAL_END) {
         break;
      }
      char *location = entry_field(data, site, "label");
      for (unsigned j = 0; j < DIRECTORY_MAX_ROWS && count < DIRECTORY_MAX_ROWS; j++) {
         char rx[100];
         g_snprintf(rx, sizeof(rx), "%s.receivers[%u]", site, j);
         entry_key(key, rx, "url");
         if (dict_get_type(data, key) == VAL_END) {
            break;
         }
         char *url = entry_field(data, rx, "url");
         GUri *uri = http_uri(url);
         if (uri) {
            char *label = entry_field(data, rx, "label");
            char *version = entry_field(data, rx, "version");
            char *u = directory_json_fragment(url);
            char *n = directory_json_fragment(*label ? label : location);
            char *l = directory_json_fragment(location);
            char *v = directory_json_fragment(version);
            g_string_append_printf(out,
                                   "%s{\"url\":\"%s\",\"name\":\"%s\",\"loc\":\"%s\","
                                   "\"description\":\"Receiverbook (experimental): %s\","
                                   "\"driver\":\"openwebrx\"}",
                                   count ? "," : "", u, n, l, v);
            count++;
            g_free(u);
            g_free(n);
            g_free(l);
            g_free(v);
            g_free(label);
            g_free(version);
            g_uri_unref(uri);
         }
         g_free(url);
      }
      g_free(location);
   }
   dict_free(data);
   g_string_append(out, "]}");
   if (!count || count >= DIRECTORY_MAX_ROWS || out->len > DIRECTORY_MAX_BODY) {
      g_string_free(out, TRUE);
      return NULL;
   }
   return out;
}

/* Public directory adapters produce browser-first metadata. Listings do not
 * grant third-party access to a receiver's tuner/audio protocol. */
static GString *web_directory_normalize(const char *body, const char *provider) {
   if (!body || strlen(body) > DIRECTORY_MAX_BODY ||
       (strcmp(provider, "fmdx") && strcmp(provider, "ubersdr")))
      return NULL;
   dict *src = json2dict(body);
   if (!src) { Log(LOG_WARN, "receiver.directory", "Directory normalization failed: provider=%s invalid JSON", provider); return NULL; }
   const bool fmdx = !strcmp(provider, "fmdx");
   const char *root = fmdx ? "dataset" : "instances";
   /* Reject unrelated/error JSON rather than treating it as an empty
    * directory and marking all previously cached stations deleted. */
   /* json2dict flattens object/array members: there is deliberately no
    * entry for the container itself (e.g. "dataset" or "instances").
    * Probe a concrete row field instead of rejecting every valid feed. */
   char first[128];
   g_snprintf(first, sizeof(first), "%s[0].%s", root, fmdx ? "url" : "host");
   bool first_present = dict_get_type(src, first) != VAL_END;
   if (!fmdx && !first_present) {
      g_snprintf(first, sizeof(first), "%s[0].public_url", root);
      first_present = dict_get_type(src, first) != VAL_END;
   }
   if (!first_present) {
      Log(LOG_WARN, "receiver.directory", "Directory normalization failed: provider=%s missing expected first receiver field %s (empty or changed schema)", provider, first);
      dict_free(src);
      return NULL;
   }
   GString *out = g_string_new(NULL);
   g_string_append_printf(out, "{\"schema\":1,\"provider\":\"%s\",\"receivers\":[", provider);
   guint count = 0;
   for (guint i = 0; i < DIRECTORY_MAX_ROWS; i++) {
      char prefix[64], key[128];
      g_snprintf(prefix, sizeof(prefix), "%s[%u]", root, i);
      entry_key(key, prefix, fmdx ? "url" : "host");
      if (dict_get_type(src, key) == VAL_END) {
         if (fmdx) break;
         entry_key(key, prefix, "public_url");
         if (dict_get_type(src, key) == VAL_END) break;
      }
      if (fmdx && entry_integer(src, prefix, "status", 0) != 1) continue;
      char *url = entry_field(src, prefix, fmdx ? "url" : "public_url");
      if (!fmdx && !*url) {
         char *host = entry_field(src, prefix, "host");
         long long port = entry_integer(src, prefix, "port", 0);
         bool tls = entry_flag(src, prefix, "tls");
         if (*host && port >= 0 && port <= 65535) {
            g_free(url);
            url = port ? g_strdup_printf("%s://%s:%lld", tls ? "https" : "http", host, port)
                       : g_strdup_printf("%s://%s", tls ? "https" : "http", host);
         }
         g_free(host);
      }
      GUri *uri = http_uri(url);
      if (!uri) { g_free(url); continue; }
      g_uri_unref(uri);
      char *name = entry_field(src, prefix, "name");
      if (!*name && !fmdx) {
         g_free(name);
         name = entry_field(src, prefix, "callsign");
      }
      char *loc = entry_field(src, prefix, fmdx ? "city" : "location");
      char *country = entry_field(src, prefix, fmdx ? "countryName" : "country_code");
      char *description = entry_field(src, prefix, fmdx ? "tuner" : "callsign");
      char *u = directory_json_fragment(url), *n = directory_json_fragment(*name ? name : (fmdx ? "FM-DX" : "UberSDR"));
      char *l = directory_json_fragment(loc), *c = directory_json_fragment(country), *d = directory_json_fragment(description);
      if (u && n && l && c && d) {
         entry_key(key, prefix, "is_online");
         const bool online = fmdx || dict_get_type(src, key) == VAL_END || entry_flag(src, prefix, "is_online");
         g_string_append_printf(out,
             "%s{\"url\":\"%s\",\"name\":\"%s\",\"loc\":\"%s\","
             "\"country\":\"%s\",\"driver\":\"%s\",\"description\":\"%s\","
             "\"ext_api\":%d,\"offline\":%s}",
             count ? "," : "", u, n, l, c, provider, d, 1, online ? "false" : "true");
         count++;
      }
      g_free(u); g_free(n); g_free(l); g_free(c); g_free(d);
      g_free(url); g_free(name); g_free(loc); g_free(country); g_free(description);
      if (out->len > DIRECTORY_MAX_BODY) break;
   }
   dict_free(src);
   g_string_append(out, "]}");
   if (!count || out->len > DIRECTORY_MAX_BODY) {
      Log(LOG_WARN, "receiver.directory", "Directory normalization failed: provider=%s accepted=%u bytes=%zu", provider, count, out->len);
      g_string_free(out, TRUE);
      return NULL;
   }
   Log(LOG_INFO, "receiver.directory", "Normalized %u public %s entries (%s)", count, provider,
       fmdx ? "experimental native MP3 receive" : "native Opus receive");
   return out;
}

/* Standalone rrclient uses the same strict, metadata-only SDRx policy
 * as rrserver. Cache last-good data, don't probe listed stations. */
static GString *sdrx_normalize(const char *body) {
   if (!body || strlen(body)>DIRECTORY_MAX_BODY) return NULL;
   const char *p=body;
   while (g_ascii_isspace(*p)) ++p;
   char *wrapped=*p=='[' ? g_strdup_printf("{\"stations\":%s}",p) : g_strdup(p);
   dict *d=json2dict(wrapped);
   g_free(wrapped);
   if (!d) { Log(LOG_WARN, "receiver.directory", "SDRx normalization failed: invalid JSON"); return NULL; }
   if (dict_get_type(d,"stations[0].url")==VAL_END &&
       dict_get_type(d,"stations[0].host")==VAL_END &&
       dict_get_type(d,"stations[0].hostname")==VAL_END) {
      dict_free(d);return NULL;
   }
   GString *out=g_string_new("{\"schema\":1,\"provider\":\"sdrx\",\"receivers\":[");
   unsigned added=0;
   for (unsigned i=0;i<DIRECTORY_MAX_ROWS && out->len<DIRECTORY_MAX_BODY;++i) {
      char prefix[64],key[128];
      g_snprintf(prefix,sizeof(prefix),"stations[%u]",i);
      entry_key(key,prefix,"url");
      if (dict_get_type(d,key)==VAL_END) {
         entry_key(key,prefix,"host");
         if (dict_get_type(d,key)==VAL_END) {
            entry_key(key,prefix,"hostname");
            if (dict_get_type(d,key)==VAL_END) break;
         }
      }
      char *protocol=entry_field(d,prefix,"protocol");
      if (!*protocol) {g_free(protocol);protocol=entry_field(d,prefix,"type");}
      const char *driver=NULL;
      if (!g_ascii_strcasecmp(protocol,"rtl_tcp") || !g_ascii_strcasecmp(protocol,"rtl-tcp"))
         driver="rtl_tcp";
      else if (!g_ascii_strcasecmp(protocol,"spyserver")) driver="spyserver";
      else if (!g_ascii_strcasecmp(protocol,"openwebrx")) driver="openwebrx";
      g_free(protocol);
      if (!driver) continue;
      char *url=entry_field(d,prefix,"url");
      if (!*url) {
         char *host=entry_field(d,prefix,"host");
         if (!*host) {g_free(host);host=entry_field(d,prefix,"hostname");}
         long long port=entry_integer(d,prefix,"port",0);
         if (port<1 || port>65535 || strlen(host)>253 ||
             strspn(host,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=strlen(host)) {
            g_free(host);g_free(url);continue;
         }
         g_free(url);
         url=g_strdup_printf("%s://%s:%lld",
            !strcmp(driver,"rtl_tcp")?"rtl_tcp":!strcmp(driver,"spyserver")?"spyserver":"http",host,port);
         g_free(host);
      }
      gboolean native=!strcmp(driver,"rtl_tcp") || !strcmp(driver,"spyserver");
      GUri *parsed=native ? NULL : http_uri(url);
      gboolean okay=native ? g_str_has_prefix(url,!strcmp(driver,"rtl_tcp")?"rtl_tcp://":"spyserver://")
                            : parsed!=NULL;
      if (parsed) g_uri_unref(parsed);
      if (!okay || strlen(url)>511) {g_free(url);continue;}
      char *name=entry_field(d,prefix,"name");
      if (!*name) {g_free(name);name=entry_field(d,prefix,"label");}
      char *u=directory_json_fragment(url),*n=directory_json_fragment(*name?name:"SDRx receiver");
      if (u && n) {
         g_string_append_printf(out,"%s{\"url\":\"%s\",\"driver\":\"%s\","
             "\"name\":\"%s\",\"description\":\"SDRx.io public listing\","
             "\"ext_api\":%d}",added?",":"",u,driver,n,native?0:1);
         ++added;
      }
      g_free(u);g_free(n);g_free(name);g_free(url);
   }
   dict_free(d);
   g_string_append(out,"]}");
   if (!added || out->len>DIRECTORY_MAX_BODY) {g_string_free(out,TRUE);return NULL;}
   return out;
}

/* sdr-list.xyz publishes a top-level JSON array. Wrap it only for
 * json2dict's existing field access; never query individual SDR hosts. */
static GString *sdrlist_normalize(const char *body) {
   if (!body || strlen(body) > DIRECTORY_MAX_BODY) return NULL;
   const char *p = body;
   while (g_ascii_isspace(*p)) p++;
   if (*p != '[') { Log(LOG_WARN, "receiver.directory", "SDR List normalization failed: expected top-level array"); return NULL; }
   char *wrapped = g_strdup_printf("{\"items\":%s}", p);
   dict *src = json2dict(wrapped);
   g_free(wrapped);
   if (!src) { Log(LOG_WARN, "receiver.directory", "SDR List normalization failed: invalid JSON"); return NULL; }
   GString *out = g_string_new("{\"schema\":1,\"provider\":\"sdrlist\",\"receivers\":[");
   guint added = 0;
   for (guint i = 0; i < DIRECTORY_MAX_ROWS; i++) {
      char prefix[64], key[128];
      g_snprintf(prefix, sizeof(prefix), "items[%u]", i);
      entry_key(key, prefix, "hostname");
      if (dict_get_type(src, key) == VAL_END) break;
      char *host = entry_field(src, prefix, "hostname");
      if (!*host || strlen(host) > 253 || strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(host)) {
         g_free(host);
         continue;
      }
      long long port = entry_integer(src, prefix, "port", 80);
      if (port < 1 || port > 65535) { g_free(host); continue; }
      char *url = g_strdup_printf("http://%s:%lld/", host, port);
      char *name = entry_field(src, prefix, "name");
      char *software = entry_field(src, prefix, "software");
      char *city = entry_field(src, prefix, "location_city");
      char *country = entry_field(src, prefix, "location_country");
      char *grid = entry_field(src, prefix, "grid_locator");
      char *loc = *city && *country ? g_strdup_printf("%s, %s", city, country)
                                   : g_strdup(*city ? city : country);
      char *u = directory_json_fragment(url), *n = directory_json_fragment(*name ? name : host);
      char *d = directory_json_fragment(software), *l = directory_json_fragment(loc), *c = directory_json_fragment(country), *g = directory_json_fragment(grid);
      if (u && n && d && l && c && g) {
         /* NovaSDR has a public native audio protocol. Other families retain
          * browser-only status until their protocol is explicitly supported. */
         const bool native_nova = !g_ascii_strncasecmp(software, "NovaSDR", 7);
         g_string_append_printf(out,
            "%s{\"url\":\"%s\",\"name\":\"%s\",\"driver\":\"%s\","
            "\"description\":\"%s\",\"loc\":\"%s\",\"country\":\"%s\",\"grid\":\"%s\","
            "\"ext_api\":%d,\"users\":%lld,\"users_max\":%lld}",
            added ? "," : "", u, n, native_nova ? "novasdr" : "sdrlist", d, l, c, g, native_nova ? 1 : 0,
            MAX(0, entry_integer(src, prefix, "users", 0)),
            MAX(0, entry_integer(src, prefix, "max_users", 0)));
         added++;
      }
      g_free(u);g_free(n);g_free(d);g_free(l);g_free(c);g_free(g);
      g_free(host);g_free(url);g_free(name);g_free(software);g_free(city);g_free(country);g_free(grid);g_free(loc);
      if (out->len > DIRECTORY_MAX_BODY) break;
   }
   dict_free(src);
   g_string_append(out, "]}");
   if (!added || out->len > DIRECTORY_MAX_BODY) {
      g_string_free(out, TRUE);
      return NULL; /* Retain last-known-good cache on empty/invalid feed. */
   }
   Log(LOG_INFO, "receiver.directory", "Normalized %u SDR List browser-only receivers", added);
   return out;
}

/* Convert Airspy's public "servers" listing to RustyRig schema 1.
 * Treat it strictly as catalog metadata; do not probe listed hosts or
 * mistake fullControlAllowed for permission to open a receiver.
 * Conversion is bounded and skips malformed endpoints individually. */
static GString *spyserver_normalize(const char *input) {
   if (!input || strlen(input) > DIRECTORY_MAX_BODY) {
      Log(LOG_WARN, "receiver.directory", "SpyServer normalization failed: absent or oversized payload");
      return NULL;
   }
   dict *src = json2dict(input);
   if (!src) {
      Log(LOG_WARN, "receiver.directory", "SpyServer normalization failed: invalid JSON");
      return NULL;
   }
   if (!strstr(input, "\"servers\"") || dict_get_type(src, "servers[0].streamingHost") == VAL_END) {
      Log(LOG_WARN, "receiver.directory", "SpyServer normalization failed: missing servers[0].streamingHost (empty feed or changed schema)");
      dict_free(src);
      return NULL;
   }
   GString *out = g_string_new("{\"schema\":1,\"provider\":\"spyserver\",\"receivers\":[");
   unsigned added = 0;
   for (unsigned i = 0; i < DIRECTORY_MAX_ROWS; i++) {
      char prefix[64], key[128];
      g_snprintf(prefix, sizeof(prefix), "servers[%u]", i);
      entry_key(key, prefix, "streamingHost");
      if (dict_get_type(src, key) == VAL_END) {
         break;
      }
      char *host = entry_field(src, prefix, "streamingHost");
      entry_key(key, prefix, "streamingPort");
      long long port = dict_get_llong(src, key, 0);
      /* Hostnames and IPv4 addresses only for now; do not embed URLs,
       * IPv6 syntax, whitespace, path separators or credentials. */
      bool valid = *host && strlen(host) <= 253 && port > 0 && port <= 65535 &&
                   strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == strlen(host);
      if (valid) {
         char *name = entry_field(src, prefix, "generalDescription");
         char *hw = entry_field(src, prefix, "deviceType");
         char *antenna = entry_field(src, prefix, "antennaType");
         entry_key(key, prefix, "currentClientCount");
         long long users = dict_get_llong(src, key, 0);
         entry_key(key, prefix, "maxClients");
         long long capacity = dict_get_llong(src, key, 0);
         entry_key(key, prefix, "minimumFrequency");
         long long low = dict_get_llong(src, key, 0);
         entry_key(key, prefix, "maximumFrequency");
         long long high = dict_get_llong(src, key, 0);
         /* Airspy publishes approximate antenna coordinates. Preserve them
          * as searchable location text, without reverse-geocoding guesses. */
         entry_key(key, prefix, "antennaLocation.lat");
         bool have_lat = dict_get_type(src, key) != VAL_END;
         double lat = dict_get_double(src, key, 0);
         entry_key(key, prefix, "antennaLocation.long");
         bool have_lon = dict_get_type(src, key) != VAL_END;
         double lon = dict_get_double(src, key, 0);
         char lat_text[G_ASCII_DTOSTR_BUF_SIZE], lon_text[G_ASCII_DTOSTR_BUF_SIZE];
         bool coords = have_lat && have_lon && lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
         if (coords) {
            g_ascii_dtostr(lat_text, sizeof(lat_text), lat);
            g_ascii_dtostr(lon_text, sizeof(lon_text), lon);
         }
         entry_key(key, prefix, "online");
         bool online = dict_get_type(src, key) == VAL_BOOL ? dict_get_bool(src, key, false) : false;
         entry_key(key, prefix, "fullControlAllowed");
         bool control = dict_get_type(src, key) == VAL_BOOL ? dict_get_bool(src, key, false) : false;
         char *safe_name = directory_json_fragment(*name ? name : host);
         char *safe_hw = directory_json_fragment(hw);
         char *safe_ant = directory_json_fragment(antenna);
         g_string_append_printf(out,
                                "%s{\"url\":\"spyserver://%s:%lld\",\"driver\":\"spyserver\","
                                "\"name\":\"%s\",\"sdr_hw\":\"%s\",\"antenna\":\"%s\","
                                "\"users\":%lld,\"users_max\":%lld,\"offline\":%s,"
                                "\"ext_api\":0,\"full_control_allowed\":%s",
                                added ? "," : "", host, port, safe_name, safe_hw, safe_ant, CLAMP(users, 0, INT_MAX), CLAMP(capacity, 0, INT_MAX),
                                online ? "false" : "true", control ? "true" : "false");
         if (coords) {
            g_string_append_printf(out, ",\"loc\":\"%s, %s\",\"latitude\":%s,\"longitude\":%s", lat_text, lon_text, lat_text, lon_text);
         }
         if (low >= 0 && high > low && high <= 1000000000000LL) {
            g_string_append_printf(out, ",\"bands\":[%lld,%lld]", low, high);
         }
         g_string_append_c(out, '}');
         added++;
         g_free(safe_name);
         g_free(safe_hw);
         g_free(safe_ant);
         g_free(name);
         g_free(hw);
         g_free(antenna);
      }
      g_free(host);
      if (out->len > DIRECTORY_MAX_BODY) {
         break;
      }
   }
   dict_free(src);
   g_string_append(out, "]}");
   if (!added || out->len > DIRECTORY_MAX_BODY) {
      Log(LOG_WARN, "receiver.directory", "SpyServer normalization failed: accepted=%u bytes=%zu (check streamingHost and streamingPort) ", added, out->len);
      g_string_free(out, TRUE);
      return NULL;
   }
   return out;
}

static gpointer fetch(gpointer user) {
   struct directory_job *j = user;
   CURL *curl = curl_easy_init();
   j->result = CURLE_FAILED_INIT;

   if (curl) {
      struct curl_slist *headers = NULL;

      if (safe_validator(j->etag) && *j->etag) {
         char *h = g_strdup_printf("If-None-Match: %s", j->etag);
         headers = curl_slist_append(headers, h);
         g_free(h);
      } else if (safe_validator(j->modified) && *j->modified) {
         char *h = g_strdup_printf("If-Modified-Since: %s", j->modified);
         headers = curl_slist_append(headers, h);
         g_free(h);
      }

      if (j->proxy && *j->proxy) {
         /* Explicit outbound HTTP proxy, not a server-link or media proxy. */
         curl_easy_setopt(curl, CURLOPT_PROXY, j->proxy);
         curl_easy_setopt(curl, CURLOPT_PROXYTYPE, g_str_has_prefix(j->proxy, "socks5h://") ? CURLPROXY_SOCKS5_HOSTNAME : CURLPROXY_SOCKS5);
      } else {
         /* Do not silently inherit environment proxy settings. */
         curl_easy_setopt(curl, CURLOPT_PROXY, "");
      }
      curl_easy_setopt(curl, CURLOPT_URL, j->url);
      curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
      curl_easy_setopt(curl, CURLOPT_USERAGENT, "RustyRig/" VERSION " ReceiverDirectory");
#if LIBCURL_VERSION_NUM >= 0x075500
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https,http");
#else
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS | CURLPROTO_HTTP);
#endif
      curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
      curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
      curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
      curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
      curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, j);
      curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, receive_header);
      curl_easy_setopt(curl, CURLOPT_HEADERDATA, j);
      curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancel_fetch);
      curl_easy_setopt(curl, CURLOPT_XFERINFODATA, j);
      curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
      j->result = curl_easy_perform(curl);
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &j->status);
      char *content_type = NULL;
      curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type);
      Log(LOG_INFO, "receiver.directory", "Directory HTTP response: provider=%s HTTP=%ld bytes=%zu content-type=%.100s", j->provider, j->status, j->body->len, content_type ? content_type : "(none)");
      curl_slist_free_all(headers);
      curl_easy_cleanup(curl);
   }

   if (j->result == CURLE_OK && j->status == 200) {
      if (!strcmp(j->provider, "sdrx")) {
         GString *normalized=sdrx_normalize(j->body->str);
         if (normalized) {g_string_free(j->body,TRUE);j->body=normalized;}
      }
      if (!strcmp(j->provider, "sdrlist")) {
         GString *normalized = sdrlist_normalize(j->body->str);
         if (normalized) {
            g_string_free(j->body, TRUE);
            j->body = normalized;
         }
      }
      if (!strcmp(j->provider, "fmdx") || !strcmp(j->provider, "ubersdr")) {
         GString *normalized = web_directory_normalize(j->body->str, j->provider);
         if (normalized) {
            g_string_free(j->body, TRUE);
            j->body = normalized;
         }
      }
      if (!strcmp(j->provider, "spyserver")) {
         GString *normalized = spyserver_normalize(j->body->str);
         if (normalized) {
            g_string_free(j->body, TRUE);
            j->body = normalized;
         }
      }
      if (receiverbook_test_url(j->url) && !strcmp(j->provider, "openwebrx")) {
         GString *normalized = receiverbook_normalize(j->body->str);
         if (normalized) {
            g_string_free(j->body, TRUE);
            j->body = normalized;
         }
      }
      dict *root = json2dict(j->body->str);
      const char *provider = root ? dict_get(root, "provider", "kiwi") : NULL;
      if (provider && !g_strcmp0(provider, j->provider)) {
         j->parsed = parse(j->body->str, j->body->len);
      } else {
         Log(LOG_WARN, "receiver.directory", "Directory provider validation failed: expected=%s JSON=%s provider-match=no", j->provider, root ? "parsed" : "invalid");
      }
      if (root) {
         dict_free(root);
      }
   }
   g_atomic_int_set(&j->done, 1);

   return NULL;
}

static void job_free(void) {
   g_thread_join(job->thread);
   g_free(job->url);
   g_free(job->provider);
   g_free(job->etag);
   g_free(job->modified);
   g_free(job->proxy);
   g_free(job->response_etag);
   g_free(job->response_modified);

   if (job->parsed) {
      g_ptr_array_free(job->parsed, TRUE);
   }
   g_string_free(job->body, TRUE);
   g_free(job);
   job = NULL;
}

static gboolean finish(gpointer unused) {
   (void)unused;

   if (!g_atomic_int_get(&job->done)) {
      return G_SOURCE_CONTINUE;
   }
   bool fetch_ok = job->parsed != NULL || (!strcmp(job->provider, "kiwi") && job->result == CURLE_OK && job->status == 304 && payload);
   Log(fetch_ok ? LOG_INFO : LOG_WARN, "receiver.directory",
       "Directory fetch %s: provider=%s HTTP=%ld curl=%d (%s)%s",
       fetch_ok ? "succeeded" : "failed", job->provider, job->status, (int)job->result,
       curl_easy_strerror(job->result), !fetch_ok && job->result == CURLE_OK && job->status == 200 ? " (invalid payload)" : "");
   /* The OpenWebRX provider has a wholly separate cache and deadline. A
    * malformed/failed response cannot modify Kiwi rows or mark stale SDRs. */
   if (job->provider && (!strcmp(job->provider, "openwebrx") || !strcmp(job->provider, "spyserver") ||
                          !strcmp(job->provider, "fmdx") || !strcmp(job->provider, "ubersdr") || !strcmp(job->provider, "sdrlist") || !strcmp(job->provider, "sdrx"))) {
      GPtrArray *incoming = job->parsed;
      job->parsed = NULL;
      if (incoming) {
         g_ptr_array_free(receivers, TRUE);
         receivers = incoming;
         merge_records(job->provider);
         reload_records();
         restore_states();
         provider_record_success(job->provider, job->url, job->body->str, job->body->len);
         last_fetch_error[0] = 0;
         g_snprintf(status_text, sizeof(status_text), "%s directory updated; %u cached receivers across providers.", job->provider, receivers->len);
      } else {
         const char *reason = job->result != CURLE_OK ? curl_easy_strerror(job->result)
                              : job->status == 200 ? "Invalid or unsupported directory payload"
                              : "Unexpected HTTP response";
         GUri *origin = g_uri_parse(job->url, G_URI_FLAGS_NONE, NULL);
         const char *host = origin ? g_uri_get_host(origin) : NULL;
         g_snprintf(last_fetch_error, sizeof(last_fetch_error), "%s directory: %s (HTTP %ld; host=%s)",
                    job->provider, reason, job->status, host ? host : "unknown");
         if (origin) g_uri_unref(origin);
         Log(LOG_WARN, "receiver.directory", "Directory refresh failed: provider=%s; next automatic retry in %u seconds (previous cache preserved)",
             job->provider, (unsigned)DIRECTORY_FAILURE_RETRY);
         g_snprintf(status_text, sizeof(status_text), "%s refresh failed; retaining %u cached SDRs.", job->provider, receivers->len);
      }
      if (!incoming && strcmp(job->provider, "receiverbook")) {
         /* Advance the persisted deadline even for legacy cache records. */
         provider_record_attempt(job->provider, job->url, time(NULL) + DIRECTORY_FAILURE_RETRY);
      }
      job_free();
      completion_source = 0;
      changed();
      /* A forced refresh of multiple providers must not stop after the
       * first secondary feed, even if its upstream is unavailable. */
      if (force_spyserver_after_kiwi) {
         force_spyserver_after_kiwi = false;
         force_spyserver_next = true;
      }
      receiver_directory_refresh_force(false);
      return G_SOURCE_REMOVE;
   }
   GPtrArray *list = job->parsed;
   job->parsed = NULL;
   bool unchanged = job->result == CURLE_OK && job->status == 304 && payload;

   if (list || unchanged) {
      last_fetch_error[0] = 0;

      if (list) {
         g_ptr_array_free(receivers, TRUE);
         receivers = list;
         directory_invalidate_published();
         g_free(payload);
         payload = g_strndup(job->body->str, job->body->len);
         g_free(etag);
         etag = g_strdup(job->response_etag);
         g_free(modified);
         modified = g_strdup(job->response_modified);
      }
      const char *published = directory_published_at();
      g_snprintf(status_text, sizeof(status_text), "%u receivers; directory published %s. Availability is a cached hint.", receivers->len,
                 *published ? published : "at an unknown time");
   } else {
      const char *reason = job->result != CURLE_OK ? curl_easy_strerror(job->result)
                           : job->status == 200    ? "Invalid or unsupported directory JSON"
                           : job->status == 304    ? "Server returned Not Modified, but there is no cached directory"
                                                   : "Unexpected HTTP response";
      g_snprintf(last_fetch_error, sizeof(last_fetch_error), "%s directory: %s (HTTP %ld)", job->provider, reason, job->status);
      g_snprintf(status_text, sizeof(status_text), "Directory refresh failed: %s. Keeping %u cached receivers.", last_fetch_error, receivers->len);
   }

   /* Every automatic HTTP attempt is at least 24 hours apart,
    * even after errors or invalid responses. Respect longer Retry-After. */
   if (!list && !unchanged) {
      job->delay = MAX(DIRECTORY_FAILURE_RETRY, job->retry_after);
   }
   next_request = now + job->delay;

   if (unchanged) {
      GPtrArray *fresh = parse(payload, strlen(payload));

      if (fresh) {
         g_ptr_array_free(receivers, TRUE);
         receivers = fresh;
         merge_records("kiwi");
      }
   } else if (list) {
      merge_records("kiwi");
   }
   restore_states();
   cache_write();
   job_free();
   completion_source = 0;
   changed();
   if (force_openwebrx_after_kiwi) {
      force_openwebrx_after_kiwi = false;
      force_openwebrx_next = true;
   }
   if (force_spyserver_after_kiwi) {
      force_spyserver_after_kiwi = false;
      force_spyserver_next = true;
   }
   receiver_directory_refresh_force(false);
   return G_SOURCE_REMOVE;
}

bool receiver_directory_refresh_force(bool force) {
   ensure();

   if (job) {
      if (force) Log(LOG_INFO, "receiver.directory", "Directory refresh skipped: provider=%s already fetching", job->provider);
      return false;
   }
   rrclient_receiver_catalog_init();

   g_autofree char *kiwi_url = kiwi_directory_url();
   g_autofree char *open_url = openwebrx_directory_url();
   g_autofree char *spy_url = spyserver_directory_url();
   g_autofree char *fmdx_url = fmdx_directory_url();
   g_autofree char *uber_url = ubersdr_directory_url();
   g_autofree char *sdrlist_url = sdrlist_directory_url();
   g_autofree char *sdrx_url = sdrx_directory_url();
   bool kiwi_enabled = kiwi_url && *kiwi_url && directory_url_allowed(kiwi_url);
   bool open_enabled = open_url && *open_url && directory_url_allowed(open_url);
   bool spy_enabled = spy_url && *spy_url && directory_url_allowed(spy_url) && !g_strcmp0(rr_directory_source_detect(spy_url, NULL), "spyserver");
   bool fmdx_enabled = fmdx_url && *fmdx_url && directory_url_allowed(fmdx_url);
   bool uber_enabled = uber_url && *uber_url && directory_url_allowed(uber_url);
   bool sdrlist_enabled = sdrlist_url && *sdrlist_url && directory_url_allowed(sdrlist_url);
   bool sdrx_enabled = sdrx_url && *sdrx_url && directory_url_allowed(sdrx_url);
   time_t current = time(NULL);
   bool kiwi_due = kiwi_enabled && current >= next_request;
   bool open_due = open_enabled && current >= provider_next_request("openwebrx", open_url);
   bool spy_due = spy_enabled && current >= provider_next_request("spyserver", spy_url);
   bool fmdx_due = fmdx_enabled && current >= provider_next_request("fmdx", fmdx_url);
   bool uber_due = uber_enabled && current >= provider_next_request("ubersdr", uber_url);
   bool sdrlist_due = sdrlist_enabled && current >= provider_next_request("sdrlist", sdrlist_url);
   bool sdrx_due = sdrx_enabled && current >= provider_next_request("sdrx", sdrx_url);
   if (force) {
      Log(LOG_INFO, "receiver.directory", "Standalone directory refresh: forced=yes; provider eligibility (disabled/invalid, due, or cached/rate-limited)");
      Log(LOG_INFO, "receiver.directory", "Directory eligibility: kiwi=%s openwebrx=%s spyserver=%s fmdx=%s ubersdr=%s sdrlist=%s sdrx=%s",
          !kiwi_enabled ? "disabled/invalid" : kiwi_due ? "due" : "not due",
          !open_enabled ? "disabled/invalid" : open_due ? "due" : "not due",
          !spy_enabled ? "disabled/invalid" : spy_due ? "due" : "not due",
          !fmdx_enabled ? "disabled/invalid" : fmdx_due ? "due" : "not due",
          !uber_enabled ? "disabled/invalid" : uber_due ? "due" : "not due",
          !sdrlist_enabled ? "disabled/invalid" : sdrlist_due ? "due" : "not due",
          !sdrx_enabled ? "disabled/invalid" : sdrx_due ? "due" : "not due");
   }
   /* A Receiverbook test must never exceed one request per 24 hours,
    * including repeated Force Refresh clicks. */
   if (receiverbook_test_url(open_url) && !open_due) {
      open_enabled = false;
   }
   /* Pick one provider at a time. Independent persisted deadlines keep a
    * busy upstream from starving other directories. The explicit refresh
    * queues one pass through the enabled feeds. */
   if (force) {
      force_openwebrx_next |= open_enabled;
      force_spyserver_next |= spy_enabled && (spy_due || provider_manual_retry_allowed("spyserver"));
      /* Public registries are rate limited even on repeated user refreshes. */
      force_fmdx_next |= fmdx_enabled && (fmdx_due || provider_manual_retry_allowed("fmdx"));
      force_ubersdr_next |= uber_enabled && (uber_due || provider_manual_retry_allowed("ubersdr"));
      force_sdrlist_next |= sdrlist_enabled && (sdrlist_due || provider_manual_retry_allowed("sdrlist"));
      force_sdrx_next |= sdrx_enabled && (sdrx_due || provider_manual_retry_allowed("sdrx"));
   }
   const char *url = NULL, *selected_provider = NULL;
   if (force && kiwi_enabled) {
      selected_provider = "kiwi"; url = kiwi_url;
   } else if (force_openwebrx_next && open_enabled) {
      selected_provider = "openwebrx"; url = open_url;
      force_openwebrx_next = false;
   } else if (force_spyserver_next && spy_enabled) {
      selected_provider = "spyserver"; url = spy_url;
      force_spyserver_next = false;
   } else if (force_fmdx_next && fmdx_enabled) {
      selected_provider = "fmdx"; url = fmdx_url;
      force_fmdx_next = false;
   } else if (force_ubersdr_next && uber_enabled) {
      selected_provider = "ubersdr"; url = uber_url;
      force_ubersdr_next = false;
   } else if (force_sdrlist_next && sdrlist_enabled) {
      selected_provider = "sdrlist"; url = sdrlist_url;
      force_sdrlist_next = false;
   } else if (force_sdrx_next && sdrx_enabled) {
      selected_provider = "sdrx"; url = sdrx_url;
      force_sdrx_next = false;
   } else if (kiwi_due) {
      selected_provider = "kiwi"; url = kiwi_url;
   } else if (open_due && open_enabled) {
      selected_provider = "openwebrx"; url = open_url;
   } else if (spy_due) {
      selected_provider = "spyserver"; url = spy_url;
   } else if (fmdx_due) {
      selected_provider = "fmdx"; url = fmdx_url;
   } else if (uber_due) {
      selected_provider = "ubersdr"; url = uber_url;
   } else if (sdrlist_due) {
      selected_provider = "sdrlist"; url = sdrlist_url;
   } else if (sdrx_due) {
      selected_provider = "sdrx"; url = sdrx_url;
   }
   if (!url) {
      if (force) Log(LOG_INFO, "receiver.directory", "Directory refresh: no eligible upstream requests");
      return false;
   }
   const bool open_provider = !strcmp(selected_provider, "openwebrx");
   const bool spy_provider = !strcmp(selected_provider, "spyserver");
   const bool fmdx_provider = !strcmp(selected_provider, "fmdx");
   const bool uber_provider = !strcmp(selected_provider, "ubersdr");
   const bool sdrlist_provider = !strcmp(selected_provider, "sdrlist");
   const bool sdrx_provider = !strcmp(selected_provider, "sdrx");
   if (!directory_url_allowed(url)) {
      g_strlcpy(status_text, "Invalid directory HTTPS URL; no request sent.", sizeof(status_text));
      changed();
      return false;
   }
   static gsize curl_ready;

   if (g_once_init_enter(&curl_ready)) {
      CURLcode result = curl_global_init(CURL_GLOBAL_DEFAULT);
      g_once_init_leave(&curl_ready, result == CURLE_OK ? 1 : 2);
   }

   if (curl_ready != 1) {
      return false;
   }
   last_fetch_error[0] = 0;
   job = g_new0(struct directory_job, 1);
   job->started = current;
   job->url = g_strdup(url);
   job->provider = g_strdup(selected_provider);
   /* Host-scoped HTTP download proxy. No effect on WebSocket server links, RTP/media, or a different HTTP origin. */
   GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
   const char *host = uri ? g_uri_get_host(uri) : NULL;
   char *key = host ? g_strdup_printf("http.proxy.%s", host) : NULL;
   const char *proxy = key ? cfg_get(key) : NULL;
   /* Named proxy chosen in SDR Directory settings takes precedence over
    * legacy per-host config. Selection is snapshotted onto this fetch job. */
   char *selected_name=rrclient_database_setting_get("receiver-directory.proxy.updates");
   char *selected_url=selected_name && strcmp(selected_name,"@none")
                       ? rrclient_database_proxy_url(selected_name) : NULL;
   if (selected_name && strcmp(selected_name,"@none")) {
      if (!selected_url) {
         g_strlcpy(last_fetch_error,"Selected SDR directory proxy no longer exists.",sizeof(last_fetch_error));
         g_strlcpy(status_text,last_fetch_error,sizeof(status_text));
         g_free(key);
         if (uri) g_uri_unref(uri);
         g_free(job->url); g_free(job->provider); g_free(job);
         job=NULL;
         g_free(selected_name);
         changed();
         return false;
      }
      proxy=selected_url;
   } else if (selected_name && !strcmp(selected_name,"@none")) {
      proxy=NULL; /* Explicit Direct disables older host-scoped proxies. */
   }

   if (proxy && *proxy) {
      if ((!g_str_has_prefix(proxy, "socks5://") && !g_str_has_prefix(proxy, "socks5h://")) || strlen(proxy) > 512) {
         g_strlcpy(last_fetch_error, "Invalid http.proxy.<host>: expected socks5:// or socks5h:// URL.", sizeof(last_fetch_error));
         g_strlcpy(status_text, last_fetch_error, sizeof(status_text));
         g_free(key);
         g_free(selected_name);
         g_free(selected_url);

         if (uri) {
            g_uri_unref(uri);
         }
         g_free(job->url);
         g_free(job->provider);
         g_free(job);
         job = NULL;
         changed();

         return false;
      }
      job->proxy = g_strdup(proxy);
   }
   g_free(key);
   g_free(selected_name);
   g_free(selected_url);

   if (uri) {
      g_uri_unref(uri);
   }
   job->body = g_string_new(NULL);
   job->delay = DIRECTORY_INTERVAL;

   /* Shift+Refresh explicitly downloads the complete JSON again rather than performing a conditional HTTP validation against the mirror. */
   if (!open_provider && !spy_provider && !fmdx_provider && !uber_provider && !sdrlist_provider && !sdrx_provider && !force && !g_strcmp0(source, url) && payload) {
      job->etag = g_strdup(etag);
      job->modified = g_strdup(modified);
   }

   if (open_provider || spy_provider || fmdx_provider || uber_provider || sdrlist_provider || sdrx_provider) {
      if (!provider_record_attempt(job->provider, url, current + DIRECTORY_INTERVAL)) {
         g_free(job->url);
         g_free(job->provider);
         g_free(job->proxy);
         g_string_free(job->body, TRUE);
         g_free(job);
         job = NULL;
         return false;
      }
   } else {
      if (g_strcmp0(source, url)) {
         directory_invalidate_published();
         g_clear_pointer(&payload, g_free);
         g_clear_pointer(&etag, g_free);
         g_clear_pointer(&modified, g_free);
      }
      g_free(source);
      source = g_strdup(url);
      next_request = current + DIRECTORY_INTERVAL;
      cache_write();
   }
   Log(LOG_INFO, "receiver.directory", "Directory fetch start: provider=%s proxy=%s", job->provider, job->proxy && *job->proxy ? "enabled" : "disabled");
   job->thread = g_thread_new("receiver-directory", fetch, job);
   GSource *source_timer = g_timeout_source_new(50);
   g_source_set_callback(source_timer, finish, NULL, NULL);
   completion_source = directory_attach_source(source_timer);
   g_snprintf(status_text, sizeof(status_text), "Fetching %s directory…", job->provider);
   changed();

   return true;
}

/* Called on the client core context by the passive daily scheduler. Do not emit UI change events or fetch anything while the cache is fresh. */
bool receiver_directory_refresh_due(void) {
   ensure();
   if (job) {
      return false;
   }
   g_autofree char *kiwi_url = kiwi_directory_url();
   g_autofree char *open_url = openwebrx_directory_url();
   g_autofree char *spy_url = spyserver_directory_url();
   g_autofree char *fmdx_url = fmdx_directory_url();
   g_autofree char *uber_url = ubersdr_directory_url();
   g_autofree char *sdrlist_url = sdrlist_directory_url();
   g_autofree char *sdrx_url = sdrx_directory_url();
   time_t current = time(NULL);
   return (kiwi_url && *kiwi_url && directory_url_allowed(kiwi_url) && current >= next_request) ||
          (open_url && *open_url && directory_url_allowed(open_url) && current >= provider_next_request("openwebrx", open_url)) ||
          (spy_url && *spy_url && directory_url_allowed(spy_url) && current >= provider_next_request("spyserver", spy_url)) ||
          (fmdx_url && *fmdx_url && directory_url_allowed(fmdx_url) && current >= provider_next_request("fmdx", fmdx_url)) ||
          (uber_url && *uber_url && directory_url_allowed(uber_url) && current >= provider_next_request("ubersdr", uber_url)) ||
          (sdrlist_url && *sdrlist_url && directory_url_allowed(sdrlist_url) && current >= provider_next_request("sdrlist", sdrlist_url)) ||
          (sdrx_url && *sdrx_url && directory_url_allowed(sdrx_url) && current >= provider_next_request("sdrx", sdrx_url));
}

bool receiver_directory_refresh(void) {
   return receiver_directory_refresh_force(false);
}

void receiver_directory_clear_server_snapshot(void) {
   ensure();

   /* A disconnected rrserver does not invalidate its last verified catalog. Keep the disk cache and the in-memory directory for standalone operation. */
   if (source && !strcmp(source, "rrserver")) {
      g_snprintf(status_text, sizeof(status_text), "Offline: showing %u cached receivers from the last server catalog.", receivers ? receivers->len : 0);
      changed();
   }
}

bool receiver_directory_import_snapshot(const char *data, size_t length, const char *origin) {
   ensure();

   if (job || !data || !length || length > DIRECTORY_MAX_BODY) {
      return false;
   }
   GPtrArray *list = parse(data, length);

   if (!list) {
      return false;
   }
   dict *meta = json2dict(data);
   const char *provider = meta ? dict_get(meta, "provider", "kiwi") : "kiwi";
   bool secondary = !strcmp(provider, "openwebrx") || !strcmp(provider, "spyserver") ||
                    !strcmp(provider, "fmdx") || !strcmp(provider, "ubersdr") || !strcmp(provider, "sdrlist") || !strcmp(provider, "receiverbook") || !strcmp(provider, "sdrx") || !strcmp(provider, "cqdx") || !strcmp(provider, "receiverbook-kiwi");
   if (secondary) {
      /* Independent provider import: preserve Kiwi cache validators/deadline
       * and any unrelated manual/cluster receivers. */
      g_ptr_array_free(receivers, TRUE);
      receivers = list;
      merge_records(provider);
      reload_records();
      restore_states();
      /* An imported catalog counts as fresh for the same provider; don't
       * immediately contact its upstream after a local import/restart. */
      g_autofree char *feed = !strcmp(provider, "spyserver") ? spyserver_directory_url() :
         !strcmp(provider, "openwebrx") ? openwebrx_directory_url() :
         !strcmp(provider, "fmdx") ? fmdx_directory_url() :
         !strcmp(provider, "ubersdr") ? ubersdr_directory_url() :
         !strcmp(provider, "sdrlist") ? sdrlist_directory_url() :
         !strcmp(provider, "sdrx") ? sdrx_directory_url() :
         !strcmp(provider, "cqdx") ? rr_directory_source_url("cqdx", "https://cqdx.io/api/v1/receivers/kiwisdr") :
         !strcmp(provider, "receiverbook-kiwi") ? rr_directory_source_url("receiverbook-kiwi", "https://www.receiverbook.de/map?type=kiwisdr") :
         g_strdup("https://www.receiverbook.de/map?type=openwebrx");
      if (feed && *feed && directory_url_allowed(feed)) {
         provider_record_attempt(provider, feed, time(NULL) + DIRECTORY_INTERVAL);
         provider_record_success(provider, feed, data, length);
      }
      g_snprintf(status_text, sizeof(status_text), "Imported %s provider: %u receivers cached.", provider, receivers->len);
      dict_free(meta);
      changed();
      return true;
   }
   if (meta) {
      dict_free(meta);
   }
   /* A server may republish the same generation every few hours. Do not push the independent HTTPS revalidation deadline forward for identical data: otherwise
    * the daily check can be deferred forever. */
   gboolean unchanged = payload && strlen(payload) == length && !memcmp(payload, data, length);

   if (unchanged) {
      g_ptr_array_free(list, TRUE);
      g_snprintf(status_text, sizeof(status_text), "Server catalog unchanged: %u cached receivers. Next mirror check retained.", receivers->len);
      changed();

      return true;
   }
   g_ptr_array_free(receivers, TRUE);
   receivers = list;
   directory_invalidate_published();
   g_free(payload);
   payload = g_strndup(data, length);
   g_free(source);
   source = g_strdup(origin ? origin : "server");
   g_clear_pointer(&etag, g_free);
   g_clear_pointer(&modified, g_free);
   next_request = time(NULL) + DIRECTORY_INTERVAL;
   merge_records("kiwi");
   restore_states();
   cache_write();
   g_snprintf(status_text, sizeof(status_text), "Server catalog: %u receivers. Cached locally for offline use.", receivers->len);
   changed();

   return true;
}

/* Portable, selective settings bundle. Never copies SQLite pages, credentials
 * or provider snapshot state; favorites can be restored into a clean cache. */
bool receiver_directory_settings_export(const char *path, unsigned sections) {
   bool include_groups = (sections & RR_SETTINGS_FAVORITE_GROUPS) != 0;
   ensure();
   if (!path || !*path || !receivers) {
      return false;
   }
   GString *json = g_string_new("{\n  \"schema\":\"rustyrig-settings-1\",\n  \"favorites\":{\n");
   unsigned count = 0;
   for (guint i = 0; i < receivers->len; i++) {
      const receiver_directory_entry_t *r = g_ptr_array_index(receivers, i);
      if (!(sections & RR_SETTINGS_FAVORITES) || !r->favorite || !r->url || !*r->url) {
         continue;
      }
      char *url = json_escape(r->url);
      char *name = json_escape(r->name ? r->name : "");
      char *driver = json_escape(r->driver ? r->driver : "kiwi");
      char *group = include_groups ? rr_receiver_favorite_group_of(r->url) : NULL;
      char *escaped_group = json_escape(group ? group : "");
      g_string_append_printf(json, "%s    \"%u\":{\"url\":%s,\"name\":%s,\"driver\":%s,\"group\":%s}", count ? ",\n" : "", count, url ? url : "",
                             name ? name : "", driver ? driver : "kiwi", escaped_group ? escaped_group : "");
      free(url);
      free(name);
      free(driver);
      free(escaped_group);
      g_free(group);
      count++;
   }
   g_string_append_printf(json, "\n  },\n  \"favorite_count\":\"%u\"", count);
   if (include_groups) {
      GPtrArray *names = rr_receiver_favorite_groups();
      g_string_append(json, ",\n  \"favorite_groups\":{");
      for (guint i = 0; i < names->len; i++) {
         char *name = json_escape(g_ptr_array_index(names, i));
         g_string_append_printf(json, "%s\n    \"%u\":%s", i ? "," : "", i, name ? name : "");
         free(name);
      }
      g_string_append_printf(json, "\n  },\n  \"favorite_group_count\":\"%u\"", names->len);
      g_ptr_array_unref(names);
   }
   static const char *audio_keys[] = {"audio.playback-rate",  "audio.capture-rate",     "audio.playback-device",
                                      "audio.capture-device", "audio.playback-devices", "audio.capture-devices"};
   if (sections & RR_SETTINGS_AUDIO_DEVICES) {
      g_string_append(json, ",\n  \"audio\":{");
      for (guint i = 0; i < G_N_ELEMENTS(audio_keys); i++) {
         const char *value = cfg_get(audio_keys[i]);
         char *escaped = json_escape(value ? value : "");
         g_string_append_printf(json, "%s\n    \"%s\":%s", i ? "," : "", audio_keys[i] + 6, escaped ? escaped : "");
         free(escaped);
      }
      g_string_append(json, "\n  }");
   }
   if (sections & RR_SETTINGS_THEME) {
      const char *value = cfg_get("theme");
      char *escaped = json_escape(value ? value : "");
      g_string_append_printf(json, ",\n  \"theme\":%s", escaped ? escaped : "");
      free(escaped);
   }
   g_string_append(json, "\n}\n");
   gboolean ok = g_file_set_contents(path, json->str, json->len, NULL);
   if (ok) {
      g_chmod(path, 0600);
   }
   g_string_free(json, TRUE);
   return ok;
}
bool receiver_directory_settings_import(const char *path, unsigned sections) {
   bool include_groups = (sections & RR_SETTINGS_FAVORITE_GROUPS) != 0;
   ensure();
   if (!path || !*path) {
      return false;
   }
   gchar *data = NULL;
   gsize length = 0;
   if (!g_file_get_contents(path, &data, &length, NULL)) {
      return false;
   }
   if (length > 4 * 1024 * 1024 || !g_utf8_validate(data, length, NULL)) {
      g_free(data);
      return false;
   }
   dict *doc = json2dict(data);
   g_free(data);
   if (!doc || g_strcmp0(dict_get(doc, "schema", ""), "rustyrig-settings-1")) {
      if (doc) {
         dict_free(doc);
      }
      return false;
   }
   const char *count_text = dict_get(doc, "favorite_count", "");
   char *end = NULL;
   guint64 count = g_ascii_strtoull(count_text, &end, 10);
   if (end == count_text || *end || count > 10000) {
      dict_free(doc);
      return false;
   }
   if (!(sections & RR_SETTINGS_FAVORITES)) {
      count = 0;
   }
   if (include_groups) {
      const char *groups_text = dict_get(doc, "favorite_group_count", "0");
      char *last = NULL;
      guint64 groups = g_ascii_strtoull(groups_text, &last, 10);
      if (last == groups_text || *last || groups > 64) {
         dict_free(doc);
         return false;
      }
      for (guint64 i = 0; i < groups; i++) {
         char key[80];
         g_snprintf(key, sizeof(key), "favorite_groups.%" G_GUINT64_FORMAT, i);
         const char *name = dict_get(doc, key, "");
         if (!*name || strlen(name) > 80 || !g_utf8_validate(name, -1, NULL)) {
            dict_free(doc);
            return false;
         }
      }
      for (guint64 i = 0; i < groups; i++) {
         char key[80];
         g_snprintf(key, sizeof(key), "favorite_groups.%" G_GUINT64_FORMAT, i);
         const char *name = dict_get(doc, key, "");
         GPtrArray *existing = rr_receiver_favorite_groups();
         gboolean found = FALSE;
         for (guint k = 0; k < existing->len; k++) {
            if (!g_strcmp0(g_ptr_array_index(existing, k), name)) {
               found = TRUE;
            }
         }
         g_ptr_array_unref(existing);
         if (!found && !rr_receiver_favorite_group_create(name)) {
            dict_free(doc);
            return false;
         }
      }
   }
   /* Validate every entry before modifying the local preferences. */
   for (guint64 i = 0; i < count; i++) {
      char key[80];
      g_snprintf(key, sizeof(key), "favorites.%" G_GUINT64_FORMAT ".url", i);
      const char *url = dict_get(doc, key, "");
      char *canonical = canonical_url(url);
      bool valid = *url && strlen(url) <= 511 && canonical != NULL;
      g_free(canonical);
      if (!valid) {
         dict_free(doc);
         return false;
      }
   }
   bool ok = true;
   for (guint64 i = 0; i < count; i++) {
      char key[80];
      g_snprintf(key, sizeof(key), "favorites.%" G_GUINT64_FORMAT ".url", i);
      const char *url = dict_get(doc, key, "");
      g_snprintf(key, sizeof(key), "favorites.%" G_GUINT64_FORMAT ".driver", i);
      const char *driver = dict_get(doc, key, "kiwi");
      g_snprintf(key, sizeof(key), "favorites.%" G_GUINT64_FORMAT ".name", i);
      const char *name = dict_get(doc, key, "");
      g_snprintf(key, sizeof(key), "favorites.%" G_GUINT64_FORMAT ".group", i);
      const char *group = dict_get(doc, key, "");
      if (!receiver_directory_find_url(url)) {
         dict *fields = dict_new();
         dict_add(fields, "driver", driver);
         dict_add(fields, "manual", "1");
         dict_add(fields, "name", *name ? name : url);
         ok = receiver_directory_learn(url, fields) && ok;
         dict_free(fields);
      }
      ok = receiver_directory_set_favorite(url, true) && ok;
      if (include_groups && *group) {
         GPtrArray *groups = rr_receiver_favorite_groups();
         gboolean exists = FALSE;
         for (guint g = 0; g < groups->len; g++) {
            if (!g_strcmp0(g_ptr_array_index(groups, g), group)) {
               exists = TRUE;
            }
         }
         g_ptr_array_unref(groups);
         if (exists || rr_receiver_favorite_group_create(group)) {
            ok = rr_receiver_favorite_group_assign(url, group) && ok;
         } else {
            ok = false;
         }
      }
   }
   static const char *audio_keys[] = {"audio.playback-rate",  "audio.capture-rate",     "audio.playback-device",
                                      "audio.capture-device", "audio.playback-devices", "audio.capture-devices"};
   bool config_changed = false;
   if (sections & RR_SETTINGS_AUDIO_DEVICES) {
      for (guint i = 0; i < G_N_ELEMENTS(audio_keys); i++) {
         char field[80];
         g_snprintf(field, sizeof(field), "audio.%s", audio_keys[i] + 6);
         const char *value = dict_get(doc, field, NULL);
         if (!value) {
            continue;
         }
         if (strlen(value) > 2048 || strpbrk(value, "\r\n")) {
            ok = false;
            continue;
         }
         if ((i < 2) && strcmp(value, "auto") && strcmp(value, "16000") && strcmp(value, "44100") && strcmp(value, "48000")) {
            ok = false;
            continue;
         }
         if (cfg_set_value(audio_keys[i], value)) {
            config_changed = true;
         } else {
            ok = false;
         }
      }
   }
   if (sections & RR_SETTINGS_THEME) {
      const char *theme = dict_get(doc, "theme", NULL);
      if (theme && strlen(theme) < 128 && !strpbrk(theme, "\r\n")) {
         if (cfg_set_value("theme", theme)) {
            config_changed = true;
         } else {
            ok = false;
         }
      }
   }
   if (config_changed && !rrclient_config_save()) {
      ok = false;
   }
   dict_free(doc);
   return ok;
}
bool receiver_directory_favorites_export(const char *path, bool include_groups) {
   return receiver_directory_settings_export(path, RR_SETTINGS_FAVORITES | (include_groups ? RR_SETTINGS_FAVORITE_GROUPS : 0));
}
bool receiver_directory_favorites_import(const char *path, bool include_groups) {
   return receiver_directory_settings_import(path, RR_SETTINGS_FAVORITES | (include_groups ? RR_SETTINGS_FAVORITE_GROUPS : 0));
}
bool receiver_directory_import(const char *path) {
   ensure();

   if (job) {
      return false;
   }
   char *data = NULL;
   size_t length;

   if (!read_bounded(path, DIRECTORY_MAX_BODY, &data, &length)) {
      return false;
   }
   bool imported = receiver_directory_import_snapshot(data, length, "import");
   g_free(data);

   if (!imported) {
      g_strlcpy(status_text, "Import failed: invalid schema-1 SDR provider catalog JSON; cache retained.", sizeof(status_text));
      changed();
   }

   return imported;
}

void receiver_directory_shutdown(void) {
   rrclient_receiver_catalog_shutdown();
   if (manual_add_token) {
      event_off_token(manual_add_token);
      manual_add_token = 0;
   }
   if (manual_passwords) {
      g_hash_table_destroy(manual_passwords);
      manual_passwords = NULL;
   }
   if (manual_usernames) {
      g_hash_table_destroy(manual_usernames);
      manual_usernames = NULL;
   }

   if (learn_source) {
      rrclient_core_source_cancel(&learn_source);
      learn_source = 0;
   }

   if (pending_learn) {
      flush_learn(NULL);
   }

   if (completion_source) {
      rrclient_core_source_cancel(&completion_source);
      completion_source = 0;
   }

   if (job) {
      g_atomic_int_set(&job->cancel, 1);
      job_free();
   }

   if (receivers) {
      g_ptr_array_free(receivers, TRUE);
   }
   receivers = NULL;
   directory_invalidate_published();
   g_clear_pointer(&payload, g_free);
   g_clear_pointer(&source, g_free);
   g_clear_pointer(&etag, g_free);
   g_clear_pointer(&modified, g_free);

   if (cache_db) {
      sqlite3_close(cache_db);
      cache_db = NULL;
   }
   if (preferences_db) {
      sqlite3_close(preferences_db);
      preferences_db = NULL;
   }
   next_request = 0;
   force_openwebrx_after_kiwi = false;
   force_openwebrx_next = false;
   initialized = false;
}

/* Catalog text is remote-supplied: strip formatting/control bytes before
 * putting metadata into chat or status messages. Limit each component. */
static char *receiver_display_component(const char *s) {
   char *valid = g_utf8_make_valid(s ? s : "", -1);
   GString *out = g_string_new("");
   unsigned count = 0;
   for (const char *p = valid; *p && count < 160; p = g_utf8_next_char(p), count++) {
      gunichar ch = g_utf8_get_char(p);
      g_string_append_unichar(out, g_unichar_iscntrl(ch) || g_unichar_type(ch) == G_UNICODE_FORMAT || ch == '{' || ch == '}' ? ' ' : ch);
   }
   g_free(valid);
   return g_string_free(out, FALSE);
}
char *receiver_directory_display(const char *url) {
   const receiver_directory_entry_t *r = receiver_directory_find_url(url);
   char *name = receiver_display_component(r ? r->name : NULL);
   char *location = receiver_display_component(r ? r->location : NULL);
   char *country = receiver_display_component(r ? r->country : NULL);
   char *address = receiver_display_component(url);
   GString *out = g_string_new(NULL);
   if (r) {
      g_string_append_printf(out, "[%s] ", rr_sdr_platform_label(r->driver));
   }
   g_string_append(out, *name ? name : "SDR");
   if (*location) {
      g_string_append_printf(out, " — %s", location);
   }
   if (*country && g_ascii_strcasecmp(country, location) && !strstr(location, country)) {
      g_string_append_printf(out, ", %s", country);
   }
   if (*address) {
      g_string_append_printf(out, " (%s)", address);
   }
   g_free(name);
   g_free(location);
   g_free(country);
   g_free(address);
   return g_string_free(out, FALSE);
}
const receiver_directory_entry_t *receiver_directory_find_url(const char *url) {
   ensure();
   char *normalized = canonical_url(url);
   const receiver_directory_entry_t *found = NULL;

   for (size_t i = 0; normalized && i < receiver_directory_count(); i++) {
      const receiver_directory_entry_t *receiver = receiver_directory_receiver(i);

      if (!strcmp(receiver->url, normalized)) {
         found = receiver;
         break;
      }
   }

   g_free(normalized);

   return found;
}
