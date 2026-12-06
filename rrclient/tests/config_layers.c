// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include <assert.h>
#include <unistd.h>
static char site_path[512];
#define RRCLIENT_SYSTEM_CONFIG_PATH site_path
#include <rrclient/config.layers.c>
bool rrclient_database_load_themes(void) {
   return true;
}

/* This fixture tests file-layer precedence, not the SQLite profile store.
 * Model an empty optional client database so the real layer merge still runs. */
bool rrclient_database_config_store(void) {
   return true;
}

bool rrclient_database_config_overlay_into(dict *target) {
   /* Reproduce an older Save Config snapshot that overrides a freshly
    * edited rrclient.cfg. Only an explicit file log.file should win. */
   dict_add(target, "log.file", "/tmp/stale-db-rrclient.log");
   return true;
}

bool rrclient_database_load_profiles(void) {
   return true;
}

int main(void) {
   char directory[] = "/tmp/rrclient-config-layers-XXXXXX";
   assert(mkdtemp(directory));
   char site[512], user[512];
   snprintf(site, sizeof(site), "%s/site.cfg", directory);
   snprintf(user, sizeof(user), "%s/user.cfg", directory);
   FILE *file = fopen(site, "w");
   assert(file);
   fputs("[general]\nlog.level=info\nlog.file=~/rrclient.log\n[server:site]\nserver.url=ws://example.test/ws/\nserver.user=site-user\n", file);
   fclose(file);
   file = fopen(user, "w");
   assert(file);
   fputs("[server:site]\nserver.pass=personal-secret\nserver.user=personal-user\n", file);
   fclose(file);
   dict *merged = read_layers(site, user);
   assert(merged);
   assert(!strcmp(dict_get(merged, "log.level", ""), "info"));
   assert(rrclient_config_file_log_explicit());
   assert(!strcmp(dict_get(merged, "log.file", ""), "~/rrclient.log"));
   assert(rrclient_database_config_overlay_into(merged));
   rrclient_config_restore_file_log(merged);
   assert(!strcmp(dict_get(merged, "log.file", ""), "~/rrclient.log"));
   assert(!strcmp(dict_get(merged, "server:site.server.url", ""), "ws://example.test/ws/"));
   assert(!strcmp(dict_get(merged, "server:site.server.user", ""), "personal-user"));
   assert(!strcmp(dict_get(merged, "server:site.server.pass", ""), "personal-secret"));
   cfg = merged;
   layered = true;
   config_file = strdup(user);
   snprintf(site_path, sizeof(site_path), "%s", site);
   assert(rrclient_config_reload(config_file));
   assert(!strcmp(dict_get(cfg, "server:site.server.pass", ""), "personal-secret"));
   assert(!strcmp(dict_get(cfg, "log.file", ""), "~/rrclient.log"));
   unlink(user);
   assert(rrclient_config_reload(config_file));
   assert(!strcmp(dict_get(cfg, "server:site.server.user", ""), "site-user"));
   assert(!dict_get(cfg, "server:site.server.pass", NULL));
   dict_free(cfg);
   cfg = NULL;
   free((void *)config_file);
   config_file = NULL;
   merged = read_layers(site, user);
   assert(merged && !strcmp(dict_get(merged, "server:site.server.user", ""), "site-user"));
   assert(!dict_get(merged, "server:site.server.pass", NULL));
   assert(rrclient_config_file_log_explicit());
   dict_free(merged);
   /* Without an explicit file value, a destination saved in the client
    * database remains effective. Packaged defaults don't suppress it. */
   file = fopen(site, "w");
   assert(file);
   fputs("[general]\nlog.level=info\n", file);
   fclose(file);
   merged = read_layers(site, user);
   assert(merged && !rrclient_config_file_log_explicit());
   assert(rrclient_database_config_overlay_into(merged));
   rrclient_config_restore_file_log(merged);
   assert(!strcmp(dict_get(merged, "log.file", ""), "/tmp/stale-db-rrclient.log"));
   dict_free(merged);
   unlink(site);
   rmdir(directory);
   puts("PASS: config layering and explicit log.file take precedence over stale DB; DB wins without a file value");
}
