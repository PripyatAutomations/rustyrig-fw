// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// SQLite integration coverage for the server persistence helpers.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sqlite3.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/auth.h>
#include <rrserver/database.h>
#include <rrserver/bridge.hints.h>
#include <rrserver/usage.h>

time_t now;
bool dying;
bool restarting;

/* SQLite-only harness: no live HTTP sessions. */
http_user_t http_users[HTTP_MAX_USERS];
int http_getuid(const char *user) {
   if (!user) {
      return -1;
   }
   for (int i = 0; i < HTTP_MAX_USERS; ++i) {
      if (http_users[i].name[0] && http_users[i].pass[0] && strcasecmp(http_users[i].name, user) == 0) {
         return i;
      }
   }
   return -1;
}
void http_reconcile_users(const http_user_t *previous) {
   (void)previous;
}
const char *ws_authoritative_room(void) {
   return "#test";
}
bool ws_client_in_room(const rrconn_t *client, const char *room) {
   return client && room && strcmp(client->rooms, room) == 0;
}

#define MAX_REPLAY_FRAMES 64
struct replay_frame {
   char cmd[32];
   char type[32];
   char target[64];
   char data[64];
};
static struct replay_frame replay_frames[MAX_REPLAY_FRAMES];
static int replay_frame_count;
static unsigned accounting_failures;
static void accounting_failed_test(const char *event, const char *data, rrconn_t *peer, void *user) {
   (void)event;
   (void)peer;
   (void)user;
   assert(data && *data);
   accounting_failures++;
}

bool ws_send_dict(rrconn_t *sender, rrconn_t *dest, dict *d, int data_type) {
   (void)sender;
   (void)data_type;
   assert(dest);
   assert(d);
   assert(replay_frame_count < MAX_REPLAY_FRAMES);
   struct replay_frame *frame = &replay_frames[replay_frame_count++];
   snprintf(frame->cmd, sizeof(frame->cmd), "%s", dict_get(d, "talk.cmd", ""));
   snprintf(frame->type, sizeof(frame->type), "%s", dict_get(d, "talk.msg_type", ""));
   snprintf(frame->target, sizeof(frame->target), "%s", dict_get(d, "talk.target", ""));
   snprintf(frame->data, sizeof(frame->data), "%s", dict_get(d, "talk.data", ""));

   return true;
}

static void reset_replay_frames(void) {
   memset(replay_frames, 0, sizeof(replay_frames));
   replay_frame_count = 0;
}

static void run_file(sqlite3 *db, const char *path) {
   FILE *fp = fopen(path, "rb");
   assert(fp);
   assert(fseek(fp, 0, SEEK_END) == 0);
   long size = ftell(fp);
   assert(size >= 0);
   rewind(fp);
   char *sql = calloc(1, (size_t)size + 1);
   assert(sql);
   assert(fread(sql, 1, (size_t)size, fp) == (size_t)size);
   fclose(fp);
   char *error = NULL;
   assert(sqlite3_exec(db, sql, NULL, NULL, &error) == SQLITE_OK);
   sqlite3_free(error);
   free(sql);
}

static int count_rows(sqlite3 *db, const char *sql) {
   sqlite3_stmt *stmt = NULL;
   assert(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK);
   assert(sqlite3_step(stmt) == SQLITE_ROW);
   int count = sqlite3_column_int(stmt, 0);
   sqlite3_finalize(stmt);

   return count;
}

int main(void) {
   sqlite3 *db = NULL;
   now = time(NULL);
   cfg = dict_new();
   default_cfg = dict_new();
   assert(cfg && default_cfg);
   dict_add(default_cfg, "chat.replay-lines", "20");
   dict_add(cfg, "chat.replay-lines", "20");
   assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
   masterdb = db;
   run_file(db, "sql/sqlite.master.sql");
   run_file(db, "sql/sqlite.master.preload.sql");

   // Public persistence helpers must reject incomplete calls without
   // dereferencing a null handle or inserting malformed state.
   assert(!db_room_ensure(NULL, "#invalid", false, 0, "TEST"));
   assert(!db_room_ensure(db, NULL, false, 0, "TEST"));
   assert(!db_room_ensure(db, "", false, 0, "TEST"));
   assert(!db_room_set_topic(db, "#missing", NULL));
   assert(db_room_get_topic(db, "#missing") == NULL);
   assert(!db_room_vfo_add(db, NULL, "rig0.vfo_a"));
   assert(!db_room_vfo_add(db, "#missing", NULL));
   assert(!db_room_vfo_remove(db, NULL, "rig0.vfo_a"));
   assert(db_get_users(NULL) == -1);
   assert(db_ptt_start(NULL, "admin", "A", 14074000, "USB", 3000, 25.0f, NULL, "id", "home-server") == -1);
   assert(!db_ptt_stop(db, -1, NULL, NULL));
   assert(db_quota_get(NULL, "admin") == -1);
   assert(!db_quota_spend(db, "admin", 0));
   assert(!db_quota_spend(db, NULL, 1));

   dict *saved_cfg = cfg;
   // Capability hints remain descriptions, survive persistence, and cannot
   // follow a changed endpoint. Config hints override cache until live refresh.
   cfg = dict_new();
   dict_add(cfg, "bridge:receiver.host", "sdr.example");
   dict_add(cfg, "bridge:receiver.rx-min-hz", "100000");
   dict_add(cfg, "bridge:receiver.rx-max-hz", "30000000");
   dict_add(cfg, "bridge:receiver.rx-modes", "USB AM CW");
   dict_add(cfg, "bridge:receiver.rx-audio", "true");
   rrp_bridge_ipc_message_t hints;
   assert(rrserver_bridge_hints_load("receiver", "kiwi", &hints) == 2);
   assert(hints.rx_min_hz == 100000 && hints.rx_max_hz == 30000000 && (hints.flags & RRP_BRIDGE_RX_AUDIO));
   assert(!hints.available && !hints.frequency_hz);
   assert(rrserver_bridge_hints_save("receiver", "kiwi", &hints));
   dict_free(cfg);
   cfg = dict_new();
   dict_add(cfg, "bridge:receiver.host", "sdr.example");
   assert(rrserver_bridge_hints_load("receiver", "kiwi", &hints) == 1);
   assert(!strcmp(hints.rx_modes, "USB AM CW"));
   dict_add(cfg, "bridge:receiver.rx-max-hz", "20000000");
   assert(rrserver_bridge_hints_load("receiver", "kiwi", &hints) == 2 && hints.rx_max_hz == 20000000);
   dict_add(cfg, "bridge:receiver.rx-max-hz", "-1");
   assert(rrserver_bridge_hints_load("receiver", "kiwi", &hints) == -1);
   dict_free(cfg);
   cfg = dict_new();
   dict_add(cfg, "bridge:receiver.host", "other.example");
   assert(rrserver_bridge_hints_load("receiver", "kiwi", &hints) == 0);
   dict_add(cfg, "bridge:receiver.host", "sdr.example");
   assert(rrserver_bridge_hints_load("receiver", "different-driver", &hints) == 0);
   assert(!db_bridge_hints_set(NULL, "key", "{}"));
   assert(!db_bridge_hints_set(db, "", "{}"));
   assert(!db_bridge_hints_get(NULL, "key"));
   assert(db_bridge_hints_set(db, "quoted'endpoint", "{\"schema\":\"1\"}"));
   char *cached_json = db_bridge_hints_get(db, "quoted'endpoint");
   assert(cached_json && !strcmp(cached_json, "{\"schema\":\"1\"}"));
   free(cached_json);
   dict_free(cfg);
   cfg = saved_cfg;

   char *rig0_uuid = db_rig_uuid_get_or_create(db, "node-a", "rig0");
   char *rig0_uuid_again = db_rig_uuid_get_or_create(db, "node-a", "rig0");
   char *rig1_uuid = db_rig_uuid_get_or_create(db, "node-a", "rig1");
   char *other_node_uuid = db_rig_uuid_get_or_create(db, "node-b", "rig0");
   assert(rig0_uuid && rig0_uuid_again && rig1_uuid && other_node_uuid);
   assert(g_uuid_string_is_valid(rig0_uuid));
   assert(g_uuid_string_is_valid(rig1_uuid));
   assert(g_uuid_string_is_valid(other_node_uuid));
   assert(strcmp(rig0_uuid, rig0_uuid_again) == 0);
   assert(strcmp(rig0_uuid, rig1_uuid) != 0);
   assert(strcmp(rig0_uuid, other_node_uuid) != 0);
   assert(!db_rig_uuid_get_or_create(db, "", "rig0"));
   assert(count_rows(db, "SELECT COUNT(*) FROM rig_identities;") == 3);

   char *vfo_a = db_vfo_uuid_get_or_create(db, rig0_uuid, "A");
   char *vfo_a_again = db_vfo_uuid_get_or_create(db, rig0_uuid, "A");
   char *vfo_b = db_vfo_uuid_get_or_create(db, rig0_uuid, "B");
   char *rig1_vfo_a = db_vfo_uuid_get_or_create(db, rig1_uuid, "A");
   assert(vfo_a && vfo_a_again && vfo_b && rig1_vfo_a);
   assert(g_uuid_string_is_valid(vfo_a));
   assert(strcmp(vfo_a, vfo_a_again) == 0);
   assert(strcmp(vfo_a, vfo_b) != 0);
   assert(strcmp(vfo_a, rig1_vfo_a) != 0);
   assert(!db_vfo_uuid_get_or_create(db, rig0_uuid, ""));
   assert(count_rows(db, "SELECT COUNT(*) FROM vfo_identities;") == 3);
   gchar *ephemeral_uuid = g_uuid_string_random();
   assert(ephemeral_uuid && g_uuid_string_is_valid(ephemeral_uuid));
   /* Ephemeral allocation deliberately never calls the persistence helper. */
   assert(count_rows(db, "SELECT COUNT(*) FROM vfo_identities;") == 3);
   g_free(ephemeral_uuid);
   free(vfo_a);
   free(vfo_a_again);
   free(vfo_b);
   free(rig1_vfo_a);

   /* Simulate a process restart by closing and reopening a file-backed DB. */
   char restart_path[] = "/tmp/rustyrig-vfo-identity-XXXXXX";
   int restart_fd = mkstemp(restart_path);
   assert(restart_fd >= 0);
   close(restart_fd);
   sqlite3 *restart_db = NULL;
   assert(sqlite3_open(restart_path, &restart_db) == SQLITE_OK);
   run_file(restart_db, "sql/sqlite.master.sql");
   char *restart_rig = db_rig_uuid_get_or_create(restart_db, "restart-node", "rig0");
   char *before_restart = db_vfo_uuid_get_or_create(restart_db, restart_rig, "A");
   assert(restart_rig && before_restart);
   assert(db_bridge_hints_set(restart_db, "persisted-endpoint", "{\"schema\":\"1\"}"));
   sqlite3_close(restart_db);
   restart_db = NULL;
   assert(sqlite3_open(restart_path, &restart_db) == SQLITE_OK);
   cached_json = db_bridge_hints_get(restart_db, "persisted-endpoint");
   assert(cached_json && !strcmp(cached_json, "{\"schema\":\"1\"}"));
   free(cached_json);
   char *after_restart = db_vfo_uuid_get_or_create(restart_db, restart_rig, "A");
   assert(after_restart && strcmp(before_restart, after_restart) == 0);
   assert(sqlite3_exec(restart_db, "PRAGMA query_only=ON", NULL, NULL, NULL) == SQLITE_OK);
   assert(!db_bridge_hints_set(restart_db, "persisted-endpoint", "{}"));
   assert(!db_rig_uuid_get_or_create(restart_db, "restart-node", "new-rig"));
   assert(!db_vfo_uuid_get_or_create(restart_db, restart_rig, "new-vfo"));
   char *read_only_uuid = db_vfo_uuid_get_or_create(restart_db, restart_rig, "A");
   assert(read_only_uuid && !strcmp(read_only_uuid, before_restart));
   free(read_only_uuid);
   sqlite3_close(restart_db);
   unlink(restart_path);
   free(restart_rig);
   free(before_restart);
   free(after_restart);

   free(rig0_uuid);
   free(rig0_uuid_again);
   free(rig1_uuid);
   free(other_node_uuid);

   assert(db_room_ensure(db, "#alpha", true, 3, "TEST"));
   assert(db_room_ensure(db, "#ALPHA", true, 3, "TEST"));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#alpha' COLLATE NOCASE;") == 1);
   assert(db_room_set_topic(db, "#alpha", "Test topic"));
   char *topic = db_room_get_topic(db, "#alpha");
   assert(topic && strcmp(topic, "Test topic") == 0);
   free(topic);
   assert(db_room_vfo_add(db, "#alpha", "rig0.vfo_a"));
   assert(db_room_vfo_add(db, "#alpha", "rig0.vfo_b"));
   assert(db_room_vfo_add(db, "#alpha", "rig0.vfo_a")); // idempotent
   char *vfos = db_room_vfo_list(db, "#alpha");
   assert(vfos && strcmp(vfos, "rig0.vfo_a rig0.vfo_b") == 0);
   free(vfos);
   char *rooms = db_room_list(db);
   assert(rooms && strstr(rooms, "#alpha"));
   free(rooms);
   assert(db_room_ensure(db, "#beta", true, 0, "TEST"));
   assert(db_room_vfo_add(db, "#beta", "rig1.vfo_a"));
   char *mapping = db_room_vfo_map_list(db);
   assert(mapping && strcmp(mapping, "#alpha: rig0.vfo_a, rig0.vfo_b\n#beta: rig1.vfo_a") == 0);
   free(mapping);
   assert(db_room_vfo_remove(db, "#alpha", "rig0.vfo_b"));
   assert(db_room_delete(db, "#alpha", "TEST", false, false));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#alpha' AND deleted=1;") == 1);
   assert(count_rows(db, "SELECT COUNT(*) FROM room_vfos WHERE room='#alpha';") == 1);

   assert(count_rows(db, "SELECT COUNT(*) FROM audit_log WHERE username='TEST' AND event_type='room.created' AND details='#alpha';") == 1);
   assert(count_rows(db, "SELECT COUNT(*) FROM audit_log WHERE username='TEST' AND event_type='room.removed' AND details='#alpha';") == 1);
   assert(!db_room_ensure(db, "#alpha", false, 0, "TEST"));
   assert(!db_room_delete(db, "#alpha", "TEST", false, false));
   rooms = db_room_list(db);
   assert(rooms && !strstr(rooms, "#alpha"));
   free(rooms);
   assert(
      sqlite3_exec(
         db,
         "CREATE TRIGGER fail_restore_audit BEFORE INSERT ON audit_log WHEN NEW.event_type='room.restored' BEGIN SELECT RAISE(ABORT,'audit unavailable'); END;",
         NULL, NULL, NULL) == SQLITE_OK);
   assert(!db_room_restore(db, "#alpha", "TEST"));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#alpha' AND deleted=1;") == 1);
   assert(sqlite3_exec(db, "DROP TRIGGER fail_restore_audit;", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_room_restore(db, "#ALPHA", "TEST"));
   topic = db_room_get_topic(db, "#alpha");
   assert(topic && !strcmp(topic, "Test topic"));
   free(topic);
   assert(count_rows(db, "SELECT COUNT(*) FROM audit_log WHERE event_type='room.restored' AND details='#ALPHA';") == 1);
   // Audit failure must roll back creation, removal and restoration.
   assert(sqlite3_exec(
             db,
             "CREATE TRIGGER fail_room_audit BEFORE INSERT ON audit_log WHEN NEW.event_type LIKE 'room.%' BEGIN SELECT RAISE(ABORT,'audit unavailable'); END;",
             NULL, NULL, NULL) == SQLITE_OK);
   assert(!db_room_ensure(db, "#audit-failed", false, 0, "TEST"));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#audit-failed';") == 0);
   assert(!db_room_delete(db, "#alpha", "TEST", true, true));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#alpha' AND deleted=0;") == 1);
   assert(count_rows(db, "SELECT COUNT(*) FROM room_vfos WHERE room='#alpha';") == 1);
   assert(sqlite3_exec(db, "DROP TRIGGER fail_room_audit;", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_add_chat_msg(db, now, "TEST", "#alpha", "privmsg", "retained history"));
   assert(db_room_delete(db, "#alpha", "TEST", true, false));
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#alpha';") == 0);
   assert(count_rows(db, "SELECT COUNT(*) FROM room_vfos WHERE room='#alpha';") == 0);
   assert(count_rows(db, "SELECT COUNT(*) FROM chat_log WHERE msg_dest='#alpha';") == 1);
   assert(db_room_ensure(db, "#alpha", false, 0, "TEST"));
   assert(!db_room_delete(db, "#alpha", "TEST", false, true));
   assert(db_room_delete(db, "#alpha", "TEST", false, false));
   assert(db_room_delete(db, "#alpha", "TEST", true, true));
   assert(count_rows(db, "SELECT COUNT(*) FROM chat_log WHERE msg_dest='#alpha';") == 0);
   assert(count_rows(db, "SELECT COUNT(*) FROM audit_log WHERE details='#alpha --force --history';") == 1);

   assert(db_add_user(db, 9, "test-user", true, "hash", "test@example.invalid", 2, "view"));
   assert(!db_add_user(db, 10, NULL, true, "hash", "x", 1, "view"));
   assert(db_get_users(db) == 3);
   assert(http_getuid("bob") < 0);
   assert(http_getuid("guest") == 2);
   assert(!http_users[2].enabled);
   assert(http_users[2].password_set > 0);
   assert(strcmp(http_users[9].name, "test-user") == 0);
   assert(http_users[9].max_sessions == 2);
   assert(http_users[9].password_set > 0);

   assert(db_user_next_uid(db) == 10);
   assert(db_user_create(db, 10, "new-user", true, "new-hash", "new@example.invalid", 1, "view,chat", true, now + 7 * 86400));
   assert(db_get_users(db) == 4);
   assert(http_users[10].password_change_required);
   assert(http_users[10].password_expires > now);
   assert(db_user_set_privileges(db, "new-user", "view,chat,radio"));
   assert(db_get_users(db) == 4);
   assert(strcmp(http_users[10].privs, "view,chat,radio") == 0);
   assert(db_user_set_enabled(db, "new-user", false));
   assert(db_user_update_password(db, "new-user", "updated-hash", false, 0));
   assert(db_get_users(db) == 4);
   assert(!http_users[10].enabled);
   assert(!http_users[10].password_change_required);
   assert(http_users[10].password_expires == 0);

   // Reloads must retain runtime session/mute state for connected users.
   http_users[1].sessions = 2;
   http_users[1].is_muted = 1;
   assert(db_get_users(db) == 4);
   assert(http_users[1].sessions == 2);
   assert(http_users[1].is_muted == 1);
   assert(db_quota_add(db, "new-user", 30));
   assert(!db_user_remove(db, "missing-user"));
   assert(db_user_remove(db, "new-user"));
   assert(db_get_users(db) == 3);
   assert(count_rows(db, "SELECT COUNT(*) FROM tx_credits WHERE name='new-user';") == 0);

   int session =
      db_ptt_start(db, "test-user", "tx-site.rig2.vfo-a", 14074000, "USB", 3000, 25.0f, "/tmp/20260923.rec-123.test-user.tx.ogg", "rec-123", "home-server");
   assert(session > 0);
   assert(count_rows(db, "SELECT COUNT(*) FROM ptt_log WHERE server='home-server' AND vfo='tx-site.rig2.vfo-a';") == 1);
   int duration = -1;
   assert(db_ptt_stop(db, session, &duration, "timeout"));
   assert(duration >= 0);
   assert(!db_ptt_stop(db, session, &duration, "duplicate"));
   struct rr_usage usage;
   struct rr_traffic transfer = {.tx_text_bytes = 123, .tx_text_frames = 2, .rx_binary_bytes = 1000000, .rx_binary_frames = 50};
   assert(db_usage_get(db, "test-user", &usage));
   assert(db_usage_bandwidth_set(db, "test-user", 2000000, false));
   assert(db_usage_record(db, "test-user", &transfer, 30));
   assert(db_usage_get(db, "TEST-USER", &usage));
   assert(usage.traffic.tx_text_bytes == 123 && usage.traffic.rx_binary_frames == 50);
   assert(usage.bandwidth_remaining == 999877 && usage.session_seconds == 30);
   assert(db_usage_bandwidth_set(db, "test-user", 1000000, true));
   assert(db_usage_get(db, "test-user", &usage) && usage.bandwidth_remaining == 1999877);
   assert(!db_usage_bandwidth_set(db, "test-user", UINT64_MAX, false));
   assert(db_usage_reset(db, "test-user", 5000000));
   assert(db_usage_get(db, "test-user", &usage) && !usage.traffic.rx_binary_bytes && !usage.session_seconds && usage.bandwidth_remaining == 5000000);
   assert(db_usage_add_tx(db, "test-user", 20));
   assert(db_usage_get(db, "test-user", &usage) && usage.tx_seconds == 20);
   assert(db_usage_reset_tx(db, "test-user"));
   assert(db_usage_get(db, "test-user", &usage) && usage.tx_seconds == 0);

   assert(
      count_rows(
         db,
         "SELECT COUNT(*) FROM ptt_log WHERE recording_id='rec-123' AND record_file LIKE '%rec-123%' AND stop_reason='timeout' AND end_time IS NOT NULL;") ==
      1);

   assert(db_add_chat_msg(db, 1234, "test-user", "#room", "pub", "hello"));
   assert(count_rows(db, "SELECT COUNT(*) FROM chat_log WHERE msg_data='hello';") == 1);

   for (int i = 0; i < 30; i++) {
      char line[32];
      snprintf(line, sizeof(line), "line-%02d", i);
      assert(db_add_chat_msg(db, 2000 + i, "test-user", "#room", "pub", line));
   }

   rrconn_t replay_client = {0};
   assert(!db_send_chat_replay(&replay_client, "#room"));
   snprintf(replay_client.rooms, sizeof(replay_client.rooms), "#room");
   reset_replay_frames();
   assert(db_send_chat_replay(&replay_client, "#room"));
   assert(replay_frame_count == 22); // start + configured 20 lines + complete
   assert(strcmp(replay_frames[0].cmd, "replay-start") == 0);
   assert(strcmp(replay_frames[1].data, "line-10") == 0);
   assert(strcmp(replay_frames[20].data, "line-29") == 0);
   assert(strcmp(replay_frames[20].type, "replay-pub") == 0);
   assert(strcmp(replay_frames[21].cmd, "replay-complete") == 0);

   dict_add(cfg, "chat.replay-lines", "3");
   reset_replay_frames();
   assert(db_send_chat_replay(&replay_client, "#room"));
   assert(replay_frame_count == 5);
   assert(strcmp(replay_frames[1].data, "line-27") == 0);
   assert(strcmp(replay_frames[3].data, "line-29") == 0);

   dict_add(cfg, "chat.replay-lines", "0");
   reset_replay_frames();
   assert(db_send_chat_replay(&replay_client, "#room"));
   assert(replay_frame_count == 0);

   assert(db_add_audit_event(db, "test-user", "test", "details"));
   assert(count_rows(db, "SELECT COUNT(*) FROM audit_log WHERE event_type='test';") == 1);

   assert(db_quota_get(db, "admin") == 14400);
   assert(db_quota_spend(db, "admin", 60));
   assert(db_quota_get(db, "admin") == 14340);
   assert(db_quota_add(db, "new-user", 10));
   assert(db_quota_set(db, "new-user", 25));
   assert(db_quota_get(db, "new-user") == 25);

   event_init();
   event_on("accounting.write.failed", accounting_failed_test, NULL);
   assert(sqlite3_exec(db, "PRAGMA query_only=ON", NULL, NULL, NULL) == SQLITE_OK);
   struct rr_traffic pending = {.rx_text_bytes = 1, .rx_text_frames = 1};
   assert(!db_quota_set(db, "admin", 100));
   assert(!db_usage_record(db, "admin", &pending, 1));
   assert(db_ptt_start(db, "admin", "A", 14074000, "USB", 2400, 1, NULL, "read-only", "home-server") < 0);
   assert(!db_add_audit_event(db, "admin", "readonly", "test"));
   assert(accounting_failures == 4);
   assert(sqlite3_exec(db, "PRAGMA query_only=OFF", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_quota_set(db, "admin", 100));
   assert(accounting_failures == 4);
   event_off("accounting.write.failed", accounting_failed_test, NULL);
   sqlite3_close(db);
   masterdb = NULL;
   // Migration preserves existing metadata and defaults old rooms to active.
   char migration_path[] = "/tmp/rr-room-migration-XXXXXX";
   int migration_fd = mkstemp(migration_path);
   assert(migration_fd >= 0);
   close(migration_fd);
   assert(sqlite3_open(migration_path, &db) == SQLITE_OK);
   run_file(db, "sql/sqlite.master.sql");
   assert(sqlite3_exec(
             db,
             "ALTER TABLE ptt_log DROP COLUMN server; INSERT INTO ptt_log(username,vfo,frequency,mode,bandwidth,power) "
             "VALUES('legacy','A',14000000,'USB',2400,1); ALTER TABLE rooms DROP COLUMN deleted; INSERT INTO rooms(name,topic) VALUES('#legacy','old topic');",
             NULL, NULL, NULL) == SQLITE_OK);
   sqlite3_close(db);
   db = db_open(migration_path);
   assert(db);
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#legacy' AND topic='old topic' AND deleted=0;") == 1);
   assert(count_rows(db, "SELECT COUNT(*) FROM ptt_log WHERE username='legacy' AND server IS NULL AND vfo='A';") == 1);
   assert(db_room_delete(db, "#legacy", "TEST", false, false));
   sqlite3_close(db);
   db = db_open(migration_path);
   assert(db);
   assert(count_rows(db, "SELECT COUNT(*) FROM rooms WHERE name='#legacy' AND topic='old topic' AND deleted=1;") == 1);
   sqlite3_close(db);
   unlink(migration_path);
   char fresh_path[] = "/tmp/rr-bootstrap-XXXXXX";
   int fresh_fd = mkstemp(fresh_path);
   assert(fresh_fd >= 0);
   close(fresh_fd);
   unlink(fresh_path);
   char *template = realpath("sql/sqlite.master.sql", NULL);
   char *preload = realpath("sql/sqlite.master.preload.sql", NULL);
   assert(template && preload);
   dict_add(cfg, "path.db.master.template", template);
   dict_add(cfg, "path.db.master.preload", preload);
   free(template);
   free(preload);
   char credential_path[128];
   snprintf(credential_path, sizeof(credential_path), "%s-temp-admin-passwd", fresh_path);
   dict_add(cfg, "path.admin.bootstrap-password", credential_path);
   db = db_open(fresh_path);
   assert(db);
   struct stat credential_stat;
   assert(stat(credential_path, &credential_stat) == 0);
   assert((credential_stat.st_mode & 0777) == 0600);
   FILE *credential = fopen(credential_path, "r");
   assert(credential);
   char password[64];
   assert(fgets(password, sizeof(password), credential));
   fclose(credential);
   password[strcspn(password, "\n")] = '\0';
   assert(strlen(password) == 24);
   assert(db_get_users(db) == 2);
   sqlite3_stmt *hash_query = NULL;
   assert(sqlite3_prepare_v2(db, "SELECT password FROM users WHERE name='admin'", -1, &hash_query, NULL) == SQLITE_OK);
   assert(sqlite3_step(hash_query) == SQLITE_ROW);
   const char *bootstrap_hash = (const char *)sqlite3_column_text(hash_query, 0);
   assert(bootstrap_hash && auth_password_is_argon2id(bootstrap_hash));
   assert(auth_password_verify_argon2id(bootstrap_hash, password));
   assert(!auth_password_verify_argon2id(bootstrap_hash, "wrong-password"));
   sqlite3_finalize(hash_query);
   bool upgraded = false;
   assert(db_user_password_authenticate(db, "admin", password, &upgraded));
   assert(!upgraded);
   assert(!db_user_password_authenticate(db, "admin", "invalid", &upgraded));
   assert(!upgraded);
   /* Existing legacy SHA-1 records are transparently migrated on a successful TLS login, and never fall back to SHA-1 after migration. */
   assert(sqlite3_exec(db,
                       "UPDATE users SET password='a9993e364706816aba3e25717850c26c9cd0d89d' "
                       "WHERE name='admin'",
                       NULL, NULL, NULL) == SQLITE_OK);
   assert(!db_user_password_authenticate(db, "admin", "wrong", &upgraded));
   assert(!upgraded);
   assert(db_user_password_authenticate(db, "admin", "abc", &upgraded));
   assert(upgraded);
   assert(http_users[1].password_change_required);
   assert(!db_user_password_authenticate(db, "admin", "wrong", &upgraded));
   hash_query = NULL;
   assert(sqlite3_prepare_v2(db, "SELECT password FROM users WHERE name='admin'", -1, &hash_query, NULL) == SQLITE_OK);
   assert(sqlite3_step(hash_query) == SQLITE_ROW);
   assert(auth_password_verify_argon2id((const char *)sqlite3_column_text(hash_query, 0), "abc"));
   sqlite3_finalize(hash_query);

   assert(http_users[1].enabled && http_users[1].password_change_required);
   assert(db_refresh_users(db));
   sqlite3 *external = NULL;
   assert(sqlite3_open(fresh_path, &external) == SQLITE_OK);
   assert(sqlite3_exec(external, "UPDATE users SET password='external',permissions='gps' WHERE name='admin'", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_refresh_users(db));
   assert(!strcmp(http_users[1].pass, "external"));
   assert(!strcmp(http_users[1].privs, "gps"));
   assert(sqlite3_exec(external, "UPDATE users SET enabled=0 WHERE name='admin'", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_refresh_users(db) && !http_users[1].enabled);
   assert(sqlite3_exec(external, "ALTER TABLE users RENAME TO unavailable_users", NULL, NULL, NULL) == SQLITE_OK);
   assert(!db_refresh_users(db));
   assert(!strcmp(http_users[1].pass, "external") && !http_users[1].enabled);
   assert(sqlite3_exec(external, "ALTER TABLE unavailable_users RENAME TO users", NULL, NULL, NULL) == SQLITE_OK);
   assert(db_refresh_users(db));
   sqlite3_close(external);
   assert(db_user_update_password(db, "admin", "replacement", false, 0));
   sqlite3_close(db);
   db = db_open(fresh_path);
   assert(db && db_get_users(db) == 2);
   assert(!strcmp(http_users[1].pass, "replacement"));
   sqlite3_close(db);
   unlink(fresh_path);
   unlink(credential_path);
   dict_free(cfg);
   cfg = NULL;
   dict_free(default_cfg);
   default_cfg = NULL;
   puts("PASS: database schema, persisted receiver hints, rig/VFO UUID identities, rooms, users, PTT recordings, bounded chat replay, audit, and quota");

   return 0;
}
