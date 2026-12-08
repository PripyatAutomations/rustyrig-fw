// SPDX-License-Identifier: GPL-2.0-only
/* Local operator's directory *sources*, not downloaded receiver metadata.
 * Provider feeds use separate server-owned caches once connected. */
#include <rrclient/directory.sources.edit.h>
#include <glib/gstdio.h>
#include <string.h>
#include <stdlib.h>

#define SOURCE_MAX 64u
static char *profile_path(void) {
   const char *override = g_getenv("RR_SDR_SOURCE_CONFIG_PATH");
   if (override && g_path_is_absolute(override)) {
      return g_strdup(override);
   }
   return g_build_filename(g_get_user_config_dir(), "rustyrig", "sdr-source-profiles.ini", NULL);
}
void rr_directory_source_free(gpointer data) {
   rr_directory_source_t *r = data;
   if (!r) {
      return;
   }
   g_free(r->id);
   g_free(r->name);
   g_free(r->provider);
   g_free(r->url);
   g_free(r->group);
   g_free(r);
}
rr_directory_source_t *rr_directory_source_clone(const rr_directory_source_t *r) {
   if (!r) {
      return NULL;
   }
   rr_directory_source_t *copy = g_new0(rr_directory_source_t, 1);
   copy->id = g_strdup(r->id);
   copy->name = g_strdup(r->name);
   copy->provider = g_strdup(r->provider);
   copy->url = g_strdup(r->url);
   copy->group = g_strdup(r->group);
   copy->priority = r->priority;
   copy->enabled = r->enabled;
   return copy;
}
static bool valid_provider(const char *s) {
   const char *const allowed[] = {"auto", "kiwi", "openwebrx", "spyserver", "ubersdr", "fmdx", "sdrlist", "receiverbook", "sdrx", "cqdx", "receiverbook-kiwi", "websdr", "phantomsdr", "novasdr", "web888", "sdrpp", "soapyremote", "rtl_tcp", "ka9q"};
   for (unsigned i = 0; i < G_N_ELEMENTS(allowed); i++) {
      if (!g_strcmp0(s, allowed[i])) {
         return true;
      }
   }
   return false;
}
/* Only accept a confidently recognized directory. Airspy publishes
 * a machine-readable SpyServer listing at /directory/status.json;
 * the HTML map itself is not a JSON feed. */
const char *rr_directory_source_detect(const char *url, const char *body) {
   if (body && *body && strlen(body) <= 8u * 1024u * 1024u) {
      /* Provider appears in verified envelope; the normal import parser
       * still validates schema, lengths, URL policy, and every row. */
      const char *p = strstr(body, "\"provider\"");
      if (p) {
         const char *colon = strchr(p, ':');
         if (colon && colon - p < 32) {
            const char *start = colon + 1;
            while (g_ascii_isspace(*start)) {
               start++;
            }
            if (!strncmp(start, "\"kiwi\"", 6)) {
               return "kiwi";
            }
            if (!strncmp(start, "\"openwebrx\"", 11)) {
               return "openwebrx";
            }
            if (!strncmp(start, "\"ubersdr\"", 9)) return "ubersdr";
            if (!strncmp(start, "\"fmdx\"", 6)) return "fmdx";
            if (!strncmp(start, "\"sdrlist\"", 9)) return "sdrlist";
            if (!strncmp(start, "\"cqdx\"", 6)) return "cqdx";
            if (!strncmp(start, "\"receiverbook-kiwi\"", 19)) return "receiverbook-kiwi";
         }
      }
   }
   if (!url || !*url) {
      return NULL;
   }
   GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
   if (!uri) {
      return NULL;
   }
   const char *host = g_uri_get_host(uri), *path = g_uri_get_path(uri);
   const char *found = NULL;
   if (host && (!g_ascii_strcasecmp(host, "kiwisdr.com") || g_str_has_suffix(host, ".kiwisdr.com") || !g_ascii_strcasecmp(host, "aethersdr.com") ||
                g_str_has_suffix(host, ".aethersdr.com"))) {
      found = "kiwi";
   } else if (host && !g_ascii_strcasecmp(host, "sdr-list.xyz") && path && !strcmp(path, "/api/v1/receivers")) {
      found = "sdrlist";
   } else if (host && !g_ascii_strcasecmp(host, "sdrx.io") && path && !strcmp(path, "/stations.json")) {
      found = "sdrx";
   } else if (host && !g_ascii_strcasecmp(host, "cqdx.io") && path && !strcmp(path, "/api/v1/receivers/kiwisdr")) {
      found = "cqdx";
   } else if (host && !g_ascii_strcasecmp(host, "instances.ubersdr.org")) {
      found = "ubersdr";
   } else if (host && !g_ascii_strcasecmp(host, "servers.fmdx.org")) {
      found = "fmdx";
   } else if (host && (!g_ascii_strcasecmp(host, "airspy.com") || !g_ascii_strcasecmp(host, "www.airspy.com")) && path &&
              !strcmp(path, "/directory/status.json")) {
      found = "spyserver"; /* Classified only until catalog adapter exists. */
   } else if (host && (!g_ascii_strcasecmp(host, "receiverbook.de") || g_str_has_suffix(host, ".receiverbook.de"))) {
      const char *query = g_uri_get_query(uri);
      if (query && strstr(query, "type=openwebrx")) {
         found = "openwebrx";
      } else if (query && strstr(query, "type=kiwisdr")) {
         found = "receiverbook-kiwi";
      } else if (query && strstr(query, "type=kiwi")) {
         found = "kiwi";
      }
   } else if (host && (!g_ascii_strcasecmp(host, "openwebrx.de") || g_str_has_suffix(host, ".openwebrx.de"))) {
      found = "openwebrx";
   } else if (path && g_strrstr(path, "openwebrx") && g_str_has_suffix(path, ".json")) {
      found = "openwebrx";
   } else if (path && g_strrstr(path, "kiwi") && g_str_has_suffix(path, ".json")) {
      found = "kiwi";
   }
   /* Known public listings with no supported feed parser stay unknown. */
   g_uri_unref(uri);
   return found;
}
const char *rr_directory_source_provider(const rr_directory_source_t *r) {
   if (!r || !r->provider) {
      return NULL;
   }
   return strcmp(r->provider, "auto") ? r->provider : rr_directory_source_detect(r->url, NULL);
}
bool rr_directory_source_validate(const rr_directory_source_t *r) {
   if (!r || !r->id || !*r->id || strlen(r->id) > 64 || !r->name || !*r->name || strlen(r->name) > 128 || !r->group || strlen(r->group) > 128 ||
       !valid_provider(r->provider) || !r->url || strlen(r->url) > 2048 || r->priority < -1000 || r->priority > 1000) {
      return false;
   }
   if (strspn(r->id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                     "0123456789_-") != strlen(r->id)) {
      return false;
   }
   /* A valid HTTPS source profile is not necessarily a supported feed.
    * SpyServer needs its own JSON normalization adapter before fetch. */
   if (!*r->url) {
      return !r->enabled;
   }
   GUri *uri = g_uri_parse(r->url, G_URI_FLAGS_NONE, NULL);
   if (!uri) {
      return false;
   }
   const char *scheme = g_uri_get_scheme(uri), *host = g_uri_get_host(uri);
   bool loopback = host && (!g_strcmp0(host, "localhost") || !g_strcmp0(host, "127.0.0.1") || !g_strcmp0(host, "::1"));
   bool valid = scheme && host && *host && !g_uri_get_userinfo(uri) && !g_uri_get_fragment(uri) &&
                (!g_strcmp0(scheme, "https") || (loopback && !g_strcmp0(scheme, "http")));
   if (valid) {
      for (const char *p = r->url; *p; p++) {
         if ((unsigned char)*p <= 32 || (unsigned char)*p == 127) {
            valid = false;
         }
      }
   }
   g_uri_unref(uri);
   return valid;
}
static rr_directory_source_t *preset(const char *id, const char *name, const char *provider, const char *url, bool enabled, int priority) {
   rr_directory_source_t *r = g_new0(rr_directory_source_t, 1);
   r->id = g_strdup(id);
   r->name = g_strdup(name);
   r->provider = g_strdup(provider);
   r->url = g_strdup(url);
   r->group = g_strdup("Public directories");
   r->enabled = enabled;
   r->priority = priority;
   return r;
}
GPtrArray *rr_directory_sources_load(void) {
   GPtrArray *items = g_ptr_array_new_with_free_func(rr_directory_source_free);
   char *path = profile_path();
   GKeyFile *key = g_key_file_new();
   bool configured = g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, NULL);
   if (!configured) {
      g_ptr_array_add(items, preset("kiwi", "KiwiSDR", "kiwi", "https://cdn.aethersdr.com/kiwi.json", true, 100));
      g_ptr_array_add(items, preset("openwebrx", "OpenWebRX", "openwebrx", "", false, 90));
      g_ptr_array_add(items, preset("spyserver", "Airspy SpyServer", "auto", "https://airspy.com/directory/status.json", true, 80));
      /* Native JSON directories; refresh through separate bounded daily provider caches. */
      g_ptr_array_add(items, preset("ubersdr", "UberSDR Directory", "ubersdr", "https://instances.ubersdr.org/api/instances", true, 70));
      g_ptr_array_add(items, preset("fmdx", "FM-DX Webservers", "fmdx", "https://servers.fmdx.org/api/", true, 60));
      g_ptr_array_add(items, preset("sdrlist", "SDR List (PhantomSDR+, NovaSDR, UberSDR, etc.)",
                                    "sdrlist", "https://sdr-list.xyz/api/v1/receivers", true, 50));
      /* Browser reference URLs, not verified machine-readable feeds. */
      g_ptr_array_add(items, preset("websdr", "Classic WebSDR directory (browser)", "websdr",
                                    "https://www.websdr.org/", true, 30));
      g_ptr_array_add(items, preset("web888", "Web-888 receiver directory (browser)", "web888",
                                    "https://www.rx-888.com/web/rx.html", true, 20));
      /* Catalog references without a verified machine-readable bulk API.
       * Keep disabled to avoid treating HTML as JSON or scraping operators. */
      g_ptr_array_add(items, preset("sdrx", "SDRx.io experimental station list (24h cache)",
                                    "sdrx", "https://sdrx.io/stations.json", false, 45));
      g_ptr_array_add(items, preset("receiverbook", "Receiverbook online OpenWebRX catalog (cluster cached)",
                                    "receiverbook", "https://www.receiverbook.de/map?type=openwebrx", true, 19));
      g_ptr_array_add(items, preset("cqdx", "CQDX KiwiSDR public listing (6h source, daily cache)", "cqdx",
                                    "https://cqdx.io/api/v1/receivers/kiwisdr", true, 18));
      g_ptr_array_add(items, preset("receiverbook-kiwi", "Receiverbook KiwiSDR map (cluster cached)", "receiverbook-kiwi",
                                    "https://www.receiverbook.de/map?type=kiwisdr", true, 16));
      g_ptr_array_add(items, preset("phantom-official", "PhantomSDR official receiver list (browser)",
                                    "phantomsdr", "https://phantomsdr.github.io/servers", true, 18));
      g_ptr_array_add(items, preset("phantom-community", "Community SDR List (browser)",
                                    "phantomsdr", "https://sdr.shbrg.nl/sdr/", true, 17));
   } else {
      gsize count = 0;
      char **groups = g_key_file_get_groups(key, &count);
      for (gsize i = 0; i < count && items->len < SOURCE_MAX; i++) {
         if (!g_str_has_prefix(groups[i], "source:")) {
            continue;
         }
         rr_directory_source_t *r = g_new0(rr_directory_source_t, 1);
         r->id = g_strdup(groups[i] + 7);
         r->name = g_key_file_get_string(key, groups[i], "name", NULL);
         r->provider = g_key_file_get_string(key, groups[i], "provider", NULL);
         r->url = g_key_file_get_string(key, groups[i], "url", NULL);
         r->group = g_key_file_get_string(key, groups[i], "group", NULL);
         if (!r->group) {
            r->group = g_strdup("");
         }
         r->priority = g_key_file_get_integer(key, groups[i], "priority", NULL);
         r->enabled = g_key_file_get_boolean(key, groups[i], "enabled", NULL);
         if (rr_directory_source_validate(r)) {
            g_ptr_array_add(items, r);
         } else {
            rr_directory_source_free(r);
         }
      }
      g_strfreev(groups);
   }
   /* Existing installations saved their own source list before new
    * platform catalogs shipped. Add only the new presets once, preserving
    * all existing enable/disable, priority and URL choices. On subsequent
    * saves a schema marker ensures operator-deleted presets stay deleted. */
   if (configured && !g_key_file_has_key(key, "catalog", "presets_v6", NULL)) {
      struct { const char *id, *name, *provider, *url; gboolean enabled; int priority; } additions[] = {
         {"sdrlist", "SDR List (PhantomSDR+, NovaSDR, UberSDR, etc.)", "sdrlist", "https://sdr-list.xyz/api/v1/receivers", TRUE, 50},
         {"sdrx", "SDRx.io experimental station list (24h cache)", "sdrx", "https://sdrx.io/stations.json", FALSE, 45},
         {"websdr", "Classic WebSDR directory (browser)", "websdr", "https://www.websdr.org/", TRUE, 30},
         {"web888", "Web-888 receiver directory (browser)", "web888", "https://www.rx-888.com/web/rx.html", TRUE, 20},
         {"receiverbook", "Receiverbook VHF/UHF and HF reference (browser)", "receiverbook", "https://www.receiverbook.de/map?type=openwebrx", TRUE, 19},
         {"phantom-official", "PhantomSDR official receiver list (browser)", "phantomsdr", "https://phantomsdr.github.io/servers", TRUE, 18},
         {"phantom-community", "Community SDR List (browser)", "phantomsdr", "https://sdr.shbrg.nl/sdr/", TRUE, 17}
      };
      for (guint a = 0; a < G_N_ELEMENTS(additions) && items->len < SOURCE_MAX; ++a) {
         gboolean present = FALSE;
         for (guint j = 0; j < items->len; ++j) {
            const rr_directory_source_t *src = g_ptr_array_index(items, j);
            if (!g_strcmp0(src->id, additions[a].id)) { present = TRUE; break; }
         }
         if (!present)
            g_ptr_array_add(items, preset(additions[a].id, additions[a].name, additions[a].provider,
                                          additions[a].url, additions[a].enabled, additions[a].priority));
      }
   }
   /* New native Kiwi directory sources for existing configurations:
    * merge once, never resurrect a source the user removes later. */
   if (configured && !g_key_file_has_key(key,"catalog","presets_v7",NULL)) {
      const struct { const char *id,*name,*url; int priority; } extra[] = {
         {"cqdx","CQDX KiwiSDR public listing (6h source, daily cache)",
          "https://cqdx.io/api/v1/receivers/kiwisdr",18},
         {"receiverbook-kiwi","Receiverbook KiwiSDR map (cluster cached)",
          "https://www.receiverbook.de/map?type=kiwisdr",16}
      };
      for (guint a=0;a<G_N_ELEMENTS(extra) && items->len<SOURCE_MAX;a++) {
         bool exists=false;
         for (guint j=0;j<items->len;j++) {
            rr_directory_source_t *src=g_ptr_array_index(items,j);
            if (!strcmp(src->id,extra[a].id)) {exists=true;break;}
         }
         if (!exists) g_ptr_array_add(items,preset(extra[a].id,extra[a].name,
                                                  extra[a].id,extra[a].url,true,extra[a].priority));
      }
   }
   /* Temporarily suspend the unresponsive Cloudflare-backed SDRx feed for
    * existing profiles as well. Leave its URL and cached receivers intact so
    * operators can re-enable the feed when its endpoint works again. */
   for (guint i=0;i<items->len;++i) {
      rr_directory_source_t *source=g_ptr_array_index(items,i);
      if (!g_strcmp0(source->id,"sdrx") &&
          !g_strcmp0(source->url,"https://sdrx.io/stations.json"))
         source->enabled=false;
   }
   /* Migrate our original Receiverbook browser preset only; preserve
    * operator-modified providers and URLs. A supported machine-readable
    * cache is now published by rrserver from the map's embedded JSON. */
   for (guint i=0;i<items->len;++i) {
      rr_directory_source_t *src=g_ptr_array_index(items,i);
      if (!strcmp(src->id,"receiverbook") &&
          !strcmp(src->provider,"websdr") &&
          !strcmp(src->url,"https://www.receiverbook.de/")) {
         g_free(src->provider);
         src->provider=g_strdup("receiverbook");
         g_free(src->url);
         src->url=g_strdup("https://www.receiverbook.de/map?type=openwebrx");
      }
   }
   /* Temporary beta policy: enable all known directory presets, including
    * browser-reference sources. Those are visible/bookmarked only; the
    * HTTP catalog scheduler supports only explicitly parsed JSON providers.
    * A blank OpenWebRX feed cannot be enabled until a URL is supplied. */
   if (configured && !g_key_file_has_key(key, "catalog", "presets_v4", NULL)) {
      const char *const ids[] = {"kiwi","openwebrx","spyserver","ubersdr","fmdx",
         "sdrlist","websdr","web888","receiverbook","phantom-official","phantom-community"};
      for (guint i=0;i<items->len;++i) {
         rr_directory_source_t *item=g_ptr_array_index(items,i);
         for (guint j=0;j<G_N_ELEMENTS(ids);++j)
            if (!g_strcmp0(item->id,ids[j]) && item->url && *item->url) {
               item->enabled=true;
               break;
            }
      }
   }
   g_key_file_unref(key);
   g_free(path);
   return items;
}
bool rr_directory_sources_save(const GPtrArray *items) {
   if (!items || items->len > SOURCE_MAX) {
      return false;
   }
   GKeyFile *key = g_key_file_new();
   g_key_file_set_boolean(key, "catalog", "presets_v6", TRUE);
   g_key_file_set_boolean(key, "catalog", "presets_v7", TRUE);
   GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal);
   bool valid = true;
   for (guint i = 0; i < items->len; i++) {
      const rr_directory_source_t *r = g_ptr_array_index((GPtrArray *)items, i);
      if (!rr_directory_source_validate(r) || g_hash_table_contains(ids, r->id)) {
         valid = false;
         break;
      }
      g_hash_table_add(ids, r->id);
      char *section = g_strdup_printf("source:%s", r->id);
      g_key_file_set_string(key, section, "name", r->name);
      g_key_file_set_string(key, section, "provider", r->provider);
      g_key_file_set_string(key, section, "url", r->url);
      g_key_file_set_string(key, section, "group", r->group);
      g_key_file_set_integer(key, section, "priority", r->priority);
      g_key_file_set_boolean(key, section, "enabled", r->enabled);
      g_free(section);
   }
   g_hash_table_unref(ids);
   char *path = profile_path(), *dir = g_path_get_dirname(path);
   if (valid && !g_mkdir_with_parents(dir, 0700)) {
      gsize length = 0;
      char *text = g_key_file_to_data(key, &length, NULL);
      valid = g_file_set_contents(path, text, (gssize)length, NULL);
      if (valid) {
         g_chmod(path, 0600);
      }
      g_free(text);
   } else {
      valid = false;
   }
   g_free(dir);
   g_free(path);
   g_key_file_unref(key);
   return valid;
}
int rr_directory_source_priority(const char *provider) {
   if (!provider) {
      return 0;
   }
   GPtrArray *items = rr_directory_sources_load();
   int best = -1001;
   for (guint i = 0; i < items->len; i++) {
      rr_directory_source_t *r = g_ptr_array_index(items, i);
      if (r->enabled && !g_strcmp0(rr_directory_source_provider(r), provider) && r->priority > best) {
         best = r->priority;
      }
   }
   g_ptr_array_unref(items);
   return best == -1001 ? 0 : best;
}
char *rr_directory_source_url(const char *provider, const char *fallback) {
   /* An untouched installation preserves its existing cfg_get fallback. */
   char *path = profile_path();
   bool configured = g_file_test(path, G_FILE_TEST_EXISTS);
   g_free(path);
   if (!configured) {
      return g_strdup(fallback ? fallback : "");
   }
   GPtrArray *items = rr_directory_sources_load();
   const rr_directory_source_t *best = NULL;
   bool explicitly_listed = false;
   for (guint i = 0; i < items->len; i++) {
      const rr_directory_source_t *r = g_ptr_array_index(items, i);
      if (g_strcmp0(rr_directory_source_provider(r), provider)) {
         continue;
      }
      explicitly_listed = true;
      if (!r->enabled || !*r->url) {
         continue;
      }
      if (!best || r->priority > best->priority) {
         best = r;
      }
   }
   char *value = best ? g_strdup(best->url) : g_strdup(explicitly_listed ? "" : fallback ? fallback : "");
   g_ptr_array_unref(items);
   return value;
}
