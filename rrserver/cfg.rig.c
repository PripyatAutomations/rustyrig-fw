// rrserver/cfg.rig.c: scoped configuration for named rig instances
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* The server's SQLite feature switch is generated in build_config.h.
 * This translation unit must use the same feature flags as callers in
 * events.admin.c and audio.routing.c. */
#if __has_include("build_config.h")
#include "build_config.h"
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>

#include <librustyaxe/core.h>
#include <rrserver/cfg.rig.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
#include <rrserver/database.h>
/* Core state (users, authentication, auditing) always stays on masterdb.
 * File-only configuration uses this independent RAM SQLite handle; graph
 * and card writes still get transactions and revision checks, but disappear
 * when rrserver exits. FULLMUTEX permits callers on admin/audio threads. */
static GMutex transient_config_mutex;
static sqlite3 *transient_config_db;
sqlite3 *rr_server_config_db(void) {
   if (cfg_get_bool("core.dynamic-config", true)) {
      return masterdb;
   }
   g_mutex_lock(&transient_config_mutex);
   if (!transient_config_db) {
      sqlite3 *opened = NULL;
      int rc = sqlite3_open_v2(":memory:", &opened, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL);
      if (rc == SQLITE_OK) {
         transient_config_db = opened;
      } else {
         Log(LOG_CRIT, "config", "Cannot initialize in-memory configuration SQLite: %s", opened ? sqlite3_errmsg(opened) : "out of memory");
         if (opened) {
            sqlite3_close(opened);
         }
      }
   }
   sqlite3 *db = transient_config_db;
   g_mutex_unlock(&transient_config_mutex);
   return db;
}
/* Node-wide settings are deliberately staged for restart. Never change the
 * live dictionary from an admin request or accept arbitrary config keys. */
static const rr_server_setup_setting_t setup_settings[] = {
   {"station.description", "Station description", "text", NULL, NULL, 200},
   {"station.location", "Station location", "text", NULL, NULL, 120},
   {"station.gps.position", "Manual station latitude,longitude", "position", NULL, NULL, 64},
   {"gps.output", "GPS serial output", "choice", "position,nmea", NULL, 0},
   {"gpsd.target", "GPS target (station or rig alias)", "target", NULL, NULL, 63},
   {"gpsd.url", "GPS daemon TCP endpoint", "gps-url", NULL, NULL, 200},
   {"gpsd.device", "GPS daemon device selector", "text", NULL, NULL, 200},
   {"audio.device-backend", "Default audio provider", "choice", "alsa,pulse", NULL, 0},
   {"audio.device-rate", "Default audio sample rate", "choice", "44100,48000", NULL, 0},
   {"audio.pipeline-mode", "Default audio pipeline", "choice", "generated,configured", NULL, 0},
   {"audio.routing.auto", "Automatically connect default RX graph", "bool", NULL, NULL, 0},
   {"audio.test-mode", "Advertise audio test modes", "bool", NULL, NULL, 0},
   {"serial.enable", "Enable configured serial exports", "bool", NULL, NULL, 0},
   {"media.direct.enabled", "Enable direct RTP audio", "bool", NULL, NULL, 0},
   {"rtp.enabled", "Enable default RTP pool", "bool", NULL, NULL, 0},
   {"record.rx", "Record received audio", "bool", NULL, NULL, 0},
   {"record.tx", "Record transmitted audio", "bool", NULL, NULL, 0},
   {"bridge.proxy-enabled", "Allow server-hosted SDR bridges", "bool", NULL, NULL, 0},
   {"net.mesh-linking", "Enable automatic mesh links", "bool", NULL, NULL, 0},
   {"backend.poll-interval", "Rig poll interval (ms)", "number", NULL, NULL, 60000},
   {"backend.announce-interval", "Rig announcement interval (s)", "number", NULL, NULL, 3600},
   {"backend.hamlib-timeout-ms", "Default Hamlib timeout (ms)", "number", NULL, NULL, 5000},
   {"module:rrserver-gpsd.options", "GPS daemon receiver", "bool", NULL, "rrserver-gpsd", 0},
   {"module:rrserver-gps-nmea.options", "Serial NMEA receiver", "bool", NULL, "rrserver-gps-nmea", 0}
};
/* Check the installed module file without loading it or changing runtime state. */
bool rr_server_setup_module_installed(const char *module) {
   const char *dir = cfg_get("path.modules");
   if (!module || !*module || !dir || !g_path_is_absolute(dir) ||
       strchr(module, '/') || strchr(module, '\\')) {
      return false;
   }
   char *filename = g_strconcat(module, ".so", NULL);
   char *path = g_build_filename(dir, filename, NULL);
   bool installed = g_file_test(path, G_FILE_TEST_IS_REGULAR);
   g_free(path);
   g_free(filename);
   return installed;
}
static GHashTable *setup_active;
const rr_server_setup_setting_t *rr_server_setup_setting_at(unsigned index) {
   return index < G_N_ELEMENTS(setup_settings) ? &setup_settings[index] : NULL;
}
static const rr_server_setup_setting_t *setup_find(const char *key) {
   for (unsigned i = 0; key && i < G_N_ELEMENTS(setup_settings); i++) {
      if (!strcmp(key, setup_settings[i].key)) {
         return &setup_settings[i];
      }
   }
   return NULL;
}
static bool setup_validate(const rr_server_setup_setting_t *spec, const char *value) {
   if (!spec || !value || strlen(value) > 200 || !g_utf8_validate(value, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   if (!strcmp(spec->kind, "bool")) {
      return !strcmp(value, "true") || !strcmp(value, "false");
   }
   if (!strcmp(spec->kind, "choice")) {
      gchar **choices = g_strsplit(spec->choices, ",", -1);
      bool ok = g_strv_contains((const gchar *const *)choices, value);
      g_strfreev(choices);
      return ok;
   }
   if (!strcmp(spec->kind, "number")) {
      char *end = NULL;
      guint64 n = g_ascii_strtoull(value, &end, 10);
      return *value && strspn(value, "0123456789") == strlen(value) &&
         !*end && n > 0 && n <= spec->limit;
   }
   if (!strcmp(spec->kind, "target")) {
      return strlen(value) <= spec->limit && rr_rig_config_alias_valid(value);
   }
   if (!strcmp(spec->kind, "position")) {
      if (!*value) {
         return true;
      }
      char *end = NULL;
      double lat = g_ascii_strtod(value, &end);
      if (end == value || *end != ',' || !(lat >= -90. && lat <= 90.)) {
         return false;
      }
      const char *lon_start = end + 1;
      double lon = g_ascii_strtod(lon_start, &end);
      return end != lon_start && !*end && lon >= -180. && lon <= 180.;
   }
   if (!strcmp(spec->kind, "gps-url")) {
      if (!g_str_has_prefix(value, "tcp://")) {
         return false;
      }
      const char *host = value + 6;
      const char *port = strrchr(host, ':');
      if (!port || port == host || !port[1] || strpbrk(host, " /?#@\\") ||
          strspn(port + 1, "0123456789") != strlen(port + 1)) {
         return false;
      }
      guint64 n = g_ascii_strtoull(port + 1, NULL, 10);
      return n > 0 && n <= 65535;
   }
   return strlen(value) <= spec->limit;
}
static bool setup_table(sqlite3 *db) {
   return db && sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS server_setup_settings("
      "key TEXT PRIMARY KEY,value TEXT NOT NULL)", NULL, NULL, NULL) == SQLITE_OK;
}
static char *setup_effective(const rr_server_setup_setting_t *spec) {
   const char *v = cfg_get(spec->key);
   if (spec->module) {
      return g_strdup(v && strcmp(v, "noload") && strcmp(v, "disabled") &&
                      strcmp(v, "off") ? "true" : "false");
   }
   if (!strcmp(spec->kind, "bool") && v) {
      return g_strdup(!g_ascii_strcasecmp(v, "true") || !strcmp(v, "1") ||
                      !g_ascii_strcasecmp(v, "yes") || !g_ascii_strcasecmp(v, "on") ? "true" : "false");
   }
   return g_strdup(v ? v : "");
}
bool rr_server_setup_setting_read(const rr_server_setup_setting_t *spec, char **saved, char **active) {
   if (!spec || !saved || !active) {
      return false;
   }
   *active = setup_effective(spec);
   *saved = g_strdup(*active);
   /* Never disclose embedded credentials from a hand-edited GPS URL. */
   if (!strcmp(spec->kind, "gps-url") && !setup_validate(spec, *active)) {
      g_free(*saved);
      g_free(*active);
      *saved = g_strdup("[unsupported endpoint; edit server file]");
      *active = g_strdup(*saved);
      return false;
   }
   if (!cfg_get_bool("core.dynamic-config", true)) {
      return true;
   }
   sqlite3 *db = rr_server_config_db();
   sqlite3_stmt *stmt = NULL;
   bool ok = setup_table(db) && sqlite3_prepare_v2(db,
      "SELECT value FROM server_setup_settings WHERE key=?1", -1, &stmt, NULL) == SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(stmt, 1, spec->key, -1, SQLITE_STATIC);
      int rc = sqlite3_step(stmt);
      if (rc == SQLITE_ROW) {
         const char *value = (const char *)sqlite3_column_text(stmt, 0);
         if (setup_validate(spec, value)) {
            g_free(*saved);
            *saved = g_strdup(value);
         } else {
            ok = false;
         }
      } else if (rc != SQLITE_DONE) {
         ok = false;
      }
   }
   sqlite3_finalize(stmt);
   return ok;
}
bool rr_server_setup_setting_save(const char *key, const char *expected, const char *value) {
   const rr_server_setup_setting_t *spec = setup_find(key);
   if (!setup_validate(spec, value) || !expected || !cfg_get_bool("core.dynamic-config", true)) {
      return false;
   }
   if (spec->module && !strcmp(value, "true")) {
      bool installed = rr_server_setup_module_installed(spec->module);
      if (!installed) {
         return false;
      }
   }
   sqlite3 *db = rr_server_config_db();
   if (!setup_table(db) || sqlite3_exec(db, "SAVEPOINT setup_setting", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   char *saved = NULL, *active = NULL;
   bool ok = rr_server_setup_setting_read(spec, &saved, &active) && !strcmp(saved, expected);
   g_free(saved);
   g_free(active);
   sqlite3_stmt *stmt = NULL;
   if (ok) {
      ok = sqlite3_prepare_v2(db, "INSERT INTO server_setup_settings(key,value) VALUES(?1,?2) "
         "ON CONFLICT(key) DO UPDATE SET value=excluded.value", -1, &stmt, NULL) == SQLITE_OK;
   }
   if (ok) {
      sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 2, value, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);
   if (ok) {
      ok = sqlite3_exec(db, "RELEASE SAVEPOINT setup_setting", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(db, "ROLLBACK TO SAVEPOINT setup_setting; RELEASE SAVEPOINT setup_setting", NULL, NULL, NULL);
   }
   return ok;
}
void rr_server_setup_settings_reapply(void) {
   if (!setup_active || !cfg_get_bool("core.dynamic-config", true)) {
      return;
   }
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, setup_active);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      const rr_server_setup_setting_t *spec = setup_find(key);
      if (spec) {
         const char *v = spec->module ? (!strcmp(value, "true") ? "" : "noload") : value;
         if (dict_add(cfg, key, v) != 0) {
            Log(LOG_WARN, "config.setup", "Could not restore active setting %s", (const char *)key);
         }
      }
   }
}
bool rr_server_setup_settings_start(void) {
   if (!cfg_get_bool("core.dynamic-config", true)) {
      return true;
   }
   sqlite3 *db = rr_server_config_db();
   sqlite3_stmt *stmt = NULL;
   if (!setup_table(db) || sqlite3_prepare_v2(db,
       "SELECT key,value FROM server_setup_settings", -1, &stmt, NULL) != SQLITE_OK) {
      return false;
   }
   g_clear_pointer(&setup_active, g_hash_table_destroy);
   setup_active = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   int rc;
   while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
      const char *key = (const char *)sqlite3_column_text(stmt, 0);
      const char *value = (const char *)sqlite3_column_text(stmt, 1);
      const rr_server_setup_setting_t *spec = setup_find(key);
      if (setup_validate(spec, value)) {
         if (spec->module && !strcmp(value, "true")) {
            bool installed = rr_server_setup_module_installed(spec->module);
            if (!installed) {
               Log(LOG_WARN, "config.setup", "Optional module %s unavailable; not enabling", spec->module);
               continue;
            }
         }
         g_hash_table_insert(setup_active, g_strdup(key), g_strdup(value));
      } else {
         Log(LOG_WARN, "config.setup", "Ignoring invalid saved setup setting");
      }
   }
   sqlite3_finalize(stmt);
   if (rc != SQLITE_DONE) {
      g_clear_pointer(&setup_active, g_hash_table_destroy);
      return false;
   }
   rr_server_setup_settings_reapply();
   return true;
}

/* Read once, after masterdb opens. These overrides take effect when
 * backends are constructed at startup, never halfway through an active CAT
 * transaction. Restart is required after an admin update. */
static GHashTable *backend_overrides;
static bool backend_overrides_loaded;

/* Called only once all config consumers and queued audit writers stopped. */
bool rr_server_config_db_close(void) {
   g_mutex_lock(&transient_config_mutex);
   bool ok = true;
   if (transient_config_db) {
      int rc = sqlite3_close(transient_config_db);
      if (rc != SQLITE_OK) {
         fprintf(stderr, "rrserver: transient config database close failed: %s (%d)\n",
                 sqlite3_errmsg(transient_config_db), rc);
         ok = false;
      } else {
         transient_config_db = NULL;
      }
   }
   g_clear_pointer(&backend_overrides, g_hash_table_destroy);
   g_clear_pointer(&setup_active, g_hash_table_destroy);
   backend_overrides_loaded = false;
   g_mutex_unlock(&transient_config_mutex);
   return ok;
}

static void backend_overrides_load(void) {
   if (backend_overrides_loaded) {
      return;
   }
   sqlite3 *configdb = rr_server_config_db();
   if (!configdb) {
      return;
   }
   backend_overrides_loaded = true;
   backend_overrides = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   /* The in-memory store starts empty; never touch persisted backend
    * settings when core.dynamic-config=false. */
   if (sqlite3_exec(configdb,
                    "CREATE TABLE IF NOT EXISTS server_rig_backend_settings("
                    "alias TEXT NOT NULL,key TEXT NOT NULL,value TEXT NOT NULL,"
                    "PRIMARY KEY(alias,key))",
                    NULL, NULL, NULL) != SQLITE_OK) {
      return;
   }
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(configdb, "SELECT alias,key,value FROM server_rig_backend_settings", -1, &stmt, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(stmt) == SQLITE_ROW) {
      const char *alias = (const char *)sqlite3_column_text(stmt, 0);
      const char *key = (const char *)sqlite3_column_text(stmt, 1);
      const char *value = (const char *)sqlite3_column_text(stmt, 2);
      if (!rr_rig_config_alias_valid(alias) || !key || !value) {
         continue;
      }
      gchar *name = g_strdup_printf("%s.%s", alias, key);
      g_hash_table_replace(backend_overrides, name, g_strdup(value));
   }
   sqlite3_finalize(stmt);
}
static const char *backend_override_get(const char *alias, const char *key) {
   if (!rr_rig_config_alias_valid(alias) || !key) {
      return NULL;
   }
   backend_overrides_load();
   if (!backend_overrides) {
      return NULL;
   }
   gchar *name = g_strdup_printf("%s.%s", alias, key);
   const char *value = g_hash_table_lookup(backend_overrides, name);
   g_free(name);
   return value;
}
#endif

/* Refresh only the affected rig's override layer after its worker has
 * stopped. Other rigs retain their existing borrowed configuration strings.
 * The caller holds the per-rig reconfiguration interlock. */
bool rr_rig_config_refresh_alias(const char *alias) {
#ifdef USE_SQLITE
   if (!rr_rig_config_alias_valid(alias)) {
      return false;
   }
   backend_overrides_load();
   sqlite3 *configdb = rr_server_config_db();
   if (!backend_overrides || !configdb) {
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(configdb, "SELECT key,value FROM server_rig_backend_settings WHERE alias=?1", -1, &stmt, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
   GHashTable *fresh = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   int rc;
   while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
      const char *key = (const char *)sqlite3_column_text(stmt, 0);
      const char *value = (const char *)sqlite3_column_text(stmt, 1);
      if (!key || !value) {
         continue;
      }
      gchar *name = g_strdup_printf("%s.%s", alias, key);
      g_hash_table_replace(fresh, name, g_strdup(value));
   }
   sqlite3_finalize(stmt);
   if (rc != SQLITE_DONE) {
      g_hash_table_destroy(fresh);
      return false;
   }
   gchar *prefix = g_strdup_printf("%s.", alias);
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, backend_overrides);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      if (g_str_has_prefix(key, prefix)) {
         g_hash_table_iter_remove(&iter);
      }
   }
   g_free(prefix);
   g_hash_table_iter_init(&iter, fresh);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      g_hash_table_replace(backend_overrides, g_strdup(key), g_strdup(value));
   }
   g_hash_table_destroy(fresh);
   return true;
#else
   (void)alias;
   return false;
#endif
}

#define RR_RIG_CONFIG_KEY_MAX 256

bool rr_rig_config_alias_valid(const char *alias) {
   if (!alias || !*alias) {
      return false;
   }

   for (const unsigned char *p = (const unsigned char *)alias; *p; p++) {
      if (!isalnum(*p) && *p != '_' && *p != '-') {
         return false;
      }
   }

   return true;
}

static bool rr_rig_config_key(char *buf, size_t len, const char *alias, const char *key) {
   if (!buf || !len || !rr_rig_config_alias_valid(alias) || !key || !*key) {
      return false;
   }
   int written = snprintf(buf, len, "rig:%s.%s", alias, key);

   return written > 0 && (size_t)written < len;
}

bool rr_rig_config_section_cb(const char *path, int line, const char *section, const char *buf) {
   if (!path || !section || strncmp(section, "rig:", 4) != 0 || !buf) {
      return true;
   }
   const char *alias = section + 4;

   if (!rr_rig_config_alias_valid(alias)) {
      Log(LOG_CRIT, "cfg.rig", "Invalid rig alias in [%s] at %s:%d", section, path, line);

      return true;
   }

   char *copy = strdup(buf);

   if (!copy) {
      return true;
   }
   char *value = strchr(copy, '=');

   if (!value) {
      Log(LOG_CRIT, "cfg.rig", "Missing '=' in [%s] at %s:%d", section, path, line);
      free(copy);

      return true;
   }
   *value++ = '\0';
   while (*value && isspace((unsigned char)*value)) {
      value++;
   }
   char *key_end = copy + strlen(copy);
   while (key_end > copy && isspace((unsigned char)key_end[-1])) {
      *--key_end = '\0';
   }
   char *value_end = value + strlen(value);
   while (value_end > value && isspace((unsigned char)value_end[-1])) {
      *--value_end = '\0';
   }

   if (!*copy || !*value) {
      Log(LOG_CRIT, "cfg.rig", "Empty key/value in [%s] at %s:%d", section, path, line);
      free(copy);

      return true;
   }

   char fullkey[RR_RIG_CONFIG_KEY_MAX];

   if (!rr_rig_config_key(fullkey, sizeof(fullkey), alias, copy) || dict_add(cfg, fullkey, value) != 0) {
      Log(LOG_CRIT, "cfg.rig", "Unable to store %s for [%s] at %s:%d", copy, section, path, line);
      free(copy);

      return true;
   }
   free(copy);

   return true;
}

/* The file remains the baseline. Additional backend definitions may be
 * provisioned from an authorized client and become rigs on next startup.
 * No configured alias is lost when dynamic config is turned off. */
char *rr_rig_config_instances(void) {
   const char *file = cfg_get("rig.instances");
   GString *joined = g_string_new("");
   /* A deleted rig must not be revived just because its original alias is
    * still present in a package-owned [rig] baseline. */
   gchar **configured = g_strsplit_set(file ? file : "", " ,\\t\\r\\n", -1);
   for (guint i = 0; configured && configured[i]; i++) {
      const char *alias = configured[i];
      const char *deleted = *alias ? backend_override_get(alias, "deleted") : NULL;
      if (!*alias || (deleted && !strcmp(deleted, "true"))) {
         continue;
      }
      if (joined->len) {
         g_string_append_c(joined, ' ');
      }
      g_string_append(joined, alias);
   }
   g_strfreev(configured);
#ifdef USE_SQLITE
   if (masterdb && cfg_get_bool("core.dynamic-config", true)) {
      sqlite3_stmt *st = NULL;
      if (sqlite3_prepare_v2(masterdb,
                             "SELECT DISTINCT alias FROM server_rig_backend_settings "
                             "WHERE key='backend' ORDER BY alias",
                             -1, &st, NULL) == SQLITE_OK) {
         while (sqlite3_step(st) == SQLITE_ROW) {
            const char *alias = (const char *)sqlite3_column_text(st, 0);
            const char *deleted = backend_override_get(alias, "deleted");
            if (!rr_rig_config_alias_valid(alias) ||
                (deleted && !strcmp(deleted, "true"))) {
               continue;
            }
            bool found = false;
            gchar **tokens = g_strsplit_set(joined->str, " ,\\t\\r\\n", -1);
            for (guint i = 0; tokens && tokens[i]; i++) {
               if (!strcmp(tokens[i], alias)) {
                  found = true;
                  break;
               }
            }
            g_strfreev(tokens);
            if (!found) {
               if (joined->len) {
                  g_string_append_c(joined, ' ');
               }
               g_string_append(joined, alias);
            }
         }
      }
      sqlite3_finalize(st);
   }
#endif
   return g_string_free(joined, FALSE);
}
bool rr_rig_config_init(void) {
   return cfg_add_callback(NULL, "rig:*", rr_rig_config_section_cb);
}

const char *rr_rig_config_get(const char *alias, const char *key) {
   char fullkey[RR_RIG_CONFIG_KEY_MAX];

   if (!rr_rig_config_key(fullkey, sizeof(fullkey), alias, key)) {
      return NULL;
   }

#ifdef USE_SQLITE
   const char *override = backend_override_get(alias, key);
   if (override) {
      return override;
   }
#endif
   return cfg_get(fullkey);
}

char *rr_rig_config_get_exp(const char *alias, const char *key) {
   char fullkey[RR_RIG_CONFIG_KEY_MAX];

   if (!rr_rig_config_key(fullkey, sizeof(fullkey), alias, key)) {
      return NULL;
   }

#ifdef USE_SQLITE
   const char *override = backend_override_get(alias, key);
   if (override) {
      return g_strdup(override);
   }
#endif
   return (char *)cfg_get_exp(fullkey);
}

int rr_rig_config_get_int(const char *alias, const char *key, int default_value) {
   char fullkey[RR_RIG_CONFIG_KEY_MAX];

   if (!rr_rig_config_key(fullkey, sizeof(fullkey), alias, key)) {
      return default_value;
   }

#ifdef USE_SQLITE
   const char *override = backend_override_get(alias, key);
   if (override) {
      char *end = NULL;
      long parsed = strtol(override, &end, 10);
      if (end != override && !*end && parsed >= INT32_MIN && parsed <= INT32_MAX) {
         return (int)parsed;
      }
   }
#endif
   return cfg_get_int(fullkey, default_value);
}

bool rr_rig_config_get_bool(const char *alias, const char *key, bool default_value) {
   char fullkey[RR_RIG_CONFIG_KEY_MAX];

   if (!rr_rig_config_key(fullkey, sizeof(fullkey), alias, key)) {
      return default_value;
   }

#ifdef USE_SQLITE
   const char *override = backend_override_get(alias, key);
   if (override) {
      if (!g_ascii_strcasecmp(override, "true")) {
         return true;
      }
      if (!g_ascii_strcasecmp(override, "false")) {
         return false;
      }
   }
#endif
   return cfg_get_bool(fullkey, default_value);
}

uint32_t rr_rig_config_default_vfo_mask(void) {
   const char *alias = cfg_get("rig.default");
   char *first_alias = NULL;

   if (!alias || !*alias) {
      const char *instances = cfg_get("rig.instances");

      if (!instances) {
         return 0;
      }
      while (*instances && (isspace((unsigned char)*instances) || *instances == ',')) {
         instances++;
      }
      size_t len = strcspn(instances, " ,\t\r\n");

      if (!len) {
         return 0;
      }
      first_alias = strndup(instances, len);
      alias = first_alias;
   }
   const char *configured = rr_rig_config_get(alias, "vfos");
   free(first_alias);

   if (!configured) {
      return 0;
   }

   uint32_t mask = 0;
   char **tokens = g_strsplit_set(configured, " ,\t\r\n", -1);

   for (size_t i = 0; tokens && tokens[i]; i++) {
      if (strlen(tokens[i]) != 1 || !isalpha((unsigned char)tokens[i][0])) {
         continue;
      }
      int index = toupper((unsigned char)tokens[i][0]) - 'A';

      if (index >= 0 && index < 32) {
         mask |= UINT32_C(1) << index;
      }
   }

   g_strfreev(tokens);

   return mask;
}
