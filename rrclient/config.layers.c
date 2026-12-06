//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Native configuration precedence; frontend-independent.
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <rrclient/config.layers.h>
#include <rrclient/database.h>
#include <librustyaxe/logger.h>
#include <librustyaxe/util.file.h>
#include <errno.h>
/* The runtime logger exposes its config loader; changes run in the core domain. */
extern void load_log_filters_from_config(void);
#ifndef RRCLIENT_SYSTEM_CONFIG_PATH
#define RRCLIENT_SYSTEM_CONFIG_PATH "/etc/rustyrig/rrclient.cfg"
#endif
static bool layered;
static bool config_dirty;
static bool ignore_db_config;
/* Only an explicitly supplied [general] log.file outranks the historic
 * whole-config SQLite snapshot. Packaged defaults do not count. */
static char *file_log_value;
bool rrclient_config_file_log_explicit(void) {
   return file_log_value != NULL;
}
static void rrclient_config_note_file_log(const dict *loaded) {
   free(file_log_value);
   const char *value = loaded ? dict_get((dict *)loaded, "log.file", NULL) : NULL;
   file_log_value = value ? strdup(value) : NULL;
}
/* Config-file log.file is explicit intent; restore it after a general
 * DB snapshot overlays all settings. No-op if only packaged defaults
 * provided log.file, so a GUI-saved destination still works in that case. */
void rrclient_config_restore_file_log(dict *target) {
   if (target && file_log_value) {
      dict_add(target, "log.file", file_log_value);
   }
}
void rrclient_config_set_ignore_db(bool ignore) {
   ignore_db_config = ignore;
}

bool rrclient_config_ignore_db(void) {
   return ignore_db_config;
}

bool rrclient_config_save(void) {
   if (!rrclient_database_config_store()) {
      return false;
   }
   rrclient_config_clear_dirty();

   return true;
}

void rrclient_config_mark_dirty(void) {
   config_dirty = true;
}

bool rrclient_config_is_dirty(void) {
   return config_dirty;
}

void rrclient_config_clear_dirty(void) {
   config_dirty = false;
}

/* Only the local core may change the client's logger. No wire handler exists. */
static void log_level_apply_request(const rr_event_message_t *message, void *user) {
   (void)user;

   if (!message || !message->payload || message->length != sizeof(rrclient_log_level_request_t)) {
      return;
   }
   const rrclient_log_level_request_t *request = message->payload;

   if (!memchr(request->spec, '\0', sizeof(request->spec))) {
      return;
   }
   dict_add(cfg, "log.level", request->spec);
   rrclient_config_mark_dirty();
   log_clear_filters();
   load_log_filters_from_config();
   rr_event_message_t applied = {.name = RRCLIENT_LOG_LEVEL_APPLIED};
   event_emit_message(&applied);
   Log(LOG_INFO, "client.log", "Applied local client log.level filter (config marked dirty)");
}

static void log_file_apply_request(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rrclient_log_file_request_t)) {
      return;
   }
   const rrclient_log_file_request_t *request = message->payload;
   if (!memchr(request->path, 0, sizeof(request->path))) {
      return;
   }
   const char *input = request->path;
   rrclient_log_file_applied_t result = {0};
   g_strlcpy(result.path, input, sizeof(result.path));
   if (*input && strcmp(input, "-")) {
      char *path = expand_path(input);
      if (path && *path && logger_reopen(path)) {
         dict_add(cfg, "log.file", input);
         rrclient_config_mark_dirty();
         result.success = true;
         Log(LOG_INFO, "client.log", "Reopened log.file at %s", path);
      }
      g_free(path);
   }
   rr_event_message_t reply = {.name = RRCLIENT_LOG_FILE_APPLIED, .payload = &result, .length = sizeof(result)};
   event_emit_message(&reply);
}
void rrclient_log_level_register(void) {
   event_on_message_domain_token(RRCLIENT_LOG_LEVEL_REQUEST, log_level_apply_request, NULL, "core");
   event_on_message_domain_token(RRCLIENT_LOG_FILE_REQUEST, log_file_apply_request, NULL, "core");
}

/* The host builds default_cfg before loading any file. Preserve it as the lowest-precedence layer without mutating the shared defaults table. */
static dict *with_defaults(dict *loaded) {
   if (!loaded) {
      return NULL;
   }
   dict *merged = dict_new();

   if (!merged || (default_cfg && dict_merge(merged, default_cfg)) || dict_merge(merged, loaded)) {
      dict_free(merged);
      dict_free(loaded);

      return NULL;
   }
   dict_free(loaded);

   return merged;
}

/* Named themes are source records; only theme.* contains active values. */
void rrclient_theme_apply(void) {
   if (!cfg) {
      return;
   }
   const char *active = dict_get(cfg, "theme", "Stock");
   /* Reset the previously selected theme's values before applying a new one. */
   const char *default_key;
   char *default_value;
   int di = 0;

   if (default_cfg) {
      while ((di = dict_enumerate(default_cfg, di, &default_key, &default_value)) >= 0) {
         if (!strncmp(default_key, "theme.", 6)) {
            dict_add(cfg, default_key, default_value ? default_value : "");
         }
      }
   }

   if (!active || !*active || !strcmp(active, "Stock")) {
      return;
   }
   size_t prefix_len = strlen(active) + sizeof("theme:");
   char *prefix = malloc(prefix_len + 1);

   if (!prefix) {
      return;
   }
   snprintf(prefix, prefix_len + 1, "theme:%s.", active);
   size_t len = strlen(prefix);
   dict *values = dict_new();

   if (!values) {
      free(prefix);

      return;
   }
   const char *key;
   char *value;
   int index = 0;
   while ((index = dict_enumerate(cfg, index, &key, &value)) >= 0) {
      if (!strncmp(key, prefix, len)) {
         char *dest = malloc(strlen(key + len) + sizeof("theme."));

         if (!dest) {
            continue;
         }
         sprintf(dest, "theme.%s", key + len);
         dict_add(values, dest, value ? value : "");
         free(dest);
      }
   }
   dict_merge(cfg, values);
   dict_free(values);
   free(prefix);
}

char *rrclient_user_config_path(void) {
   const char *home_dir = getenv("HOME");

   if (!home_dir || !*home_dir) {
      return NULL;
   }
   size_t size = strlen(home_dir) + sizeof("/.config/rrclient.cfg");
   char *path = malloc(size);

   if (path) {
      snprintf(path, size, "%s/.config/rrclient.cfg", home_dir);
   }

   return path;
}

static dict *read_layers(const char *system_path, const char *user_path) {
   dict *combined = file_exists(system_path) ? cfg_load(system_path) : dict_new();

   if (!combined) {
      return NULL;
   }

   if (file_exists(user_path)) {
      dict *override = cfg_load(user_path);

      if (!override || dict_merge(combined, override)) {
         dict_free(combined);
         combined = NULL;
      }
      dict_free(override);
   }

   if (combined) {
      rrclient_config_note_file_log(combined);
   }
   return with_defaults(combined);
}

bool rrclient_config_load(void) {
   layered = false;

   if (config_file) {
      dict *loaded = cfg_load(config_file);
      rrclient_config_note_file_log(loaded);
      cfg = with_defaults(loaded);

      if (cfg) {
         rrclient_theme_apply();
      }

      return cfg != NULL;
   }
#ifndef _WIN32
#else
   extern const char *configs[];
   extern const int num_configs;
   char *path = find_file_by_list(configs, num_configs);

   if (!path) {
      return false;
   }
   config_file = path;
   dict *loaded = cfg_load(path);
   rrclient_config_note_file_log(loaded);
   cfg = with_defaults(loaded);

   return cfg != NULL;
#endif
   config_file = rrclient_user_config_path();

   if (!config_file) {
      return false;
   }
   layered = true;
   cfg = read_layers(RRCLIENT_SYSTEM_CONFIG_PATH, config_file);

   if (cfg) {
      rrclient_theme_apply();
   }

   return cfg != NULL;
}

/* A file-only reload is an explicit recovery operation. The DB's saved profiles and themes are separate from the config override snapshot. */
bool rrclient_config_reload_mode(const char *path, bool include_db_overrides) {
   dict *replacement = NULL;

   if (layered && (!path || !strcmp(path, config_file))) {
      replacement = read_layers(RRCLIENT_SYSTEM_CONFIG_PATH, config_file);
   } else {
      const char *source = path ? path : config_file;
      dict *loaded = source ? cfg_load(source) : NULL;
      rrclient_config_note_file_log(loaded);
      replacement = with_defaults(loaded);
   }

   if (!replacement) {
      return false;
   }

   if (include_db_overrides && !rrclient_database_config_overlay_into(replacement)) {
      dict_free(replacement);

      return false;
   }
   rrclient_config_restore_file_log(replacement);
   bool ok = cfg_apply_new(cfg, replacement);

   if (ok) {
      /* A file-only config reload never hides saved profiles or themes. */
      if (!rrclient_database_load_profiles()) {
         Log(LOG_WARN, "config", "Unable to reload saved server profiles");
      }

      if (!rrclient_database_load_themes()) {
         Log(LOG_WARN, "config", "Unable to reload saved themes");
      }
      rrclient_theme_apply();
      rrclient_config_clear_dirty();
   }

   return ok;
}

bool rrclient_config_reload(const char *path) {
   return rrclient_config_reload_mode(path, !ignore_db_config);
}

static void config_reload_request(const rr_event_message_t *message, void *user) {
   (void)user;

   if (!message || !message->payload || message->length != sizeof(rrclient_config_reload_request_t)) {
      return;
   }
   const rrclient_config_reload_request_t *request = message->payload;
   bool use_db = request->from_db;

   if (rrclient_config_reload_mode(NULL, use_db)) {
      Log(LOG_INFO, "config", "Reloaded %s configuration (server profiles/themes retained)", use_db ? "saved SQLite overlay" : "rrclient.cfg bootstrap");
   } else {
      Log(LOG_WARN, "config", "Unable to reload %s configuration; current settings retained", use_db ? "SQLite" : "file");
   }
}

void rrclient_config_reload_register(void) {
   event_on_message_domain_token(RRCLIENT_CONFIG_RELOAD_REQUEST, config_reload_request, NULL, "core");
}
