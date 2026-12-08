//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_DATABASE_H
#define RRCLIENT_DATABASE_H
#include <stdbool.h>
#include <stddef.h>
#include <glib.h>
#include <librustyaxe/core.h>
/* Opens and initializes the persistent client settings database. */
/* Current schema version, kept in sync with sql/sqlite.client.sql. */
#define RRCLIENT_DB_SCHEMA_VERSION 4
bool rrclient_database_init(void);
void rrclient_database_log_startup(void);
/* Snapshot as a restorable SQLite SQL script; caller frees with g_free(). */
char *rrclient_database_dump_sql(size_t *length);
/* Validate SQL in a separate in-memory database, then replace the live DB. Caller must arrange an application restart immediately after success. */
bool rrclient_database_restore_sql(const char *sql, size_t length);
/* True after import: current in-memory settings must not write over restored DB. */
bool rrclient_database_restart_required(void);
/* Compact client.db; callers free optional failure reason with g_free(). */
bool rrclient_database_compact(gint64 *bytes_before, gint64 *bytes_after, char **reason);
/* Selective cleanup is opt-in. Zero flags means VACUUM only.
 * Never implicitly remove routes for temporarily missing hardware. */
enum {
   RR_DB_CLEAN_UI_WINDOWS = 1u << 0,
   RR_DB_CLEAN_UI_LAYOUT = 1u << 1,
   RR_DB_CLEAN_AUDIO_PRESETS = 1u << 2,
   RR_DB_CLEAN_AUDIO_ROUTES = 1u << 3,
   RR_DB_CLEAN_SDR_STATUS = 1u << 4,
   RR_DB_CLEAN_SDR_HISTORY = 1u << 5
};
bool rrclient_database_compact_selected(unsigned flags, gint64 *before, gint64 *after, char **reason);
/* Destructive standalone CLI maintenance; returns EXIT_SUCCESS/EXIT_FAILURE. */
int rrclient_database_reset(void);
void rrclient_database_shutdown(void);
void rrclient_database_vacuum_configure(void);
void rrclient_database_vacuum_startup(void);
void rrclient_database_vacuum_poll(bool allowed);
void rrclient_database_vacuum_stop(void);
bool rrclient_database_load_profiles(void);
bool rrclient_database_config_save(const char *path);
bool rrclient_database_config_store(void);
/* Persist one live setting without replacing unrelated config overrides. */
bool rrclient_database_config_override_set(const char *key, const char *value);
bool rrclient_database_config_overlay(void);
bool rrclient_database_config_overlay_into(dict *target);
/* Persistent UI preferences, independent of rrclient.cfg save prompts. */
char *rrclient_database_setting_get(const char *key);
bool rrclient_database_setting_set(const char *key, const char *value);
/* Truly discard obsolete settings instead of accumulating empty tombstones. */
bool rrclient_database_setting_delete(const char *key);
/* Enumerate saved prefix keys without exposing the SQLite handle. */
void rrclient_database_setting_foreach_prefix(const char *prefix, void (*callback)(const char *, const char *, void *), void *user);
/* GUI-owned geometry preferences, coalesced by key. */
bool rrclient_database_setting_defer(const char *key, const char *value);
char *rrclient_database_normalize_url(const char *url);
bool rrclient_database_server_set(const char *name, const char *property, const char *value);
bool rrclient_database_server_delete(const char *name);
bool rrclient_database_server_move(const char *name, const char *network);
bool rrclient_database_network_set(const char *name, const char *members);
/* Remove only a group and its memberships; member servers become Ungrouped. */
bool rrclient_database_network_delete(const char *name);
bool rrclient_database_proxy_set(const char *name, const char *url);
bool rrclient_database_proxy_delete(const char *name);
void rrclient_database_proxy_foreach(void (*cb)(const char *, const char *, void *), void *data);
/* Caller frees result; returns NULL for missing names. */
char *rrclient_database_proxy_url(const char *name);
/* Optional panel capability overrides: a clear bit means caller defaults
 * remain in effect. Runtime-only modal/dragging flags are not persisted. */
#define RR_WINDOW_FLAG_RESIZABLE (1u << 0)
#define RR_WINDOW_FLAG_CLOSABLE (1u << 1)
#define RR_WINDOW_FLAG_MINIMIZABLE (1u << 2)
#define RR_WINDOW_FLAG_FLOATING (1u << 3)
#define RR_WINDOW_FLAG_SHRINKWRAP (1u << 4)
#define RR_WINDOW_FLAG_SCROLLBARS (1u << 5)
#define RR_WINDOW_FLAG_ALL ((1u << 6) - 1u)
typedef struct {
   int x, y, width, height;
   int zoom, opacity;                      /* opacity percentage, 30..100 */
   bool rolled, minimized, pinned, hidden; /* explicit user hide, not temporary visibility */
   unsigned flag_mask, flag_values;        /* overridden capabilities and enabled bits */
} rrclient_window_state_t;
/* Session-count expiration: untouched records are pruned after five runs. */
/* Named RX graph route presets; callers retain ownership of their strings. */
/* Per-client watch list. "Any" matches all modes/bands. Automatic worked detection is reserved for the future contact-log integration. */
typedef struct {
   int id;
   const char *callsign, *mode, *band;
   bool auto_mark_worked, worked, cq_only;
   const char *match_type, *comment;
} rrclient_watched_call_t;
void rrclient_database_watched_calls_foreach(void (*callback)(const rrclient_watched_call_t *, void *), void *user);
bool rrclient_database_watched_call_save(int id, const char *callsign, const char *mode, const char *band, bool auto_mark_worked, bool worked,
                                         const char *match_type, bool cq_only);
/* NULL comment preserves the previous comment on updates. */
bool rrclient_database_watched_call_save_comment(int id, const char *callsign, const char *mode, const char *band, bool auto_mark_worked, bool worked,
                                                 const char *match_type, bool cq_only, const char *comment);
bool rrclient_database_watched_call_delete(int id);

bool rrclient_database_audio_profile_save(const char *name, const char *const *ids, const char *routes, size_t count);
char *rrclient_database_vfo_layout_load(void);
bool rrclient_database_vfo_layout_save(const char *order);
bool rrclient_database_audio_profile_delete(const char *name);
void rrclient_database_audio_profile_list(void (*cb)(const char *, void *), void *user);
void rrclient_database_audio_profile_load(const char *name, void (*cb)(const char *, char, void *), void *user);
bool rrclient_database_window_load(const char *id, rrclient_window_state_t *out);
bool rrclient_database_window_save(const char *id, const rrclient_window_state_t *state);
/* Inventory and selectively delete persisted window state. IDs are stable
 * logical window names; callbacks must not retain the borrowed ID. */
void rrclient_database_window_foreach(void (*callback)(const char *id, const rrclient_window_state_t *state, void *user), void *user);
bool rrclient_database_window_delete_selected(const char *const *ids, size_t count, char **error);
/* Replace selected saved records transactionally; no implicit GTK side effects. */
bool rrclient_database_window_update_selected(const char *const *ids, const rrclient_window_state_t *states, size_t count, char **error);
bool rrclient_database_load_themes(void);
bool rrclient_database_theme_set(const char *name, const char *property, const char *value);
#endif
