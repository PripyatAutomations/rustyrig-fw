//
// rrserver/database.c: sqlite3 database stuff
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if !defined(__rrserver_database_h)
#define __rrserver_database_h
/* USE_SQLITE is selected by the application's generated build profile, not by the installed librustyaxe SDK headers. */
#include "build_config.h"
#include <stdbool.h>
#include <librustyaxe/struct.h> /* rrconn_t */
#include <stddef.h>
#include <time.h>
#if defined(USE_SQLITE)
#include <sqlite3.h>
#include <librustyaxe/dict.h>

bool db_cluster_health_record(sqlite3 *db, const char *reporter, const char *subject, const char *category, unsigned severity, double value, const char *cause,
                              const char *reason);
void db_cluster_health_cause_counts(sqlite3 *db, const char *reporter, const char *subject, char *out, size_t capacity);
/* Recent observations, newest first. Truncated into caller-owned buffer. */
void db_cluster_health_recent(sqlite3 *db, const char *reporter, const char *subject, char *out, size_t capacity);
/* Caller owns the returned JSON. Endpoint identities contain no credentials. */
extern char *db_bridge_hints_get(sqlite3 *db, const char *identity);
extern bool db_bridge_hints_set(sqlite3 *db, const char *identity, const char *json);
typedef enum { RR_RESOURCE_DENY = 0, RR_RESOURCE_ALLOW = 1, RR_RESOURCE_UNSET = 2 } rr_resource_access_t;
extern rr_resource_access_t db_resource_access(sqlite3 *db, const char *subject_user, const char *subject_host, const char *resource_kind,
                                               const char *resource_uuid, const char *privilege, time_t now);
extern rr_resource_access_t db_resource_access_named(sqlite3 *db, const char *subject_user, const char *subject_host, const char *resource_kind,
                                                     const char *resource_uuid, const char *privilege, time_t now, const char *symbolic_name);
/* Native client public-key management. The public key is base64-encoded raw Ed25519 (32 bytes). Enrollment requires authenticated administrator authorization
 * at the caller; database helpers never grant privileges. */
bool db_user_key_add(sqlite3 *db, const char *username, const char *key_id, const char *public_key_b64, const char *label);
bool db_user_key_revoke(sqlite3 *db, const char *username, const char *key_id);
/* Verifies a challenge response for an enrolled, enabled native client key. Caller must enforce nonce freshness, single-use and TLS channel policy. */
bool db_user_key_verify(sqlite3 *db, const char *username, const char *key_id, const void *challenge, size_t challenge_len, const unsigned char signature[64]);
bool db_user_key_lookup(sqlite3 *db, const char *username, const char *key_id, unsigned char public_key[32]);
extern sqlite3 *db_open(const char *path);
extern bool db_add_user(sqlite3 *db, int uid, const char *name, bool enabled, const char *password, const char *email, int maxsessions,
                        const char *permissions);
extern bool db_user_create(sqlite3 *db, int uid, const char *name, bool enabled, const char *password, const char *email, int maxsessions,
                           const char *permissions, bool password_change_required, time_t password_expires);
/* Update only allowlisted account fields supplied by the validated editor request. */
extern bool db_user_edit(sqlite3 *db, const char *name, dict *fields);
extern bool db_user_set_enabled(sqlite3 *db, const char *name, bool enabled);
extern bool db_user_set_privileges(sqlite3 *db, const char *name, const char *privileges);
extern bool db_user_remove(sqlite3 *db, const char *name);
extern bool db_user_password_authenticate(sqlite3 *db, const char *username, const char *password, bool *upgraded);
extern bool db_user_update_password(sqlite3 *db, const char *name, const char *password_hash, bool password_change_required, time_t password_expires);
extern int db_user_next_uid(sqlite3 *db);
extern int db_get_users(sqlite3 *db);
/* Refresh accounts when another SQLite writer commits changes. */
extern bool db_refresh_users(sqlite3 *db);
extern bool db_add_audit_event(sqlite3 *db, const char *username, const char *event_type, const char *details);
extern bool db_add_audit_event_session(sqlite3 *db, const char *username, const char *event_type, const char *details, const char *session_id);
extern int db_ptt_start(sqlite3 *db, const char *username, const char *vfo, double frequency, const char *mode, int bandwidth, float power,
                        const char *record_file, const char *recording_id, const char *server);
extern int db_ptt_start_supervised(sqlite3 *db, const char *username, const char *vfo, double frequency, const char *mode, int bandwidth, float power,
                                   const char *record_file, const char *recording_id, const char *server, const char *ticket, const char *elmers);
extern bool db_ptt_stop(sqlite3 *db, int session_id, int *duration_secs, const char *stop_reason);
extern int db_quota_get(sqlite3 *db, const char *username);
extern bool db_quota_spend(sqlite3 *db, const char *username, int secs);
extern bool db_quota_add(sqlite3 *db, const char *username, int credits);
extern bool db_quota_set(sqlite3 *db, const char *username, int credits);
extern bool db_quota_list(sqlite3 *db, int (*cb)(const char *name, int credits, void *user), void *user);
extern bool db_send_notice(rrconn_t *cptr, const char *msg_type, const char *text);
extern bool db_add_chat_msg(sqlite3 *db, time_t msg_ts, const char *msg_src, const char *msg_dest, const char *msg_type, const char *msg_data);
extern bool db_send_chat_replay(rrconn_t *cptr, const char *channel);
extern bool db_room_ensure(sqlite3 *db, const char *name, bool has_vfos, uint32_t vfo_mask, const char *username);
extern char *db_room_uuid(sqlite3 *db, const char *name);
/* Resolve a room identity (including runtime SDR rooms) to a room name. Caller frees result. */
extern char *db_room_name_for_uuid(sqlite3 *db, const char *uuid);
extern bool db_room_uuids_regenerate(sqlite3 *db);
extern bool db_reset_admin_password(sqlite3 *db, const char *password);
extern bool db_room_mark_autogenerated(sqlite3 *db, const char *name);
extern bool db_room_prune_autogenerated(sqlite3 *db);
extern bool db_room_detach_vfo_and_prune(sqlite3 *db, const char *binding);
extern bool db_room_set_topic(sqlite3 *db, const char *name, const char *topic);
extern char *db_room_get_topic(sqlite3 *db, const char *name);
extern bool db_room_status(sqlite3 *db, const char *name, bool *exists, bool *deleted);
extern bool db_room_restore(sqlite3 *db, const char *name, const char *username);
extern bool db_room_delete(sqlite3 *db, const char *name, const char *username, bool force, bool history);
extern char *db_room_list(sqlite3 *db);
extern bool db_room_vfos_clear(sqlite3 *db, const char *room);
extern bool db_room_vfo_add(sqlite3 *db, const char *room, const char *binding);
extern bool db_room_vfo_remove(sqlite3 *db, const char *room, const char *binding);
extern char *db_room_vfo_list(sqlite3 *db, const char *room);
extern char *db_room_vfo_controller(sqlite3 *db, const char *binding);
extern char *db_room_vfo_map_list(sqlite3 *db);
/* Caller owns the returned UUID. Identity is stable for namespace + alias. */
extern char *db_rig_uuid_get_or_create(sqlite3 *db, const char *identity_namespace, const char *alias);
/* Caller owns the UUID. Persistent identity is rig UUID + config/native ID. */
extern char *db_vfo_uuid_get_or_create(sqlite3 *db, const char *rig_uuid, const char *config_id);
extern int db_rig_power_get(sqlite3 *db, const char *rig_uuid, int band, int mode);
extern bool db_rig_power_set(sqlite3 *db, const char *rig_uuid, int band, int mode, int watts);
extern sqlite3 *masterdb; // database.c
extern const char *replay_msg_type(const char *msg_type);
extern bool db_send_notice(rrconn_t *cptr, const char *msg_type, const char *text);

#endif // defined(USE_SQLITE)

#endif // !defined(__rrserver_database_h)
