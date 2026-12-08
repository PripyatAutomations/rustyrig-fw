//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Cached directory metadata. Browsing never contacts receiver endpoints.
#ifndef RRCLIENT_RECEIVER_DIRECTORY_H
#define RRCLIENT_RECEIVER_DIRECTORY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <librustyaxe/dict.h>
typedef struct {
   const char *driver; // First provider: kiwi. Other receiver types use their own policy.
   char *catalog, *url, *name, *description, *location, *country, *contact, *antenna, *hardware, *grid, *profile, *profile_summary, *properties;
   int users, users_max, ext_api, profile_count;
   bool offline, flagged, deleted, favorite, missing_upstream, manual;
   long long last_seen, learned_at;
   char *local_state, *local_reason;
   long long state_updated, last_connected;
   uint64_t low_hz, high_hz;
} receiver_directory_entry_t;
/* Copied cross-thread catalog row; no borrowed pointers cross to GTK. */
typedef struct {
   char driver[32], catalog[32], url[512], name[512], description[512], location[512], country[128], contact[512], antenna[512], hardware[512], grid[64], profile[160],
      profile_summary[2048], properties[512], local_state[128], local_reason[512];
   int users, users_max, ext_api, profile_count;
   bool offline, flagged, deleted, favorite, missing_upstream, manual;
   long long last_seen, learned_at, state_updated, last_connected;
   uint64_t low_hz, high_hz;
} rr_receiver_directory_snapshot_row_t;
typedef struct {
   uint32_t count;
   char status[512], info[1024], error[512], source[1024];
   uint8_t busy;
} rr_receiver_directory_snapshot_header_t;
size_t receiver_directory_count(void);
const receiver_directory_entry_t *receiver_directory_receiver(size_t index);
const receiver_directory_entry_t *receiver_directory_find_url(const char *url);
/* Allocated plain-text name, location and address for connection notices. */
char *receiver_directory_display(const char *url);
const char *receiver_directory_status(void);
char *receiver_directory_info(void); // Caller frees.
bool receiver_directory_busy(void);
const char *receiver_directory_fetch_url(void);
const char *receiver_directory_last_error(void);
const char *receiver_directory_source_url(void);
bool receiver_directory_refresh(void);
/* No network activity until an upstream mirror is due for revalidation. */
bool receiver_directory_refresh_due(void);
/* Explicit user refresh: skip the disk-cache deadline and conditional HTTP validators. */
bool receiver_directory_refresh_force(bool force);
bool receiver_directory_import(const char *path);
/* Validated server snapshot, applied atomically to the client SQLite cache. */
bool receiver_directory_import_snapshot(const char *data, size_t length, const char *origin);
void receiver_directory_clear_server_snapshot(void);
void receiver_directory_queue_learn(const char *url, dict *fields);
/* Manual receivers are kept separate from refreshed public catalog entries.
 * Credentials are intentionally not persisted in receiver metadata. */
#define RR_RECEIVER_MANUAL_ADD_EVENT "client.receiver.manual.add"
typedef struct {
   char url[512], name[256], driver[32], profile[160], username[128], password[129], proxy_profile[128], user_group[81];
   bool proxy, connect;
} rr_receiver_manual_add_t;
bool receiver_directory_add_manual(const rr_receiver_manual_add_t *request);
const char *receiver_directory_manual_password(const char *url);
const char *receiver_directory_manual_username(const char *url);
bool receiver_directory_learn(const char *url, dict *fields);
bool receiver_directory_record_connection(const char *url);
bool receiver_directory_set_favorite(const char *url, bool favorite);
#define RR_SETTINGS_FAVORITES 1u
#define RR_SETTINGS_FAVORITE_GROUPS 2u
#define RR_SETTINGS_AUDIO_DEVICES 4u
#define RR_SETTINGS_THEME 8u
bool receiver_directory_settings_export(const char *path, unsigned sections);
bool receiver_directory_settings_import(const char *path, unsigned sections);
bool receiver_directory_favorites_export(const char *path, bool include_groups);
bool receiver_directory_favorites_import(const char *path, bool include_groups);
bool receiver_directory_set_state(const char *url, const char *state, const char *reason);
/* Directory availability differs from bridge support. SpyServer metadata can
 * be visible before its IQ connector is implemented. */
/* A published ext_api=0 explicitly forbids programmatic receiver access. */
bool receiver_directory_entry_web_only(const receiver_directory_entry_t *receiver);
bool receiver_directory_entry_listed_available(const receiver_directory_entry_t *receiver);
bool receiver_directory_entry_accessible(const receiver_directory_entry_t *receiver);
/* Explicit Connect can retry an upstream-offline or locally unreachable
 * receiver. It never overrides published API opt-out, a local restriction,
 * a flagged entry, or an unsupported driver. */
bool receiver_directory_entry_can_retry(const receiver_directory_entry_t *receiver);
char *receiver_directory_bridge_config(const receiver_directory_entry_t *receiver);
void receiver_directory_shutdown(void);
#endif
