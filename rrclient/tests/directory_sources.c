// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/directory.sources.edit.h>
#include <rrclient/receiver.sources.h>
#include <glib/gstdio.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
   /* Source directory and receiver platform are independent visibility axes. */
   assert(G_N_ELEMENTS(rr_sdr_source_options) >= 19);
   guint all = RR_SDR_SOURCE_ALL;
   assert(rr_sdr_source_visible("spyserver", "sdrx", FALSE, all));
   assert(!rr_sdr_source_visible("spyserver", "sdrx", FALSE, all & ~RR_SDR_SOURCE_SDRX));
   assert(!rr_sdr_source_visible("spyserver", "sdrx", FALSE, all & ~RR_SDR_SOURCE_SPYSERVER));
   assert(rr_sdr_source_visible("openwebrx", "receiverbook", FALSE, all));
   assert(!rr_sdr_source_visible("openwebrx", "receiverbook", FALSE, all & ~RR_SDR_SOURCE_RECEIVERBOOK));
   assert(rr_sdr_source_visible("kiwi","cqdx",FALSE,all));
   assert(!rr_sdr_source_visible("kiwi","cqdx",FALSE,all & ~RR_SDR_SOURCE_CQDX));
   assert(!rr_sdr_source_visible("kiwi","cqdx",FALSE,all & ~RR_SDR_SOURCE_KIWI));
   assert(rr_sdr_source_visible("kiwi","receiverbook-kiwi",FALSE,all));
   assert(!rr_sdr_source_visible("kiwi","receiverbook-kiwi",FALSE,
                                 all & ~RR_SDR_SOURCE_RECEIVERBOOK_KIWI));
   assert(rr_sdr_source_visible("novasdr", "sdrlist", FALSE, all));
   assert(!rr_sdr_source_visible("novasdr", "sdrlist", FALSE, all & ~RR_SDR_SOURCE_NOVASDR));
   assert(!rr_sdr_source_visible("novasdr", "sdrlist", FALSE, all & ~RR_SDR_SOURCE_SDRLIST));
   assert(rr_sdr_source_visible("unknown-driver", "unknown-catalog", FALSE, all));
   assert(!rr_sdr_source_visible("kiwi", "manual", TRUE, all & ~RR_SDR_SOURCE_MANUAL));
   char *tmp = g_dir_make_tmp("rr-sdr-sources-XXXXXX", NULL);
   assert(tmp);
   char *path = g_build_filename(tmp, "sources.ini", NULL);
   g_setenv("RR_SDR_SOURCE_CONFIG_PATH", path, TRUE);
   GPtrArray *sources = rr_directory_sources_load();
   assert(sources && sources->len == 14);
   const rr_directory_source_t *spy = NULL, *owrx = NULL, *uber = NULL, *fmdx = NULL, *sdrlist = NULL, *websdr = NULL, *web888 = NULL, *sdrx = NULL, *receiverbook = NULL;
   for (guint i = 0; i < sources->len; i++) {
      const rr_directory_source_t *src = g_ptr_array_index(sources, i);
      if (!g_strcmp0(src->id, "spyserver")) {
         spy = src;
      }
      if (!g_strcmp0(src->id, "openwebrx")) {
         owrx = src;
      }
      if (!g_strcmp0(src->id, "ubersdr")) uber = src;
      if (!g_strcmp0(src->id, "fmdx")) fmdx = src;
      if (!g_strcmp0(src->id, "sdrlist")) sdrlist = src;
      if (!g_strcmp0(src->id, "websdr")) websdr = src;
      if (!g_strcmp0(src->id, "web888")) web888 = src;
      if (!g_strcmp0(src->id, "sdrx")) sdrx = src;
      if (!g_strcmp0(src->id, "receiverbook")) receiverbook = src;
   }
   assert(spy && spy->enabled && !strcmp(spy->url, "https://airspy.com/directory/status.json"));
   assert(owrx && !owrx->enabled && !*owrx->url);
   assert(uber && uber->enabled && !strcmp(uber->url, "https://instances.ubersdr.org/api/instances"));
   assert(fmdx && fmdx->enabled && !strcmp(fmdx->url, "https://servers.fmdx.org/api/"));
   assert(sdrlist && sdrlist->enabled && !strcmp(sdrlist->url, "https://sdr-list.xyz/api/v1/receivers"));
   assert(websdr && websdr->enabled && web888 && web888->enabled);
   /* SDRx is retained as an opt-in source until its API becomes reliable. */
   assert(sdrx && !sdrx->enabled && !strcmp(sdrx->url, "https://sdrx.io/stations.json"));
   assert(receiverbook && receiverbook->enabled && !strcmp(receiverbook->url, "https://www.receiverbook.de/map?type=openwebrx"));
   bool cqdx=false, rbkiwi=false;
   for (guint i=0;i<sources->len;i++) {
      const rr_directory_source_t *src=g_ptr_array_index(sources,i);
      if (!strcmp(src->id,"cqdx")) cqdx=src->enabled &&
         !strcmp(src->url,"https://cqdx.io/api/v1/receivers/kiwisdr");
      if (!strcmp(src->id,"receiverbook-kiwi")) rbkiwi=src->enabled &&
         !strcmp(src->url,"https://www.receiverbook.de/map?type=kiwisdr");
   }
   assert(cqdx && rbkiwi);
   assert(!strcmp(rr_directory_source_detect("https://cqdx.io/api/v1/receivers/kiwisdr",NULL),"cqdx"));
   assert(!strcmp(rr_directory_source_detect("https://www.receiverbook.de/map?type=kiwisdr",NULL),"receiverbook-kiwi"));
   assert(!strcmp(rr_directory_source_detect(sdrlist->url, NULL), "sdrlist"));
   assert(!strcmp(rr_directory_source_detect(sdrx->url, NULL), "sdrx"));
   assert(!strcmp(rr_directory_source_provider(spy), "spyserver"));
   char *url = rr_directory_source_url("kiwi", "https://fallback.invalid/kiwi.json");
   assert(!strcmp(url, "https://fallback.invalid/kiwi.json"));
   g_free(url);
   assert(!strcmp(rr_directory_source_detect("https://other.invalid/openwebrx.json", NULL), "openwebrx"));
   assert(!strcmp(rr_directory_source_detect("https://other.invalid/data", "{\"schema\":1,\"provider\":\"kiwi\",\"receivers\":[]}"), "kiwi"));
   assert(!strcmp(rr_directory_source_detect("https://airspy.com/directory/status.json", NULL), "spyserver"));
   /* The browser map is HTML, not the machine-readable SpyServer feed. */
   assert(rr_directory_source_detect("https://airspy.com/directory/", NULL) == NULL);
   assert(rr_directory_source_detect("https://fakeairspy.com/directory/status.json", NULL) == NULL);
   assert(!strcmp(rr_directory_source_detect("https://www.receiverbook.de/map?type=openwebrx", NULL), "openwebrx"));
   assert(!strcmp(rr_directory_source_detect("https://www.receiverbook.de/map?type=kiwi", NULL), "kiwi"));
   rr_directory_source_t *other = g_new0(rr_directory_source_t, 1);
   other->id = g_strdup("second");
   other->name = g_strdup("Operator mirror");
   other->provider = g_strdup("auto");
   other->url = g_strdup("https://example.invalid/kiwi-list.json");
   other->group = g_strdup("My feeds");
   other->priority = 200;
   other->enabled = true;
   assert(rr_directory_source_validate(other));
   g_ptr_array_add(sources, other);
   assert(rr_directory_sources_save(sources));
   GPtrArray *readback = rr_directory_sources_load();
   assert(readback->len == sources->len);
   url = rr_directory_source_url("kiwi", "https://fallback.invalid/");
   assert(!strcmp(url, other->url));
   g_free(url);
   /* Validating an unsafe source must reject credential and non-TLS URLs. */
   rr_directory_source_t bad = *other;
   bad.url = "http://remote.invalid/list.json";
   assert(!rr_directory_source_validate(&bad));
   bad.url = "https://user:secret@example.invalid/kiwi.json";
   assert(!rr_directory_source_validate(&bad));
   bad.url = "http://127.0.0.1:8888/list.json";
   assert(rr_directory_source_validate(&bad));
   g_ptr_array_unref(readback);
   /* Simulate an existing user's pre-v2 source file. Newly shipped
    * presets appear once, without resetting a custom source/priority. */
   GKeyFile *legacy = g_key_file_new();
   assert(g_key_file_load_from_file(legacy, path, G_KEY_FILE_NONE, NULL));
   g_key_file_remove_key(legacy, "catalog", "presets_v6", NULL);
   g_key_file_remove_group(legacy, "source:sdrlist", NULL);
   g_key_file_remove_group(legacy, "source:websdr", NULL);
   g_key_file_remove_group(legacy, "source:web888", NULL);
   gsize legacy_len = 0;
   char *legacy_data = g_key_file_to_data(legacy, &legacy_len, NULL);
   assert(g_file_set_contents(path, legacy_data, (gssize)legacy_len, NULL));
   g_free(legacy_data);
   g_key_file_unref(legacy);
   GPtrArray *migrated = rr_directory_sources_load();
   assert(migrated && migrated->len == sources->len);
   assert(!strcmp(rr_directory_source_provider(g_ptr_array_index(migrated, 0)), "kiwi"));
   assert(rr_directory_sources_save(migrated));
   GPtrArray *saved = rr_directory_sources_load();
   assert(saved && saved->len == migrated->len);
   g_ptr_array_unref(saved);
   g_ptr_array_unref(migrated);
   g_ptr_array_unref(sources);
   assert(g_unlink(path) == 0);
   assert(g_rmdir(tmp) == 0);
   g_free(path);
   g_free(tmp);
   puts("PASS: directory type auto-detection, URL validation, priorities and persisted groups");
   return 0;
}
