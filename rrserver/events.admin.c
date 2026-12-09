//
// rrserver/events.admin.c: admin event listeners from
// librrprotocol
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <math.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <stdio.h>
#include <glib.h>
#include <errno.h>
#include <limits.h>

#include <librustyaxe/core.h>
#include <librustyaxe/audio.host.h>
#include "hardware.watch.h"
#include <librustyaxe/transport.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/server.events.h>
#include <librrprotocol/ws.mediachan.h>
#include <librrprotocol/auth.h>
#include <librrprotocol/objects.h>
#include <librrprotocol/ws.mediachan.h>
#include <rrserver/database.h>
#include <rrserver/serial.h>
#include <rrserver/backend.h>
#include <rrserver/rig.properties.h>
#include <rrserver/rig.rooms.h>
#include <rrserver/rig.vfo.h>
#include <rrserver/rig.registry.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/sdr.local.h>
#include <rrserver/hardware.watch.h>
#include <rrserver/globalstate.h>
#include <rrserver/gpio.blocks.h>
#include <rrserver/gpio.h>
#include <rrgpio/host.h>
#include <rrserver/ptt.h>
#include <rrserver/supervision.h>
#include <rrserver/acl.h>
#include <rrserver/bridge.access.h>
#include <rrserver/bridge.manager.h>
#include <rrserver/media.direct.h>
#include <rrserver/media.h>
#include "audio.routing.h"
#include <rrscript/audio.h>
#include <rrserver/relay.h>
#include <rrserver/link.h>
#include <rrserver/relay.internal.h>
#include <rrserver/platform.controls.h>
#include <rrserver/objects.h>
#include <rrserver/usage.h>
#include <rrclient/control.graph.h>
#include <libfwdspmgr/fwdsp-mgr.h>
#include <libfwdspmgr/fwdsp-ctl.h>

extern struct GlobalState rig;
extern bool dying, restarting;

#include <rrserver/events.internal.h>
#ifdef RR_HAVE_RUSTYSCRIPT
#include <rrscript/host.h>
extern rrscript_host_t *rrserver_script_host;
#endif

/* Enumerate local PulseAudio/PipeWire-Pulse endpoints by stable name.
 * This is a read-only, authenticated admin operation; selection of a
 * hardware device cannot grant a TX path or rewrite a live pipeline. */
#ifdef USE_SQLITE
/* Shared admin reply serializer is defined below in this module. */
bool rrserver_admin_send(rrconn_t *client, const char *table, const char *action, dict *row);
/* Both normal and headless builds use the identical optional backends.
 * No Pulse/ALSA headers or account-specific discovery path in rrserver. */
typedef struct {
   rrconn_t *client;
   unsigned count;
   const char *table;
} rr_admin_audio_scan_t;
static void admin_host_audio_row(const rr_audio_host_device_t *device, void *userdata) {
   rr_admin_audio_scan_t *scan = userdata;
   if (!device || !scan || scan->count >= 512) {
      return;
   }
   dict *row = dict_new();
   if (!row) {
      return;
   }
   dict_add(row, "backend", device->backend);
   dict_add(row, "direction", device->direction);
   dict_add(row, "name", device->name);
   dict_add(row, "description", device->description);
   dict_add(row, "state", device->state);
   /* Stable backend-qualified identity also published into the catalog. */
   char uri[288];
   g_snprintf(uri, sizeof(uri), "%s://%s", device->backend, device->name);
   dict_add(row, "uri", uri);
   if (device->card[0]) {
      dict_add(row, "card", device->card);
      dict_add(row, "card_index", device->card);
   }
   if (!strcmp(device->direction, "card")) {
      /* Treat the stable Pulse card name as the inventory key; numeric
       * Pulse card indexes change across hotplug and PipeWire restarts. */
      dict_add(row, "card_index", device->name);
      dict_add(row, "kind", "card");
      bool selected = false;
      char saved_profile[256] = {0};
      rrserver_audio_card_get(device->name, &selected, saved_profile, sizeof(saved_profile));
      dict_add(row, "selected", selected ? "true" : "false");
      dict_add(row, "saved_profile", saved_profile);
      dict_add(row, "active_profile", device->state);
   }
   if (rrserver_admin_send(scan->client, scan->table ? scan->table : "audio-devices", scan->table ? "device" : "row", row)) {
      scan->count++;
   }
   dict_free(row);
}
static void admin_host_audio_profile(const rr_audio_host_profile_t *profile, void *userdata) {
   rr_admin_audio_scan_t *scan = userdata;
   if (!profile || !scan || scan->count >= 512) {
      return;
   }
   dict *row = dict_new();
   if (!row) {
      return;
   }
   dict_add(row, "kind", "profile");
   dict_add(row, "card", profile->card);
   dict_add(row, "card_index", profile->card);
   dict_add(row, "name", profile->name);
   dict_add(row, "description", profile->description);
   dict_add_bool(row, "active", profile->active);
   if (rrserver_admin_send(scan->client, scan->table ? scan->table : "audio-devices", scan->table ? "device" : "row", row)) {
      scan->count++;
   }
   dict_free(row);
}
static void admin_audio_devices_list(rrconn_t *client, bool rescan) {
   /* This is a user-initiated SrvRouting inventory request. Retry loading
    * optional backends if they were missing at server startup, rather than
    * making a desktop user restart rrserver after installing a module. */
   const bool had_pulse = rr_audio_host_available("pulse");
   const bool had_alsa = rr_audio_host_available("alsa");
   if (!had_pulse || !had_alsa)
      (void)rrserver_hardware_audio_load_backends();
   const bool pulse = rr_audio_host_available("pulse");
   const bool alsa = rr_audio_host_available("alsa");
   const bool newly_loaded = (pulse && !had_pulse) || (alsa && !had_alsa);
   const uint64_t revision = rr_audio_host_inventory_revision();
   /* Device discovery is asynchronous and cached in librustyaxe. Never
    * block the main loop (or interfere with an active TX) to enumerate. */
   bool requested = true;
   if ((rescan || !revision || newly_loaded) && !whos_talking() && (pulse || alsa)) {
      requested = rrserver_hardware_audio_refresh();
   }
   const bool refreshing = (rescan || !revision || newly_loaded) && requested && !whos_talking() && (pulse || alsa);
   rrserver_admin_send(client, "audio-devices", "begin", NULL);
   rr_admin_audio_scan_t scan = {.client = client};
   rr_audio_host_inventory_foreach(admin_host_audio_row, &scan);
   rr_audio_host_inventory_profiles(admin_host_audio_profile, &scan);
   dict *end = dict_new();
   if (end) {
      dict_add_uint(end, "count", scan.count);
      /* Cached rows remain visible during a rescan, but are not fresh yet. */
       dict_add_bool(end, "complete", revision > 0 && !refreshing);
      dict_add_uint(end, "revision", (unsigned)revision);
       dict_add(end, "source", "rrserver/global-audio-catalog");
      dict_add_bool(end, "pulse_loaded", pulse);
      dict_add_bool(end, "alsa_loaded", alsa);
      /* The .so may exist yet fail dlopen/init, or load into the process
       * without registering an audio provider. Keep these separate. */
      dict_add_bool(end, "pulse_module_loaded", rr_find_loaded_module("librustyaxe-pulse") != NULL);
      dict_add_bool(end, "alsa_module_loaded", rr_find_loaded_module("librustyaxe-alsa") != NULL);
      /* Device count excludes card profile rows, which are metadata. */
      dict_add_bool(end, "refreshing", refreshing);
      if (!pulse && !alsa) {
         const char *dir = cfg_get("path.audio-modules");
         if (!dir || !*dir)
            dir = "/usr/lib/rustyrig/modules/audio";
         char *pulse_path = g_build_filename(dir, "librustyaxe-pulse.so", NULL);
         char *alsa_path = g_build_filename(dir, "librustyaxe-alsa.so", NULL);
         const bool pulse_module = rr_find_loaded_module("librustyaxe-pulse") != NULL;
         const bool alsa_module = rr_find_loaded_module("librustyaxe-alsa") != NULL;
         char *detail = g_strdup_printf("No rrserver host audio provider registered. "
                                        "Pulse: %s (%s; %s). ALSA: %s (%s; %s). "
                                        "Files present but unloaded imply dlopen/init failure or explicit noload; "
                                        "a loaded module without a provider implies registration/ABI failure. "
                                        "See rrserver module/audio.host warnings, not rrclient's local inventory.",
                                        pulse_path ? pulse_path : "(unresolved)",
                                        pulse_path && access(pulse_path, R_OK) == 0 ? "file found" : "file missing",
                                        pulse_module ? "loaded" : "not loaded",
                                        alsa_path ? alsa_path : "(unresolved)",
                                        alsa_path && access(alsa_path, R_OK) == 0 ? "file found" : "file missing",
                                        alsa_module ? "loaded" : "not loaded");
         dict_add(end, "message", detail ? detail : "Server audio backend modules not available");
         g_free(detail);
         g_free(pulse_path);
         g_free(alsa_path);
      } else if (refreshing || !revision) {
         dict_add(end, "message",
                  whos_talking() ? "Audio inventory not ready; release PTT and Refresh devices"
                  : refreshing   ? "Discovering server audio devices; the list will update automatically"
                                 : "Unable to start server audio discovery");
      } else if (!scan.count) {
         dict_add(end, "message", "No server devices found. Check rrserver service account audio permissions and Pulse/PipeWire availability, then Refresh");
      } else if (rescan) {
         dict_add(end, "message",
                  whos_talking() ? "Cached server devices shown; refresh deferred during transmission"
                                 : "Server inventory refresh running; device choices will update");
      }
      rrserver_admin_send(client, "audio-devices", "end", end);
      dict_free(end);
   }
}

#endif

/* PARITY: rrclient/gtk/gtk.admin.c and www/js/webui.admin.js admin results. SQLite and access control stay in the server; no credential fields leave it. */
/* A relayed operator has no local UID. All remote administrative authority is granted by this server to its authenticated user@site identity. */
static bool admin_actor_has_priv(rrconn_t *client, const char *privilege) {
   if (!client || !client->user || !privilege) {
      return false;
   }

   if (!rr_relay_remote_for(client)) {
      return has_priv(client->user->uid, privilege);
   }
#ifdef USE_SQLITE
   const char *host = rrserver_relay_client_server(client);
   const char *local = cfg_get("station.name");

   if (!host || !*host || !local || !strcmp(host, local)) {
      return false;
   }

   if (db_resource_access_named(masterdb, client->user->name, host, "site", "*", "remote-admin", time(NULL), NULL) != RR_RESOURCE_ALLOW) {
      return false;
   }
   /* Existing permission expressions are alternatives separated by '|'. */
   char *copy = g_strdup(privilege);

   if (!copy) {
      return false;
   }
   bool granted = false;
   char *save = NULL;

   for (char *token = strtok_r(copy, "|", &save); token; token = strtok_r(NULL, "|", &save)) {
      if (db_resource_access_named(masterdb, client->user->name, host, "site", "*", token, time(NULL), NULL) == RR_RESOURCE_ALLOW) {
         granted = true;
         break;
      }
   }

   g_free(copy);

   return granted;
#else

   return false;
#endif
}

/* RX slice admission is independent of remote-admin. A linked user's
 * privileges are resolved by the owning server using user@origin-site. */
static bool admin_actor_has_sdr_priv(rrconn_t *client, const char *privilege) {
   if (!client || !client->user || !privilege) {
      return false;
   }
   if (!rr_relay_remote_for(client)) {
      return has_priv(client->user->uid, privilege);
   }
#ifdef USE_SQLITE
   const char *host = rrserver_relay_client_server(client);
   const char *local = cfg_get("station.name");
   if (!host || !*host || !local || !strcmp(host, local)) {
      return false;
   }
   char *copy = g_strdup(privilege), *save = NULL;
   bool granted = false;
   if (!copy) {
      return false;
   }
   for (char *token = strtok_r(copy, "|", &save); token; token = strtok_r(NULL, "|", &save)) {
      if (db_resource_access_named(masterdb, client->user->name, host, "site", "*", token, time(NULL), NULL) == RR_RESOURCE_ALLOW) {
         granted = true;
         break;
      }
   }
   g_free(copy);
   return granted;
#else
   return false;
#endif
}

#ifdef USE_SQLITE
/* Send one structured administration result without credential fields. */
bool rrserver_admin_send(rrconn_t *client, const char *table, const char *action, dict *row) {
   dict *reply = dict_new();

   if (!reply) {
      return false;
   }
   char *payload = row ? dict2json(row) : NULL;
   dict_add(reply, "msg.type", "admin");
   dict_add(reply, "admin.cmd", "result");
   dict_add(reply, "admin.target", table);
   dict_add(reply, "admin.action", action);
   /* talk.server is a client-to-server admin routing selector, not a
    * permitted field on server-to-client admin results. Remote reply origin
    * is authenticated by the signed relay envelope and supplied by the
    * receiving relay; direct results are scoped to their connection. */
   dict_add(reply, "admin.data", payload ? payload : "{}");
   bool sent = ws_send_dict(NULL, client, reply, WEBSOCKET_OP_TEXT);
   free(payload);
   dict_free(reply);

   return sent;
}

/* USB SDR inventory/configuration lives on its own protocol family.
 * Keep the existing GTK result tables as presentation identifiers only. */
static bool rrserver_sdr_send(rrconn_t *client, const char *target, const char *action, dict *row) {
   dict *reply = dict_new();
   if (!reply) {
      return false;
   }
   char *payload = row ? dict2json(row) : NULL;
   dict_add(reply, "msg.type", "sdr");
   dict_add(reply, "sdr.cmd", "result");
   dict_add(reply, "sdr.target", target);
   dict_add(reply, "sdr.action", action);
   dict_add(reply, "sdr.data", payload ? payload : "{}");
   bool sent = ws_send_dict(NULL, client, reply, WEBSOCKET_OP_TEXT);
   free(payload);
   dict_free(reply);
   return sent;
}

/* Deliver inventory failures to the UI rather than only the chat
 * error stream. Labels are length-bounded; known serials can be entered
 * manually even when remote discovery fails. */
static void rrserver_sdr_discovery_error(rrconn_t *client, const char *reason) {
   dict *row = dict_new();
   if (!row) {
      return;
   }
   char message[240];
   g_snprintf(message, sizeof(message), "RTL-SDR discovery: %s", reason && *reason ? reason : "unknown error");
   dict_add(row, "message", message);
   rrserver_sdr_send(client, "server-sdr-devices", "error", row);
   dict_free(row);
}
/* Route editor failures back to its table, rather than only the chat error stream. */
typedef struct { rrconn_t *client; const char *action; } admin_gpio_rows_t;
static void admin_gpio_block_row_as(const rr_gpio_block_info_t *info,
                                   rrconn_t *client,const char *action) {
   dict *row=dict_new();
   dict_add(row,"id",info->id);
   dict_add(row,"chip",info->chip);
   dict_add(row,"owner",info->owner?info->owner:"");
   dict_add(row,"source",info->source?info->source:"");
   dict_add(row,"device_class",info->device_class?info->device_class:"gpio");
   dict_add_int(row,"offset",info->offset);
   dict_add_double(row,"x",info->x);
   dict_add_double(row,"y",info->y);
   dict_add_bool(row,"output",info->output);
   dict_add_bool(row,"active_low",info->active_low);
   dict_add_bool(row,"safe",info->safe);
   dict_add_bool(row,"online",info->online);
   dict_add_bool(row,"observed",info->observed);
   dict_add_bool(row,"fault",info->fault);
   dict_add_int(row,"value",info->value);
   rrserver_admin_send(client,"server-gpio",action,row);
   dict_free(row);
}
static void admin_gpio_block_row(const rr_gpio_block_info_t *info,void *user) {
   admin_gpio_block_row_as(info,user,"block");
}
static void admin_gpio_state_row(const rr_gpio_block_info_t *info,void *user) {
   admin_gpio_block_row_as(info,user,"state");
}
static void admin_gpio_link_row(const char *source,unsigned source_pin,
                                const char *target,void *user) {
   rrconn_t *client=user;
   dict *row=dict_new();
   dict_add(row,"source",source);
   dict_add_int(row,"source_pin",source_pin);
   dict_add(row,"target",target);
   rrserver_admin_send(client,"server-gpio","link",row);
   dict_free(row);
}
static void admin_user_error(rrconn_t *client, const char *message) {
   dict *row = dict_new();

   if (row) {
      dict_add(row, "message", message);
      rrserver_admin_send(client, "users", "error", row);
      dict_free(row);
   }
   ws_send_error(client, "%s", message);
}

/* Built-in host-wide rig preset: one checked assignment, not a system role. */
static bool admin_full_rig_access(const char *username, const char *host, bool enabled) {
   if (!username || !*username || !host) {
      return false;
   }

   if (sqlite3_exec(masterdb, "SAVEPOINT full_rig_access", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   const char *queries[] = {"INSERT OR IGNORE INTO privilege_sets(name,description,created_by) "
                            "VALUES('full-rig','Full access to all rigs on this server','system')",
                            "INSERT INTO privilege_set_entries(set_id,privilege,effect) "
                            "SELECT id,'rig.full','allow' FROM privilege_sets WHERE name='full-rig' "
                            "ON CONFLICT(set_id,privilege) DO UPDATE SET effect='allow'",
                            enabled ? "INSERT OR IGNORE INTO privilege_set_assignments "
                                      "(set_id,subject_user,subject_host,resource_kind,resource_uuid,assigned_by,remote_allowed) "
                                      "SELECT id,?1,?2,'rig','*','system' FROM privilege_sets WHERE name='full-rig'"
                                    : "DELETE FROM privilege_set_assignments WHERE subject_user=?1 COLLATE NOCASE "
                                      "AND subject_host=?2 AND resource_kind='rig' AND resource_uuid='*' "
                                      "AND set_id=(SELECT id FROM privilege_sets WHERE name='full-rig')"};
   bool ok = true;

   for (unsigned i = 0; i < G_N_ELEMENTS(queries); ++i) {
      sqlite3_stmt *stmt = NULL;
      int rc = sqlite3_prepare_v2(masterdb, queries[i], -1, &stmt, NULL);

      if (rc == SQLITE_OK && i == 2) {
         rc = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_TRANSIENT);

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(stmt, 2, host, -1, SQLITE_TRANSIENT);
         }
      }

      if (rc == SQLITE_OK) {
         rc = sqlite3_step(stmt);
      }

      if (rc != SQLITE_DONE) {
         ok = false;
      }
      sqlite3_finalize(stmt);

      if (!ok) {
         break;
      }
   }

   if (ok) {
      ok = sqlite3_exec(masterdb, "RELEASE SAVEPOINT full_rig_access", NULL, NULL, NULL) == SQLITE_OK;
   }

   if (!ok) {
      sqlite3_exec(masterdb, "ROLLBACK TO SAVEPOINT full_rig_access; RELEASE SAVEPOINT full_rig_access", NULL, NULL, NULL);
   }

   return ok;
}

/* Symbolic host-wide room access, independent of rebuilt room UUIDs. */
static bool admin_all_rooms_access(const char *username, const char *host, bool enabled) {
   if (!username || !*username || !host) {
      return false;
   }
   static const char *ensure_set = "INSERT OR IGNORE INTO privilege_sets(name,description,created_by) "
                                   "VALUES('all-rooms','Join all rooms on this server','system')";
   static const char *ensure_entry = "INSERT INTO privilege_set_entries(set_id,privilege,effect) "
                                     "SELECT id,'room.join','allow' FROM privilege_sets WHERE name='all-rooms' "
                                     "ON CONFLICT(set_id,privilege) DO UPDATE SET effect='allow'";
   static const char *assign = "INSERT OR IGNORE INTO privilege_set_assignments "
                               "(set_id,subject_user,subject_host,resource_kind,resource_uuid,assigned_by) "
                               "SELECT id,?1,?2,'room','*','system' FROM privilege_sets WHERE name='all-rooms'";
   static const char *revoke = "DELETE FROM privilege_set_assignments WHERE subject_user=?1 COLLATE NOCASE "
                               "AND subject_host=?2 AND resource_kind='room' AND resource_uuid='*' "
                               "AND set_id=(SELECT id FROM privilege_sets WHERE name='all-rooms')";

   if (sqlite3_exec(masterdb, "SAVEPOINT all_rooms_access", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   bool ok = sqlite3_exec(masterdb, ensure_set, NULL, NULL, NULL) == SQLITE_OK && sqlite3_exec(masterdb, ensure_entry, NULL, NULL, NULL) == SQLITE_OK;
   sqlite3_stmt *stmt = NULL;
   int rc = ok ? sqlite3_prepare_v2(masterdb, enabled ? assign : revoke, -1, &stmt, NULL) : SQLITE_ERROR;

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(stmt, 2, host, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_step(stmt);
   }
   sqlite3_finalize(stmt);
   ok = rc == SQLITE_DONE;

   if (ok) {
      ok = sqlite3_exec(masterdb, "RELEASE SAVEPOINT all_rooms_access", NULL, NULL, NULL) == SQLITE_OK;
   }

   if (!ok) {
      sqlite3_exec(masterdb, "ROLLBACK TO SAVEPOINT all_rooms_access; RELEASE SAVEPOINT all_rooms_access", NULL, NULL, NULL);
   }

   return ok;
}

/* Partial account edits are atomic. Account identity and credential hashes are never editable here. */
static bool admin_user_edit(rrconn_t *client, dict *request) {
   const char *name = dict_get(request, "admin.target", "");
   int uid = http_getuid(name);
   dict *fields = json2dict(dict_get(request, "admin.data", "{}"));

   if (!fields || uid < 0) {
      admin_user_error(client, "Account unavailable or invalid editor request");
      dict_free(fields);

      return false;
   }

   if (!rrserver_user_target_allowed(client->user, &http_users[uid], false)) {
      admin_user_error(client, "Only owners may edit protected accounts (including admin accounts)");
      dict_free(fields);

      return false;
   }
   const char *email = dict_get(fields, "email", http_users[uid].email);
   const char *privs = dict_get(fields, "permissions", http_users[uid].privs);
   const char *enabled = dict_get(fields, "enabled", http_users[uid].enabled ? "1" : "0");
   const char *required = dict_get(fields, "password_change_required", http_users[uid].password_change_required ? "1" : "0");
   char previous_sessions[32], previous_expiry[32];
   snprintf(previous_sessions, sizeof(previous_sessions), "%d", http_users[uid].max_sessions);
   snprintf(previous_expiry, sizeof(previous_expiry), "%lld", (long long)http_users[uid].password_expires);
   const char *sessions = dict_get(fields, "maxsessions", previous_sessions);
   const char *expiry = dict_get(fields, "password_expires", previous_expiry);

   if (dict_get_type(fields, "permissions") != VAL_END && !admin_actor_has_priv(client, "owner") && rrserver_user_privilege_has_elevated(privs)) {
      admin_user_error(client, "Only owners may grant protected privileges: owner, admin, bridge.admin, websdr.connect, websdr.admin");
      dict_free(fields);

      return false;
   }
   /* Validate only supplied fields; unchanged legacy account data must not
    * prevent a partial edit. Authorization checks above remain mandatory. */
   const char *error = NULL;
   char *end;
   if (dict_get_type(fields, "maxsessions") != VAL_END) {
      errno = 0;
      long maximum = strtol(sessions, &end, 10);
      if (!*sessions || *end || errno || maximum < 1 || maximum > HTTP_MAX_SESSIONS) {
         error = "Invalid maxsessions: must be 1..32";
      }
   }
   if (!error && dict_get_type(fields, "password_expires") != VAL_END && *expiry) {
      errno = 0;
      long long expires = strtoll(expiry, &end, 10);
      if (*end || errno || expires < 0) {
         error = "Invalid password expiry: enter Unix seconds or leave blank";
      }
   }
   if (!error && dict_get_type(fields, "email") != VAL_END && (strlen(email) > USER_EMAIL_LEN || strchr(email, '\n') || strchr(email, '\r'))) {
      error = "Invalid email address";
   }
   if (!error && dict_get_type(fields, "enabled") != VAL_END) {
      if (strcmp(enabled, "0") && strcmp(enabled, "1")) {
         error = "Invalid enabled value: expected 0 or 1";
      } else if (uid == client->user->uid && !strcmp(enabled, "0")) {
         error = "Cannot disable your own account";
      }
   }
   if (!error && dict_get_type(fields, "password_change_required") != VAL_END && strcmp(required, "0") && strcmp(required, "1")) {
      error = "Invalid password_change_required: expected 0 or 1";
   }
   if (!error && dict_get_type(fields, "permissions") != VAL_END) {
      if (strlen(privs) > USER_PRIV_LEN) {
         char message[128];
         snprintf(message, sizeof(message), "Privilege list too long: %zu bytes (maximum %d)", strlen(privs), USER_PRIV_LEN);
         admin_user_error(client, message);
         dict_free(fields);
         return false;
      }
      if (!rrserver_user_privilege_list_valid(privs, true)) {
         error = "Invalid privilege list: use comma-separated privilege names without spaces";
      }
   }
   if (error) {
      admin_user_error(client, error);
      dict_free(fields);
      return false;
   }
   const char *rig_option = dict_get(fields, "full_rig_access", NULL);
   bool change_rig = rig_option != NULL;
   bool grant_rig = rig_option && !strcmp(rig_option, "1");

   if (change_rig && ((strcmp(rig_option, "0") && strcmp(rig_option, "1")) || !admin_actor_has_priv(client, "owner"))) {
      admin_user_error(client, "Only owners may change Full Rig Access (0 or 1)");
      dict_free(fields);

      return false;
   }
   dict_del(fields, "full_rig_access");
   bool ok = db_user_edit(masterdb, name, fields);

   if (ok && change_rig) {
      ok = admin_full_rig_access(name, "", grant_rig);

      if (ok) {
         Log(LOG_AUDIT, "auth.users", "%s %s full rig access for %s", client->chatname, grant_rig ? "granted" : "revoked", name);
      }
   }

   if (ok) {
      const char *editable[] = {"email", "permissions", "enabled", "maxsessions", "password_change_required", "password_expires"};
      char changed[256] = "";

      for (unsigned i = 0; i < sizeof(editable) / sizeof(editable[0]); i++) {
         if (dict_get_type(fields, editable[i]) == VAL_END) {
            continue;
         }

         if (*changed) {
            strlcat(changed, ",", sizeof(changed));
         }
         strlcat(changed, editable[i], sizeof(changed));
      }

      if (*changed) {
         Log(LOG_AUDIT, "auth.users", "%s edited account %s fields %s", client->chatname, name, changed);
      }

      if (rrserver_user_reload_database(client)) {
         rrserver_admin_send(client, "users", "changed", NULL);
      } else {
         admin_user_error(client, "Account saved to SQLite, but reloading active account state failed; refresh before retrying");
         ok = false;
      }
   } else {
      admin_user_error(client, "Unable to save account to SQLite; see the server database log");
   }
   dict_free(fields);
   return ok;
}

#endif

/* Session IDs are non-secret fingerprints; never send bearer login tokens. */
static char *admin_session_id(const rrconn_t *session) {
   char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, session->token, -1);

   if (digest) {
      digest[20] = '\0';
   }

   return digest;
}

static bool admin_can_kick(const rrconn_t *actor, const rrconn_t *target) {
   if (!target || !target->authenticated || !target->is_ws || target == actor) {
      return false;
   }

   if (!target->user) {
      return false;
   }

   /* Admins cannot remove protected accounts. Even owners cannot kick another owner through this control. */
   if (has_priv(target->user->uid, "owner")) {
      return false;
   }

   return has_priv(actor->user->uid, "owner") || !has_priv(target->user->uid, "admin");
}

static void admin_sessions_list(rrconn_t *client) {
   rrserver_admin_send(client, "sessions", "begin", NULL);

   for (rrconn_t *session = http_client_list; session; session = session->next) {
      if (!session->is_ws || !session->authenticated) {
         continue;
      }
      char *id = admin_session_id(session);
      dict *row = dict_new();

      if (!row || !id) {
         dict_free(row);
         g_free(id);
         continue;
      }
      char connected_at[32];
      snprintf(connected_at, sizeof(connected_at), "%lld", (long long)session->connected);
      dict_add(row, "id", id);
      dict_add(row, "username", session->chatname);
      dict_add(row, "ip", session->user_ip);
      dict_add(row, "client", session->user_agent ? session->user_agent : "Unknown");
      dict_add(row, "server", cfg_get("station.name") ? cfg_get("station.name") : "Local");
      char exports[256];
      rrserver_serial_client_exports(session, exports, sizeof(exports));
      dict_add(row, "serial_ports", exports);
      dict_add(row, "connected", connected_at);
      dict_add(row, "kickable", admin_can_kick(client, session) ? "yes" : "no");
      rrserver_admin_send(client, "sessions", "row", row);
      dict_free(row);
      g_free(id);
   }

   rrserver_admin_send(client, "sessions", "end", NULL);
}

static void admin_sessions_kick(rrconn_t *client, const char *target, bool all) {
   unsigned kicked = 0;

   /* Save the next link before disconnecting the current client. */
   for (rrconn_t *session = http_client_list; session;) {
      rrconn_t *next = session->next;

      if (admin_can_kick(client, session)) {
         char *id = admin_session_id(session);
         bool matches = all || (id && target && !strcmp(id, target));
         g_free(id);

         if (matches && ws_kick_client(session, "Session disconnected by administrator")) {
            kicked++;
         }
      }
      session = next;
   }

   Log(LOG_AUDIT, "admin.sessions", "%s disconnected %u session(s)", client->chatname, kicked);
   admin_sessions_list(client);
}

/* Owner-only management of reusable scoped policies. Arguments are individually bound; remote subjects do not require accounts. */
static bool admin_privset_action(rrconn_t *client, const char *action, dict *request) {
   if (strncmp(action, "privset-", 8)) {
      return false;
   }

   if (!admin_actor_has_priv(client, "owner")) {
      ws_send_error(client, "Only owners may manage resource privilege sets");

      return true;
   }
   const char *name = dict_get(request, "admin.target", "");
   const char *data = dict_get(request, "admin.data", "");

   if (!*name || strlen(name) > 96 || strlen(data) > 512) {
      ws_send_error(client, "Invalid privilege set name or arguments");

      return true;
   }
   const char *sql = NULL;
   char a[130] = "", b[130] = "", d[130] = "", extra[16] = "";
   int args = sscanf(data, "%129s %129s %129s %15s", a, b, d, extra);

   if (!strcmp(action, "privset-create")) {
      sql = "INSERT INTO privilege_sets(name,description,created_by) VALUES(?1,?2,?3)";
   } else if (!strcmp(action, "privset-delete")) {
      if (*data) {
         ws_send_error(client, "privset-delete takes only a set name");

         return true;
      }
      sql = "DELETE FROM privilege_sets WHERE name=?1";
   } else if (!strcmp(action, "privset-entry")) {
      /* Set entries are leaf privileges. A group reference would create recursive policy evaluation; reject it even for non-GTK clients. */
      if (args != 2 || (strcmp(a, "allow") && strcmp(a, "deny")) || !*b || b[0] == '@' || strlen(b) > 128) {
         ws_send_error(client, "Usage: /admin privset-entry SET allow|deny PRIVILEGE");

         return true;
      }
      sql = "INSERT INTO privilege_set_entries(set_id,effect,privilege) "
            "SELECT id,?2,?3 FROM privilege_sets WHERE name=?1 "
            "ON CONFLICT(set_id,privilege) DO UPDATE SET effect=excluded.effect";
   } else if (!strcmp(action, "privset-unentry")) {
      if (args != 1) {
         ws_send_error(client, "Usage: /admin privset-unentry SET PRIVILEGE");

         return true;
      }
      sql = "DELETE FROM privilege_set_entries WHERE set_id="
            "(SELECT id FROM privilege_sets WHERE name=?1) AND privilege=?2";
   } else if (!strcmp(action, "privset-assign") || !strcmp(action, "privset-unassign")) {
      if (args != 3 ||
          !(!strcmp(b, "site") || !strcmp(b, "rig") || !strcmp(b, "vfo") || !strcmp(b, "room") || !strcmp(b, "media") || !strcmp(b, "serial") ||
            !strcmp(b, "file") || !strcmp(b, "bridge")) ||
          (!(!strcmp(b, "rig") && !strcmp(d, "*")) && (strlen(d) != 36 || !rr_object_uuid_valid(d)))) {
         ws_send_error(client, "Usage: /admin privset-assign SET user@host KIND RESOURCE-UUID (or rig *)");

         return true;
      }
      sql = !strcmp(action, "privset-assign")
               ? "INSERT INTO privilege_set_assignments "
                 "(set_id,subject_user,subject_host,resource_kind,resource_uuid,assigned_by) "
                 "SELECT id,?2,?3,t.resource_kind,t.resource_uuid,?6,?7 FROM privilege_sets JOIN access_request_targets t ON t.request_id=?8 WHERE name=?1 "
                 "ON CONFLICT(set_id,subject_user,subject_host,resource_kind,resource_uuid) "
                 "DO UPDATE SET assigned_by=excluded.assigned_by,remote_allowed=excluded.remote_allowed,assigned_at=unixepoch(),expires_at=NULL"
               : "DELETE FROM privilege_set_assignments WHERE set_id="
                 "(SELECT id FROM privilege_sets WHERE name=?1) AND subject_user=?2 "
                 "COLLATE NOCASE AND subject_host=?3 COLLATE NOCASE "
                 "AND resource_kind=?4 AND resource_uuid=?5";
   } else {
      ws_send_error(client, "Unknown privilege set operation");

      return true;
   }
   char username[130] = "", host[130] = "";

   if (strstr(action, "assign")) {
      char *at = strchr(a, '@');

      if (at) {
         *at++ = 0;

         if (!*at || strlen(at) >= sizeof(host)) {
            ws_send_error(client, "Invalid remote site");

            return true;
         }
         snprintf(host, sizeof(host), "%s", at);
      }

      if (!*a || strlen(a) > HTTP_USER_LEN) {
         ws_send_error(client, "Invalid subject username");

         return true;
      }
      snprintf(username, sizeof(username), "%s", a);
   }
   sqlite3_stmt *st = NULL;
   int rc = sqlite3_prepare_v2(masterdb, sql, -1, &st, NULL);

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      if (!strcmp(action, "privset-create")) {
         rc = sqlite3_bind_text(st, 2, data, -1, SQLITE_TRANSIENT);

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(st, 3, client->chatname, -1, SQLITE_TRANSIENT);
         }
      } else if (!strcmp(action, "privset-entry")) {
         rc = sqlite3_bind_text(st, 2, a, -1, SQLITE_TRANSIENT);

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(st, 3, b, -1, SQLITE_TRANSIENT);
         }
      } else if (!strcmp(action, "privset-unentry")) {
         rc = sqlite3_bind_text(st, 2, a, -1, SQLITE_TRANSIENT);
      } else if (strstr(action, "assign")) {
         rc = sqlite3_bind_text(st, 2, username, -1, SQLITE_TRANSIENT);

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(st, 3, host, -1, SQLITE_TRANSIENT);
         }

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(st, 4, b, -1, SQLITE_TRANSIENT);
         }

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(st, 5, d, -1, SQLITE_TRANSIENT);
         }

         if (rc == SQLITE_OK && !strcmp(action, "privset-assign")) {
            rc = sqlite3_bind_text(st, 6, client->chatname, -1, SQLITE_TRANSIENT);

            if (rc == SQLITE_OK) {
               rc = sqlite3_bind_int(st, 7, args == 4 ? 1 : 0);
            }
         }
      }
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_step(st);
   }
   bool ok = rc == SQLITE_DONE && sqlite3_changes(masterdb) > 0;

   if (st) {
      sqlite3_finalize(st);
   }

   if (!ok) {
      Log(LOG_WARN, "privset", "%s for %s failed: %s", action, name, sqlite3_errmsg(masterdb));
      ws_send_error(client, "Privilege set operation failed; check name, subject, or duplicates");
   } else {
      db_add_audit_event(masterdb, client->chatname, action, name);
      dict *row = dict_new();

      if (row) {
         dict_add(row, "name", name);
         dict_add(row, "operation", action);
         rrserver_admin_send(client, "privsets", "updated", row);
         dict_free(row);
      }
   }

   return true;
}

/* Direct resource grants complement reusable set assignments. Both resolve the same authoritative subject, and explicit deny takes precedence. */
static bool admin_resource_action(rrconn_t *client, const char *action, dict *request) {
   if (strcmp(action, "resource-grant") && strcmp(action, "resource-revoke")) {
      return false;
   }

   if (!admin_actor_has_priv(client, "owner")) {
      ws_send_error(client, "Only owners may edit scoped resource grants");

      return true;
   }
   const char *subject = dict_get(request, "admin.target", "");
   const char *data = dict_get(request, "admin.data", "");
   char username[HTTP_USER_LEN + 1] = "", host[128] = "";
   char kind[16] = "", uuid[64] = "", privilege[129] = "", effect[16] = "", extra[16] = "";

   if (!subject || !*subject || strlen(subject) > 256) {
      ws_send_error(client, "Resource grants require user@host subject");

      return true;
   }
   const char *at = strchr(subject, '@');
   size_t userlen = at ? (size_t)(at - subject) : strlen(subject);

   if (!userlen || userlen > HTTP_USER_LEN || (at && (!at[1] || strchr(at + 1, '@') || strlen(at + 1) >= sizeof(host)))) {
      ws_send_error(client, "Invalid subject; use user or user@host");

      return true;
   }
   memcpy(username, subject, userlen);

   if (at) {
      snprintf(host, sizeof(host), "%s", at + 1);
   }
   int n = sscanf(data, "%15s %63s %128s %15s %15s", kind, uuid, privilege, effect, extra);
   bool granting = !strcmp(action, "resource-grant");

   if ((granting ? (n != 4 && n != 5) || (n == 5 && strcmp(extra, "remote")) : n != 3) ||
       !(!strcmp(kind, "site") || !strcmp(kind, "rig") || !strcmp(kind, "vfo") || !strcmp(kind, "room") || !strcmp(kind, "media") || !strcmp(kind, "serial") ||
         !strcmp(kind, "file") || !strcmp(kind, "bridge")) ||
       !(((!strcmp(kind, "rig") || !strcmp(kind, "site")) && !strcmp(uuid, "*")) || rr_object_uuid_valid(uuid)) ||
       (granting && strcmp(effect, "allow") && strcmp(effect, "deny"))) {
      ws_send_error(client, "Usage: /admin resource-grant USER@HOST KIND UUID PRIVILEGE allow|deny");

      return true;
   }
   const char *sql = granting ? "INSERT INTO resource_privileges "
                                "(subject_user,subject_host,resource_kind,resource_uuid,privilege,effect,granted_by,remote_allowed) "
                                "VALUES(?1,?2,?3,?4,?5,?6,?7,?8) "
                                "ON CONFLICT(subject_user,subject_host,resource_kind,resource_uuid,privilege) "
                                "DO UPDATE SET effect=excluded.effect,remote_allowed=excluded.remote_allowed,granted_by=excluded.granted_by,"
                                "granted_at=unixepoch(),expires_at=NULL"
                              : "DELETE FROM resource_privileges WHERE subject_user=?1 COLLATE NOCASE "
                                "AND subject_host=?2 COLLATE NOCASE AND resource_kind=?3 "
                                "AND resource_uuid=?4 AND privilege=?5";
   sqlite3_stmt *st = NULL;
   int rc = sqlite3_prepare_v2(masterdb, sql, -1, &st, NULL);

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 1, username, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 2, host, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 3, kind, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 4, uuid, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(st, 5, privilege, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK && granting) {
      rc = sqlite3_bind_text(st, 6, effect, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK && granting) {
      rc = sqlite3_bind_text(st, 7, client->chatname, -1, SQLITE_TRANSIENT);

      if (rc == SQLITE_OK) {
         rc = sqlite3_bind_int(st, 8, n == 5 ? 1 : 0);
      }
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_step(st);
   }
   bool ok = rc == SQLITE_DONE && sqlite3_changes(masterdb) == 1;

   if (st) {
      sqlite3_finalize(st);
   }

   if (!ok) {
      Log(LOG_WARN, "privset", "%s %s failed: %s", action, subject, sqlite3_errmsg(masterdb));
      ws_send_error(client, "Unable to update resource grant");

      return true;
   }
   db_add_audit_event(masterdb, client->chatname, action, subject);
   dict *row = dict_new();

   if (row) {
      dict_add(row, "subject", subject);
      dict_add(row, "resource", uuid);
      dict_add(row, "privilege", privilege);
      rrserver_admin_send(client, "grants", "updated", row);
      dict_free(row);
   }

   return true;
}

/* Manage symbolic user groups without trusting caller-provided IDs or SQL. */
static bool admin_group_action(rrconn_t *client, const char *action, dict *request) {
   if (strncmp(action, "group-", 6)) {
      return false;
   }

   if (!admin_actor_has_priv(client, "owner")) {
      ws_send_error(client, "Only owners may manage user groups");

      return true;
   }
   const char *group = dict_get(request, "admin.target", "");
   const char *data = dict_get(request, "admin.data", "");

   if (!*group || strlen(group) > 64) {
      ws_send_error(client, "Select a valid group name");

      return true;
   }

   for (const unsigned char *p = (const unsigned char *)group; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') {
         ws_send_error(client, "Group names allow letters, digits, _ and -");

         return true;
      }
   }

   const char *sql = NULL;
   char user[HTTP_USER_LEN + 1] = "", host[128] = "", kind[16] = "", resource[129] = "", priv[129] = "", effect[16] = "", extra[2] = "";

   if (!strcmp(action, "group-create")) {
      if (strlen(data) > 256) {
         ws_send_error(client, "Group description too long");

         return true;
      }
      sql = "INSERT INTO user_groups(name,description) VALUES(?1,?2)";
   } else if (!strcmp(action, "group-delete")) {
      sql = "DELETE FROM user_groups WHERE name=?1";
   } else if (!strcmp(action, "group-add-user") || !strcmp(action, "group-remove-user")) {
      if (!*data || strlen(data) > HTTP_USER_LEN + 128 || strchr(data, ' ')) {
         ws_send_error(client, "Expected username or username@site");

         return true;
      }
      const char *at = strchr(data, '@');
      size_t n = at ? (size_t)(at - data) : strlen(data);

      if (!n || n > HTTP_USER_LEN || (at && (!at[1] || strlen(at + 1) >= sizeof(host)))) {
         ws_send_error(client, "Invalid group member");

         return true;
      }
      memcpy(user, data, n);

      if (at) {
         snprintf(host, sizeof(host), "%s", at + 1);
      }
      sql = !strcmp(action, "group-add-user")
               ? "INSERT OR IGNORE INTO user_group_members(group_name,subject_user,subject_host) VALUES(?1,?2,?3)"
               : "DELETE FROM user_group_members WHERE group_name=?1 AND subject_user=?2 COLLATE NOCASE AND subject_host=?3 COLLATE NOCASE";
   } else if (!strcmp(action, "group-grant") || !strcmp(action, "group-ungrant")) {
      int count = sscanf(data, "%15s %128s %128s %15s %1s", kind, resource, priv, effect, extra);
      bool granting = !strcmp(action, "group-grant");

      if (count != (granting ? 4 : 3) || (strcmp(kind, "rig") && strcmp(kind, "room")) || !*resource || strlen(resource) > 128 ||
          (granting && strcmp(effect, "allow") && strcmp(effect, "deny"))) {
         ws_send_error(client, "Usage: group-grant GROUP rig|room NAME|* PRIVILEGE allow|deny");

         return true;
      }
      sql = granting ? "INSERT INTO user_group_privileges(group_name,resource_kind,resource_name,privilege,effect) VALUES(?1,?2,?3,?4,?5) "
                       "ON CONFLICT(group_name,resource_kind,resource_name,privilege) DO UPDATE SET effect=excluded.effect"
                     : "DELETE FROM user_group_privileges WHERE group_name=?1 AND resource_kind=?2 AND resource_name=?3 AND privilege=?4";
   } else {
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   int rc = sqlite3_prepare_v2(masterdb, sql, -1, &stmt, NULL);

   if (rc == SQLITE_OK) {
      rc = sqlite3_bind_text(stmt, 1, group, -1, SQLITE_TRANSIENT);
   }

   if (rc == SQLITE_OK) {
      if (!strcmp(action, "group-create")) {
         rc = sqlite3_bind_text(stmt, 2, data, -1, SQLITE_TRANSIENT);
      } else if (!strcmp(action, "group-add-user") || !strcmp(action, "group-remove-user")) {
         rc = sqlite3_bind_text(stmt, 2, user, -1, SQLITE_TRANSIENT);

         if (rc == SQLITE_OK) {
            rc = sqlite3_bind_text(stmt, 3, host, -1, SQLITE_TRANSIENT);
         }
      } else if (!strcmp(action, "group-grant") || !strcmp(action, "group-ungrant")) {
         const char *params[] = {kind, resource, priv, effect};
         unsigned n = !strcmp(action, "group-grant") ? 4 : 3;

         for (unsigned j = 0; rc == SQLITE_OK && j < n; j++) {
            rc = sqlite3_bind_text(stmt, (int)j + 2, params[j], -1, SQLITE_TRANSIENT);
         }
      }
   }

   if (rc == SQLITE_OK) {
      rc = sqlite3_step(stmt);
   }
   sqlite3_finalize(stmt);

   if (rc != SQLITE_DONE) {
      ws_send_error(client, "Unable to save group change: %s", sqlite3_errmsg(masterdb));
   } else {
      db_add_audit_event(masterdb, client->chatname, action, group);
      rrserver_admin_send(client, "groups", "updated", NULL);
   }

   return true;
}

static void admin_control_reply(rrconn_t *client, const rr_platform_control_state_t *s, const char *action) {
   dict *row = dict_new();

   if (!row) {
      return;
   }
   char number[32];
   dict_add(row, "name", s->name);
   dict_add(row, "label", s->label);
   dict_add(row, "unit", s->unit);
   dict_add(row, "privilege", s->privilege);
   snprintf(number, sizeof(number), "%d", s->current);
   dict_add(row, "current", number);
   snprintf(number, sizeof(number), "%d", s->minimum);
   dict_add(row, "minimum", number);
   snprintf(number, sizeof(number), "%d", s->maximum);
   dict_add(row, "maximum", number);
   snprintf(number, sizeof(number), "%d", s->step);
   dict_add(row, "step", number);
   dict_add_bool(row, "writable", s->writable);
   rrserver_admin_send(client, "controls", action, row);
   dict_free(row);
}

static bool admin_control_visit(const rr_platform_control_state_t *s, void *user) {
   admin_control_reply((rrconn_t *)user, s, "row");

   return false;
}

#if defined(RR_HAVE_RUSTYSCRIPT) && defined(USE_SQLITE)
static void handle_script_admin(rrconn_t *client, dict *request, const char *action);
#endif

#ifdef USE_SQLITE
static void admin_routing_config(rrconn_t *client, dict *request, const char *action);
/* Rig backend configuration is declarative. New instances and changed
 * hardware parameters are constructed at next rrserver restart, never in
 * the middle of a live PTT/CAT transaction. */
static bool backend_stage_number(const char *value, long min, long max) {
   if (!value || !*value) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   long n = strtol(value, &end, 10);
   return !errno && end != value && !*end && n >= min && n <= max;
}
static bool backend_stage_string(const char *value, size_t max) {
   if (!value || !*value || strlen(value) > max) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
/* Add Rig provisions its connected default chain in the existing
 * server graph page. The snapshot
 * and revision are committed together so other remote editors see a CAS
 * conflict instead of overwriting the just-added rig. No host sound device
 * is automatically claimed or opened by this operation. */
static bool admin_backend_graph_provision(const char *alias, const char *uuid, unsigned *page_out) {
   if (!alias || !uuid)
      return false;
   sqlite3 *db = rr_server_config_db();
   char *before = rrserver_audio_routing_snapshot();
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   if (!db || !before || !document) {
      g_free(before);
      g_free(document);
      return false;
   }
   char error[256] = {0};
   bool ok = rr_audio_route_document_parse(before, document, error, sizeof(error));
   g_free(before);
   bool existing = false;
   for (unsigned i = 0; ok && i < document->rig_count; i++) {
      if (!g_ascii_strcasecmp(document->rigs[i].uuid, uuid)) {
         existing = true;
         break;
      }
   }
   unsigned page = 1;
   if (ok)
      ok = rr_audio_route_document_provision_rig(document, uuid, alias, &page);
   char *text = ok && !existing ? rr_audio_route_document_format(document) : NULL;
   if (ok && !existing)
      ok = text && rrserver_audio_routing_document_validate(text, error, sizeof(error));
   if (!ok)
      Log(LOG_WARN, "routing", "Rig %s graph provisioning failed: %s", alias, error[0] ? error : "capacity or layout validation");
   if (ok && !existing) {
      sqlite3_stmt *st = NULL;
      ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
      sqlite3_int64 revision = 0;
      if (ok) {
         ok = sqlite3_prepare_v2(db, "SELECT revision FROM server_routing_graphs WHERE name='audio'", -1, &st, NULL) == SQLITE_OK;
         if (ok) {
            int step = sqlite3_step(st);
            if (step == SQLITE_ROW)
               revision = sqlite3_column_int64(st, 0);
            else if (step != SQLITE_DONE)
               ok = false;
         }
         sqlite3_finalize(st);
         st = NULL;
      }
      if (ok) {
         ok = sqlite3_prepare_v2(db,
             "INSERT INTO server_routing_graphs(name,revision,snapshot,updated_by,updated_at)"
             " VALUES('audio',?1,?2,'rig.backend.provision',strftime('%s','now'))"
             " ON CONFLICT(name) DO UPDATE SET revision=excluded.revision,"
             "snapshot=excluded.snapshot,updated_by=excluded.updated_by,"
             "updated_at=excluded.updated_at WHERE revision=?3",
             -1, &st, NULL) == SQLITE_OK;
         if (ok) {
            sqlite3_bind_int64(st, 1, revision + 1);
            sqlite3_bind_text(st, 2, text, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, revision);
            ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db) == 1;
         }
         sqlite3_finalize(st);
      }
      if (ok)
         ok = sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
      if (!ok) {
         (void)sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
         Log(LOG_WARN, "routing", "Rig %s: could not save default graph revision", alias);
      } else {
         ok = rrserver_audio_routing_apply(text);
         if (!ok)
            Log(LOG_CRIT, "routing", "Rig %s: saved default graph but runtime activation failed", alias);
      }
   }
   if (ok && page_out)
      *page_out = page;
   g_free(text);
   g_free(document);
   return ok;
}

/* Restore missing pages for rigs that were loaded from saved backend
 * settings at startup. Preserve existing routing and never restart workers. */
static bool admin_backend_graph_reconcile(rr_server_rig_t *radio, void *unused) {
   (void)unused;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   const char *uuid = rr_server_rig_id(radio);
   if (!alias || !uuid || !*uuid) return false;
   char *snapshot = rrserver_audio_routing_snapshot();
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   bool valid = snapshot && doc && rr_audio_route_document_parse(snapshot, doc, NULL, 0);
   bool present = false;
   if (valid) {
      for (unsigned i = 0; i < doc->rig_count; i++) {
         if (!g_ascii_strcasecmp(doc->rigs[i].uuid, uuid)) {
            present = true;
            break;
         }
      }
   }
   g_free(snapshot);
   g_free(doc);
   if (!valid) {
      Log(LOG_WARN, "routing", "Cannot inspect existing graph while reconciling rig %s", alias);
   } else if (!present) {
      unsigned page = 0;
      if (admin_backend_graph_provision(alias, uuid, &page))
         Log(LOG_INFO, "routing", "Restored missing SrvRouting page %u for running rig %s", page, alias);
      else
         Log(LOG_WARN, "routing", "Could not provision missing SrvRouting graph for running rig %s", alias);
   }
   return false;
}
/* Backend-stage errors use the same typed result channel as success.
 * Bare WebSocket errors alone never updated the SrvRouting GTK status and
 * left operators looking at "awaiting server response" indefinitely. */
static void admin_backend_stage_failed(rrconn_t *client, const char *message) {
   Log(LOG_WARN,"admin.backend","Backend configuration rejected for %s: %s",
       client ? client->chatname : "(unknown)",message ? message : "(no reason supplied)");
   dict *row = dict_new();
   if (row) {
      dict_add(row, "message", message);
      rrserver_admin_send(client, "server-audio-routing", "backend-failed", row);
      dict_free(row);
   }
   ws_send_error(client, "%s", message);
}
static void admin_backend_stage(rrconn_t *client, dict *request) {
   if (!admin_actor_has_priv(client, "owner|superadmin")) {
      admin_backend_stage_failed(client, "Owner privilege required to configure rig backends");
      return;
   }
   if (whos_talking()) {
      admin_backend_stage_failed(client, "Release PTT before staging backend changes");
      return;
   }
   const char *data = dict_get(request, "admin.data", "");
   if (!data || !*data || strlen(data) > 4096) {
      admin_backend_stage_failed(client, "Invalid backend configuration payload");
      return;
   }
   GKeyFile *kf = g_key_file_new();
   gboolean ok = g_key_file_load_from_data(kf, data, -1, G_KEY_FILE_NONE, NULL);
   gchar *alias = ok ? g_key_file_get_string(kf, "backend", "alias", NULL) : NULL;
   gchar *type = ok ? g_key_file_get_string(kf, "backend", "type", NULL) : NULL;
   gchar *device = ok ? g_key_file_get_string(kf, "backend", "device", NULL) : NULL;
   gchar *model = ok ? g_key_file_get_string(kf, "backend", "model", NULL) : NULL;
   gchar *baud = ok ? g_key_file_get_string(kf, "backend", "baud", NULL) : NULL;
   gchar *tx = ok ? g_key_file_get_string(kf, "backend", "tx_enabled", NULL) : NULL;
   gchar *vfos = ok ? g_key_file_get_string(kf, "backend", "vfos", NULL) : NULL;
   /* Optional for older rrclient versions; absent values must not erase
    * existing [rig] or SQLite settings. */
   static const struct {const char *wire, *config;} extras[] = {
      {"name", "name"}, {"reconnect_interval", "reconnect-interval"},
      {"state_interval", "state-interval"}, {"hamlib_timeout", "hamlib.timeout-ms"},
      {"rx_independent", "rx-independent-tuning"}, {"audio_per_vfo", "audio.per-vfo"},
      {"audio_backend", "audio.device-backend"}, {"audio_rate", "audio.rate"},
      {"audio_mode", "audio.pipeline-mode"}
   };
   gchar *extra_values[G_N_ELEMENTS(extras)] = {0};
   for (guint i = 0; ok && i < G_N_ELEMENTS(extras); i++)
      extra_values[i] = g_key_file_get_string(kf, "backend", extras[i].wire, NULL);
   const bool create_only = ok && g_key_file_get_boolean(kf, "backend", "create", NULL);
   gchar *previous_vfos = NULL;
   const bool is_internal = type && !strcmp(type, "internal");
   const bool is_hamlib = type && (!strcmp(type, "hamlib") || !strcmp(type, "hamlib-legacy"));
   const bool is_yaesu = type && !strcmp(type, "yaesu");
   ok = ok && backend_stage_string(alias, 64) && rr_rig_config_alias_valid(alias) &&
        (is_internal || is_hamlib || is_yaesu) && backend_stage_string(vfos, 64) &&
        rr_backend_vfo_spec_valid(vfos);
   if (ok) {
      for (const char *p = vfos; *p; p++) {
         if (!g_ascii_isalpha(*p) && *p != ' ' && *p != ',') {
            ok = false;
            break;
         }
      }
   }
   if (ok && !is_internal) {
      ok = backend_stage_string(device, 200) && backend_stage_string(model, 32) && backend_stage_number(baud, 4800, 115200);
      if (ok) {
         long speed = strtol(baud, NULL, 10);
         ok = speed == 4800 || speed == 9600 || speed == 19200 || speed == 38400 || speed == 57600 || speed == 115200;
      }
      if (ok && is_hamlib) {
         ok = backend_stage_number(model, 1, 100000);
      }
      if (ok && is_yaesu) {
         ok = !strcmp(model, "FT-891") || !strcmp(model, "FT-991A");
      }
   }
   if (ok && tx && strcmp(tx, "true") && strcmp(tx, "false")) {
      ok = false;
   }
   if (ok) {
      for (guint i = 0; i < G_N_ELEMENTS(extras); i++) {
         const char *v = extra_values[i];
         if (!v) continue;
         switch (i) {
         case 0: ok = backend_stage_string(v, 120); break;
         case 1: ok = backend_stage_number(v, 0, 3600); break;
         case 2: ok = backend_stage_number(v, 1, 3600); break;
         case 3: ok = backend_stage_number(v, 1, 5000); break;
         case 4: case 5: ok = !strcmp(v, "true") || !strcmp(v, "false"); break;
         case 6: ok = !strcmp(v, "alsa") || !strcmp(v, "pulse"); break;
         case 7: ok = !strcmp(v, "44100") || !strcmp(v, "48000"); break;
         case 8: ok = !strcmp(v, "generated") || !strcmp(v, "configured"); break;
         default: ok = false; break;
         }
         if (!ok) break;
      }
   }
   if (ok) {
      const char *allowed[] = {"alias", "type", "device", "model", "baud", "tx_enabled", "vfos", "create",
                               "name", "reconnect_interval", "state_interval", "hamlib_timeout",
                               "rx_independent", "audio_per_vfo", "audio_backend", "audio_rate", "audio_mode"};
      gsize count = 0;
      gchar **keys = g_key_file_get_keys(kf, "backend", &count, NULL);
      ok = keys && count <= G_N_ELEMENTS(allowed);
      for (gsize i = 0; ok && i < count; i++) {
         bool found = false;
         for (guint j = 0; j < G_N_ELEMENTS(allowed); j++) {
            if (!strcmp(keys[i], allowed[j])) {
               found = true;
               break;
            }
         }
         if (!found) {
            ok = false;
         }
      }
      g_strfreev(keys);
   }
   sqlite3 *configdb = rr_server_config_db();
   if (!ok || !configdb) {
      admin_backend_stage_failed(client, "Invalid backend options or database unavailable");
      goto backend_done;
   }
   /* New rigs and all existing backend/VFO changes use the per-rig live
    * registry/worker lifecycle. The remote editor never reloads rrserver's
    * whole module registry, other rigs, or the server-wide media graph. */
   rr_server_rig_t *current_rig = rig.rigs ? rr_rig_registry_find_alias(rig.rigs, alias) : NULL;
   if (create_only && current_rig) {
      admin_backend_stage_failed(client, "Rig alias already exists. Choose an unused name or configure the existing rig.");
      goto backend_done;
   }
   /* Compare the old VFO topology before replacing its SQLite override.
    * The isolated Hamlib restart preserves VFO objects only when the
    * requested topology is unchanged. */
   previous_vfos = current_rig ? g_strdup(rr_rig_config_get(alias, "vfos")) : NULL;
   /* File-managed deployments can still reconfigure an existing rig
    * temporarily in their in-memory settings DB. A newly created rig
    * needs the persistent registry entry for future reconnects. */
   if (!cfg_get_bool("core.dynamic-config", true) && !current_rig) {
      admin_backend_stage_failed(client, "Creating a persistent rig requires dynamic configuration; existing rigs may be reloaded temporarily");
      goto backend_done;
   }
   if (sqlite3_exec(configdb,
                    "CREATE TABLE IF NOT EXISTS server_rig_backend_settings("
                    "alias TEXT NOT NULL,key TEXT NOT NULL,value TEXT NOT NULL,"
                    "PRIMARY KEY(alias,key))",
                    NULL, NULL, NULL) != SQLITE_OK ||
       sqlite3_exec(configdb, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      admin_backend_stage_failed(client, "Cannot prepare backend configuration transaction");
      goto backend_done;
   }
   const char *fields[7] = {"backend", "vfos", "hamlib.device", "hamlib.model", "hamlib.baud", "yaesu.device", "yaesu.model"};
   const char *values[7] = {type, vfos, device, model, baud, device, model};
   gboolean saved = TRUE;
   sqlite3_stmt *stmt = NULL;
   /* Replace only fields owned by the SrvRouting backend editor.
    * Deleting every override also erased settings not exposed by this
    * dialog (PTT, audio, model-specific options, names, etc.), making a
    * live-created rig diverge from an equivalent [rig] configuration. */
   if (sqlite3_prepare_v2(configdb,
         "DELETE FROM server_rig_backend_settings WHERE alias=?1 AND key IN ("
         "'backend','vfos','hamlib.device','hamlib.model','hamlib.baud',"
         "'hamlib.tx-enabled','yaesu.device','yaesu.model','yaesu.baud','deleted')",
         -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
      saved = sqlite3_step(stmt) == SQLITE_DONE;
   } else {
      saved = FALSE;
   }
   sqlite3_finalize(stmt);
   for (guint i = 0; saved && i < G_N_ELEMENTS(fields); i++) {
      if (i >= 2 && is_internal) {
         continue;
      }
      if (i >= 5 && !is_yaesu) {
         continue;
      }
      if (i >= 2 && i <= 4 && !is_hamlib) {
         continue;
      }
      stmt = NULL;
      saved = sqlite3_prepare_v2(configdb,
                                 "INSERT INTO server_rig_backend_settings(alias,key,value)"
                                 " VALUES(?1,?2,?3)",
                                 -1, &stmt, NULL) == SQLITE_OK;
      if (saved) {
         sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
         sqlite3_bind_text(stmt, 2, fields[i], -1, SQLITE_STATIC);
         sqlite3_bind_text(stmt, 3, values[i], -1, SQLITE_TRANSIENT);
         saved = sqlite3_step(stmt) == SQLITE_DONE;
      }
      sqlite3_finalize(stmt);
   }
   for (guint i = 0; saved && i < G_N_ELEMENTS(extras); i++) {
      if (!extra_values[i]) continue;
      stmt = NULL;
      saved = sqlite3_prepare_v2(configdb,
               "INSERT INTO server_rig_backend_settings(alias,key,value) VALUES(?1,?2,?3)"
               " ON CONFLICT(alias,key) DO UPDATE SET value=excluded.value",
               -1, &stmt, NULL) == SQLITE_OK;
      if (saved) {
         sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
         sqlite3_bind_text(stmt, 2, extras[i].config, -1, SQLITE_STATIC);
         sqlite3_bind_text(stmt, 3, extra_values[i], -1, SQLITE_TRANSIENT);
         saved = sqlite3_step(stmt) == SQLITE_DONE;
      }
      sqlite3_finalize(stmt);
   }
   if (saved && !is_internal) {
      const char *key = is_yaesu ? "yaesu.baud" : "hamlib.tx-enabled";
      const char *value = is_yaesu ? baud : (tx ? tx : "false");
      stmt = NULL;
      saved = sqlite3_prepare_v2(configdb,
                                 "INSERT INTO server_rig_backend_settings(alias,key,value)"
                                 " VALUES(?1,?2,?3)",
                                 -1, &stmt, NULL) == SQLITE_OK;
      if (saved) {
         sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
         sqlite3_bind_text(stmt, 2, key, -1, SQLITE_STATIC);
         sqlite3_bind_text(stmt, 3, value, -1, SQLITE_TRANSIENT);
         saved = sqlite3_step(stmt) == SQLITE_DONE;
      }
      sqlite3_finalize(stmt);
   }
   if (sqlite3_exec(configdb, saved ? "COMMIT" : "ROLLBACK", NULL, NULL, NULL) != SQLITE_OK) {
      saved = FALSE;
   }
   if (!saved) {
      admin_backend_stage_failed(client, "Could not save backend configuration");
   } else {
      /* The worker's physical key-up path is serialized by its shutdown.
       * Do not start a replacement while any talker is active. */
      const rr_backend_t *old_backend = current_rig ? rr_server_rig_backend(current_rig) : NULL;
      const char *old_type = old_backend && old_backend->type ? old_backend->type->name : NULL;
      const gboolean same_hamlib = old_type && !strcmp(old_type, "hamlib") &&
                                  !strcmp(type, "hamlib") &&
                                  previous_vfos && !strcmp(previous_vfos, vfos);
      /* A model/endpoint/baud edit of an existing Hamlib rig needs only
       * its isolated worker recreated, not a full backend/VFO teardown. */
      gboolean restarted = current_rig && !whos_talking() &&
         (same_hamlib ? rr_backend_restart_hamlib(alias) : rr_backend_reconfigure_rig_live(alias));
      /* Start a newly saved backend immediately on the server control
       * loop. A layout/provisioning failure must not prevent CAT startup:
       * physical RX/TX audio is still graph-controlled, and TX remains
       * explicitly opt-in under the existing rig safety checks. */
      const gboolean newly_added = current_rig == NULL;
      char *new_uuid = NULL;
      unsigned new_page = 0;
      gboolean graph_ready = FALSE, live_added = FALSE, media_ready = FALSE, audio_ready = FALSE;
      if (newly_added) {
         const char *station = cfg_get("station.name");
         new_uuid = station && *station ? db_rig_uuid_get_or_create(masterdb, station, alias) : NULL;
         /* Match startup: rig/VFO/room -> RX/TX media channels -> routing
          * graph -> PCM. The media-channel step used to be missing from
          * hot-add, leaving new rigs invisible to audio subscriptions. */
         live_added = rr_backend_add_rig_live(alias);
         if (live_added && new_uuid) {
            rr_server_rig_t *added = rr_rig_registry_find_alias(rig.rigs, alias);
            if (added) {
               media_ready = !rrserver_media_add_rig(added);
               if (media_ready)
                  (void)media_send_available_all(NULL);
               else {
                  /* Do not expose a keyable rig with incomplete media setup. */
                  rr_rig_set_halted(added, true);
                  Log(LOG_CRIT, "ws.media", "Hot-added rig %s: media channel setup failed; TX halted", alias);
               }
            }
            graph_ready = admin_backend_graph_provision(alias, new_uuid, &new_page);
            if (added && media_ready)
               audio_ready = rrserver_media_audio_start_rig(added);
         }
      }
      const gboolean active = restarted || live_added;
      if (!active || (newly_added && (!media_ready || !graph_ready || !audio_ready)))
         Log(LOG_WARN,"admin.backend",
             "Rig %s backend=%s saved but incomplete: live=%s media=%s graph=%s pcm=%s; inspect backend, routing and audio.device logs",
             alias,type,active ? "yes" : "no",media_ready ? "ready" : "unavailable",
             graph_ready ? "ready" : "unavailable",audio_ready ? "ready" : "unavailable");
      else
         Log(LOG_INFO,"admin.backend","Rig %s backend=%s configured and %s",alias,type,
             newly_added ? "started live with media and PCM" : "reloaded live");
      dict *reply = dict_new();
      if (reply) {
         dict_add(reply, "alias", alias);
         dict_add(reply, "type", type);
         dict_add_bool(reply, "new_rig", newly_added);
         dict_add_bool(reply, "graph_ready", graph_ready);
         dict_add_bool(reply, "live", active);
         if (newly_added) {
            dict_add_bool(reply, "media_ready", media_ready);
            dict_add_bool(reply, "audio_ready", audio_ready);
         }
         if (new_uuid)
            dict_add(reply, "id", new_uuid);
         if (graph_ready)
            dict_add_uint(reply, "page", new_page);
         dict_add(reply, "restart_required", "false");
         dict_add(reply, "worker_restarted", restarted ? "true" : "false");
         if (newly_added && !live_added)
            dict_add(reply, "warning", "Rig settings saved, but live backend startup failed. Check backend logs; TX remains halted.");
         else if (newly_added && !media_ready)
            dict_add(reply, "warning", "Rig backend started, but RX/TX media channel setup failed; TX halted. Check ws.media logs.");
         else if (newly_added && !graph_ready)
            dict_add(reply, "warning",
                     audio_ready ? "Rig backend and PCM started, but its default routing graph was not activated. Refresh SrvRouting and inspect routing logs."
                                 : "Rig backend started, but routing graph provisioning and PCM startup failed. Check routing and audio.device logs.");
         else if (newly_added && !audio_ready)
            dict_add(reply, "warning", "Rig backend and default routing graph are ready, but its PCM endpoints failed to start. Check audio.device logs.");
         else if (!newly_added && !restarted)
            dict_add(reply, "warning", "Rig settings saved, but in-place backend/VFO reload failed; rig remains halted for TX safety. Review backend logs and retry.");
         rrserver_admin_send(client, "server-audio-routing", "backend-staged", reply);
         dict_free(reply);
      }
      char *audit = g_strdup_printf("rig=%s backend=%s %s", alias, type,
                                    live_added ? (graph_ready ? "hot-added-with-default-graph" : "hot-added-routing-pending") :
                                    restarted ? "backend-worker-reloaded" : "live-reload-failed");
      free(new_uuid);
      if (audit) {
         db_add_audit_event(masterdb, client->chatname, "rig.backend.stage", audit);
         g_free(audit);
      }
   }
backend_done:
   for (guint i = 0; i < G_N_ELEMENTS(extras); i++) g_free(extra_values[i]);
   g_free(previous_vfos);
   g_free(alias);
   g_free(type);
   g_free(device);
   g_free(model);
   g_free(baud);
   g_free(tx);
   g_free(vfos);
   g_key_file_unref(kf);
}
static bool admin_sdr_describe(const struct rr_server_sdr_config *config, bool online, bool connected, void *userdata) {
   rrconn_t *client = userdata;
   dict *row = dict_new();
   if (!row) {
      return true;
   }
   char center[24], tune[24], ppm[24], gain[24];
   g_snprintf(center, sizeof(center), "%u", config->center_hz);
   g_snprintf(tune, sizeof(tune), "%u", config->tune_hz);
   g_snprintf(ppm, sizeof(ppm), "%d", config->ppm);
   g_snprintf(gain, sizeof(gain), "%d", config->gain_tenths);
   dict_add(row, "name", config->name);
   dict_add(row, "serial", config->serial);
   dict_add(row, "rig_alias", config->rig_alias);
   dict_add(row, "mode", config->mode);
   dict_add(row, "center_hz", center);
   dict_add(row, "tune_hz", tune);
   dict_add(row, "ppm", ppm);
   dict_add(row, "gain", gain);
   dict_add(row, "online", online ? "true" : "false");
   dict_add(row, "connected", connected ? "true" : "false");
   rrserver_sdr_send(client, "server-sdr-config", "row", row);
   dict_free(row);
   return false;
}
static bool admin_sdr_number(const char *text, long long low, long long high, long long *out) {
   if (!text || !*text) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   long long n = g_ascii_strtoll(text, &end, 10);
   if (errno || end == text || *end || n < low || n > high) {
      return false;
   }
   *out = n;
   return true;
}
static void admin_sdr_tune(rrconn_t *client, dict *request) {
   const char *data = dict_get(request, "sdr.data", "");
   if (!data || strlen(data) > 512) {
      ws_send_error(client, "Invalid slice tuning request");
      return;
   }
   GKeyFile *file = g_key_file_new();
   gboolean valid = g_key_file_load_from_data(file, data, -1, G_KEY_FILE_NONE, NULL);
   gchar *name = valid ? g_key_file_get_string(file, "sdr", "name", NULL) : NULL;
   gchar *frequency = valid ? g_key_file_get_string(file, "sdr", "frequency", NULL) : NULL;
   gchar *mode = valid ? g_key_file_get_string(file, "sdr", "mode", NULL) : NULL;
   long long hz = 0;
   char error[160] = {0};
   valid = valid && name && *name && strlen(name) < 64 && admin_sdr_number(frequency, 1000000, UINT32_MAX, &hz) &&
           (!mode || !*mode || !strcmp(mode, "AM") || !strcmp(mode, "NFM"));
   /* Administrators can tune configured slices from Srv Routing.
    * An ordinary RX operator may tune only the slice room they joined,
    * never an unrelated rig or another receiver's control endpoint. */
   gboolean authorized = admin_actor_has_sdr_priv(client, "owner|superadmin|elmer");
   if (valid && !authorized && client->user && admin_actor_has_sdr_priv(client, "rx|websdr.connect|websdr.admin")) {
      char room[32];
      g_snprintf(room, sizeof(room), "#sdr-%08x", g_str_hash(name));
      /* Match the existing shared-receiver policy: the longest-present
       * listener owns its VFO until they leave. */
      authorized = ws_room_sdr_tuning_owner(client, room);
   }
   if (valid && !authorized) {
      ws_send_error(client, "SDR tuning requires owner/elmer or first-listener RX control of the slice room");
   } else if (!valid || !rrserver_sdr_local_tune(name, (uint32_t)hz, mode, error, sizeof(error))) {
      ws_send_error(client, "SDR tune rejected: %s", valid ? error : "Invalid slice, frequency or mode");
   } else {
      dict *reply = dict_new();
      if (reply) {
         char number[32];
         g_snprintf(number, sizeof(number), "%u", (uint32_t)hz);
         dict_add(reply, "name", name);
         dict_add(reply, "frequency", number);
         if (mode && *mode) {
            dict_add(reply, "mode", mode);
         }
         dict_add(reply, "pending", "true");
         rrserver_sdr_send(client, "server-sdr-config", "tune-pending", reply);
         dict_free(reply);
      }
   }
   g_free(name);
   g_free(frequency);
   g_free(mode);
   g_key_file_unref(file);
}
typedef struct {
   rrconn_t *creator;
   char name[64], room[32];
   gint64 created_at;
} RequestedSdrSlice;
static GHashTable *requested_sdr_slices;
static gboolean requested_sdr_has_listener(const char *room, const rrconn_t *leaving) {
   for (rrconn_t *c = http_client_list; c; c = c->next) {
      if (c != leaving && c->is_ws && c->authenticated && ws_client_in_room(c, room)) {
         return TRUE;
      }
   }
   /* Linked listeners live in owner-side virtual sessions, not the
    * HTTP client list. Do not collect slices while those users are joined. */
   for (struct remote_session *r = rr_relay_remotes; r; r = r->next) {
      if (&r->client != leaving && r->client.authenticated && ws_client_in_room(&r->client, room)) {
         return TRUE;
      }
   }
   return FALSE;
}
static void requested_sdr_sweep(const char *room, const rrconn_t *leaving, gboolean timed_out) {
   if (!requested_sdr_slices) {
      return;
   }
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, requested_sdr_slices);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      RequestedSdrSlice *lease = value;
      if (room && strcmp(room, lease->room)) {
         continue;
      }
      if (!room && !timed_out && lease->creator != leaving) {
         continue;
      }
      if (timed_out && g_get_monotonic_time() - lease->created_at < 120 * G_USEC_PER_SEC) {
         continue;
      }
      if (requested_sdr_has_listener(lease->room, leaving)) {
         continue;
      }
      /* Each requested slice is independent, so deleting it cannot
       * retune the physical center shared by other active slices. */
      if (rrserver_sdr_local_remove(lease->name)) {
         Log(LOG_INFO, "sdr.local", "Released unused requested slice %s", lease->name);
         g_hash_table_iter_remove(&iter);
      }
   }
}
static void requested_sdr_room_part(const char *event, const char *room, rrconn_t *client, void *user) {
   (void)event;
   (void)user;
   if (room) {
      requested_sdr_sweep(room, client, FALSE);
   }
}
static void requested_sdr_closed(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)user;
   requested_sdr_sweep(NULL, client, FALSE);
}
static void requested_sdr_poll(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)client;
   (void)user;
   requested_sdr_sweep(NULL, NULL, TRUE);
}
/* Existing-slice attachment requires an exact name and matching serial. */
typedef struct {
   rrconn_t *client;
   const char *serial;
} SdrVisibleSlices;
static bool admin_sdr_visible_slice(const struct rr_server_sdr_config *c, bool online, bool connected, void *user) {
   SdrVisibleSlices *listing = user;
   if (strcmp(c->serial, listing->serial)) {
      return false;
   }
   char canonical[64], tune[32];
   g_snprintf(canonical, sizeof(canonical), strstr(c->name, ".slice") ? "%s" : "%s.slice0", c->name);
   g_snprintf(tune, sizeof(tune), "%u", c->tune_hz);
   dict *row = dict_new();
   if (row) {
      dict_add(row, "serial", c->serial);
      dict_add(row, "slice", canonical);
      dict_add(row, "frequency", tune);
      char center[32];
      g_snprintf(center, sizeof(center), "%u", c->center_hz);
      dict_add(row, "center", center);
      char room[32] = {0};
      const gboolean occupied = rrserver_media_sdr_room(canonical, room, sizeof(room)) &&
                                 requested_sdr_has_listener(room, NULL);
      dict_add(row, "occupied", occupied ? "true" : "false");
      dict_add(row, "mode", c->mode);
      dict_add(row, "online", online ? "true" : "false");
      dict_add(row, "connected", connected ? "true" : "false");
      rrserver_sdr_send(listing->client, "cluster-sdr-slices", "row", row);
      dict_free(row);
   }
   return false;
}
static void admin_sdr_list_slices(rrconn_t *client, dict *request) {
   if (!admin_actor_has_sdr_priv(client, "owner|admin|superadmin|websdr.connect|websdr.admin")) {
      ws_send_error(client, "websdr.connect privilege required");
      return;
   }
   const char *serial = dict_get(request, "sdr.data", "");
   if (!serial || !*serial || strlen(serial) > 128) {
      ws_send_error(client, "Invalid USB SDR serial");
      return;
   }
   dict *header = dict_new();
   if (!header) {
      return;
   }
   dict_add(header, "serial", serial);
   rrserver_sdr_send(client, "cluster-sdr-slices", "begin", header);
   SdrVisibleSlices listing = {.client = client, .serial = serial};
   rrserver_sdr_local_foreach(admin_sdr_visible_slice, &listing);
   rrserver_sdr_send(client, "cluster-sdr-slices", "end", header);
   dict_free(header);
}
typedef struct {
   const char *serial, *requested;
   char slice[64];
} SdrReuseRequest;
static bool admin_sdr_find_slice(const struct rr_server_sdr_config *c, bool online, bool connected, void *user) {
   SdrReuseRequest *request = user;
   if (!online || !connected) return false;
   if (strcmp(c->serial, request->serial)) {
      return false;
   }
   char canonical[64];
   g_snprintf(canonical, sizeof(canonical), strstr(c->name, ".slice") ? "%s" : "%s.slice0", c->name);
   if (strcmp(canonical, request->requested)) {
      return false;
   }
   g_strlcpy(request->slice, canonical, sizeof(request->slice));
   return true;
}
/* Client-requested RX slice. Never expose the owner-only configure
 * operation: this allocates a fresh slot on an enumerated physical dongle,
 * sharing its existing center and leaving all other listeners untouched. */
static void admin_sdr_request_slice(rrconn_t *client, dict *request) {
   if (!admin_actor_has_sdr_priv(client, "owner|admin|superadmin|websdr.connect|websdr.admin")) {
      Log(LOG_WARN, "sdr.access", "Cluster SDR allocation denied: user=%s source=%s reason=websdr.connect-grant",
          client && client->chatname[0] ? client->chatname : "(none)", client ? rrserver_relay_client_server(client) : "(none)");
      dict *denied = dict_new();
      if (denied) {
         dict_add(denied, "message", "websdr.connect privilege required");
         rrserver_sdr_send(client, "cluster-sdr-slice", "error", denied);
         dict_free(denied);
      }
      return;
   }
   const char *data = dict_get(request, "sdr.data", "");
   GKeyFile *file = g_key_file_new();
   gboolean parsed = data && strlen(data) <= 2048 && g_key_file_load_from_data(file, data, -1, G_KEY_FILE_NONE, NULL);
   gchar *serial = parsed ? g_key_file_get_string(file, "sdr", "serial", NULL) : NULL;
   gchar *frequency = parsed ? g_key_file_get_string(file, "sdr", "frequency", NULL) : NULL;
   gchar *mode = parsed ? g_key_file_get_string(file, "sdr", "mode", NULL) : NULL;
   gchar *requested = parsed ? g_key_file_get_string(file, "sdr", "slice", NULL) : NULL;
   gboolean reuse = parsed && g_key_file_get_boolean(file, "sdr", "reuse", NULL);
   long long hz = 0;
   gboolean valid = serial && *serial && frequency && admin_sdr_number(frequency, 1000000, UINT32_MAX - 1000000u, &hz) && mode &&
                    (!strcmp(mode, "AM") || !strcmp(mode, "NFM"));
   char slice[64] = {0}, error[256] = {0};
   gboolean allocated = false;
   if (valid && reuse) {
      SdrReuseRequest request = {.serial = serial, .requested = requested};
      if (requested && *requested && strlen(requested) < sizeof(request.slice)) {
         rrserver_sdr_local_foreach(admin_sdr_find_slice, &request);
      }
      if (*request.slice) {
         g_strlcpy(slice, request.slice, sizeof(slice));
         allocated = true;
      } else {
         g_strlcpy(error, "Select an online, tuned slice belonging to this USB receiver", sizeof(error));
      }
   } else if (valid) {
      allocated = rrserver_sdr_local_request_slice(serial, (uint32_t)hz, mode, slice, sizeof(slice), error, sizeof(error));
   }
   if (valid && allocated) {
      char room[32] = {0};
      if (rrserver_media_sdr_room(slice, room, sizeof(room)) && db_room_ensure(masterdb, room, false, 0, "server") && ws_client_join_room(client, room)) {
         /* Reserve the creator's room membership before responding. On a
          * linked cluster, the routed JOIN can otherwise overtake catalog
          * propagation; its later JOIN remains idempotent and emits the
          * normal JOIN/media subscription confirmation. */

         /* Publish the just-created signed room before returning its JOIN
          * address; the relay already knows how to proxy RX media. */
         if (!reuse) {
            rr_relay_refresh_catalog();
         }
         dict *reply = dict_new();
         if (reply) {
            dict_add(reply, "slice", slice);
            dict_add(reply, "room", room);
            dict_add(reply, "serial", serial);
            dict_add(reply, "created", reuse ? "false" : "true");
            rrserver_sdr_send(client, "cluster-sdr-slice", "allocated", reply);
            dict_free(reply);
         }
         if (!reuse) {
            if (!requested_sdr_slices) {
               requested_sdr_slices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            }
            RequestedSdrSlice *lease = g_new0(RequestedSdrSlice, 1);
            lease->creator = client;
            lease->created_at = g_get_monotonic_time();
            g_strlcpy(lease->name, slice, sizeof(lease->name));
            g_strlcpy(lease->room, room, sizeof(lease->room));
            g_hash_table_replace(requested_sdr_slices, g_strdup(slice), lease);
         }
         db_add_audit_event(masterdb, client->chatname, "sdr.slice.request", slice);
      } else {
         /* A created but unusable receiver must not leak a worker slot. */
         if (!reuse) {
            /* The configuration API expects the bare owner name for slice0. */
            char remove_name[64];
            g_strlcpy(remove_name, slice, sizeof(remove_name));
            char *suffix = strstr(remove_name, ".slice0");
            if (suffix && !suffix[7]) {
               *suffix = 0;
            }
            rrserver_sdr_local_remove(remove_name);
            if (*room) {
               (void)db_room_delete(masterdb, room, "server", true, false);
            }
         }
         g_strlcpy(error, "Allocated SDR slice room unavailable or JOIN not authorized", sizeof(error));
         valid = FALSE;
      }
   } else {
      valid = FALSE;
   }
   if (!valid) {
      Log(LOG_WARN, "sdr.access", "Cluster SDR allocation failed: user=%s serial=%s reason=%s", client && client->chatname[0] ? client->chatname : "(none)",
          serial ? serial : "(none)", *error ? error : "Invalid slice request");
      dict *reply = dict_new();
      if (reply) {
         dict_add(reply, "message", *error ? error : "Invalid slice request");
         rrserver_sdr_send(client, "cluster-sdr-slice", "error", reply);
         dict_free(reply);
      }
   }
   g_free(serial);
   g_free(frequency);
   g_free(mode);
   g_free(requested);
   g_key_file_unref(file);
}
static void admin_sdr_configure(rrconn_t *client, dict *request) {
   if (!admin_actor_has_priv(client, "owner|superadmin")) {
      ws_send_error(client, "Owner privilege required to configure SDR workers");
      return;
   }
   const char *data = dict_get(request, "sdr.data", "");
   if (!data || !*data || strlen(data) > 2048) {
      ws_send_error(client, "Invalid SDR configuration payload");
      return;
   }
   GKeyFile *file = g_key_file_new();
   gboolean valid = g_key_file_load_from_data(file, data, -1, G_KEY_FILE_NONE, NULL);
   gchar *name = valid ? g_key_file_get_string(file, "sdr", "name", NULL) : NULL;
   gchar *serial = valid ? g_key_file_get_string(file, "sdr", "serial", NULL) : NULL;
   gchar *center = valid ? g_key_file_get_string(file, "sdr", "center_hz", NULL) : NULL;
   gchar *tune = valid ? g_key_file_get_string(file, "sdr", "tune_hz", NULL) : NULL;
   gchar *mode = valid ? g_key_file_get_string(file, "sdr", "mode", NULL) : NULL;
   gchar *ppm = valid ? g_key_file_get_string(file, "sdr", "ppm", NULL) : NULL;
   gchar *gain = valid ? g_key_file_get_string(file, "sdr", "gain", NULL) : NULL;
   struct rr_server_sdr_config c = {0};
   long long hz = 0, tuned = 0, correction = 0, amplification = 0;
   valid = valid && name && strlen(name) < sizeof(c.name) && serial && strlen(serial) < sizeof(c.serial) && mode && strlen(mode) < sizeof(c.mode) &&
           admin_sdr_number(center, 1000000, UINT32_MAX - 1000000u, &hz) && admin_sdr_number(tune, 1000000, UINT32_MAX, &tuned) &&
           admin_sdr_number(ppm, -1000, 1000, &correction) && admin_sdr_number(gain, -1, 1000, &amplification);
   if (valid) {
      g_strlcpy(c.name, name, sizeof(c.name));
      g_strlcpy(c.serial, serial, sizeof(c.serial));
      g_strlcpy(c.mode, mode, sizeof(c.mode));
      c.center_hz = (uint32_t)hz;
      c.tune_hz = (uint32_t)tuned;
      c.ppm = (int)correction;
      c.gain_tenths = (int)amplification;
      char err[160] = {0};
      if (!rrserver_sdr_local_configure(&c, err, sizeof(err))) {
         ws_send_error(client, "Cannot configure RTL-SDR: %s", err);
      } else {
         dict *reply = dict_new();
         if (reply) {
            dict_add(reply, "name", c.name);
            /* Send the authoritative room only to the client which
             * configured this slice. JOIN remains a normal, authorized
             * client request; nobody else gets auto-subscribed. */
            char slice_name[64], room[32];
            g_snprintf(slice_name, sizeof(slice_name), strstr(c.name, ".slice") ? "%s" : "%s.slice0", c.name);
            if (rrserver_media_sdr_room(slice_name, room, sizeof(room))) {
               dict_add(reply, "room", room);
            }
            dict_add(reply, "worker", "starting");
            dict_add(reply, "persistent", cfg_get_bool("core.dynamic-config", true) ? "true" : "false");
            rrserver_sdr_send(client, "server-sdr-config", "saved", reply);
            dict_free(reply);
         }
         db_add_audit_event(masterdb, client->chatname, "sdr.local.configure", c.name);
      }
   } else {
      ws_send_error(client, "Invalid SDR alias, USB serial, frequency or gain");
   }
   g_free(name);
   g_free(serial);
   g_free(center);
   g_free(tune);
   g_free(mode);
   g_free(ppm);
   g_free(gain);
   g_key_file_unref(file);
}
typedef struct {
   rrconn_t *client;
   unsigned sent;
} rr_sdr_catalog_reply_t;
static bool rrserver_sdr_catalog_row(const rrserver_sdr_device_t *device, void *userdata) {
   rr_sdr_catalog_reply_t *reply = userdata;
   dict *row = dict_new();
   if (!row) {
      return false;
   }
   char index[24];
   g_snprintf(index, sizeof(index), "%u", device->index);
   dict_add(row, "index", index);
   dict_add(row, "serial", device->serial);
   dict_add(row, "manufacturer", device->manufacturer);
   dict_add(row, "product", device->product);
   if (rrserver_sdr_send(reply->client, "server-sdr-devices", "device", row)) {
      reply->sent++;
   }
   dict_free(row);
   return false;
}
/* Bound SQL parameters only: free-form request messages never become SQL. */
/* Privileged SDR hardware operations are not chat/admin commands. */
static void rrserver_sdr_command(rrconn_t *client, dict *request, const char *action) {
   if (!strcmp(action, "slices-list")) {
      admin_sdr_list_slices(client, request);
      return;
   }
   if (!strcmp(action, "request-slice")) {
      admin_sdr_request_slice(client, request);
      return;
   }
   if (!strcmp(action, "remove")) {
      if (!admin_actor_has_priv(client, "owner|superadmin")) {
         ws_send_error(client, "Owner privilege required to remove SDR workers");
         return;
      }
      const char *name = dict_get(request, "sdr.data", "");
      if (!name || !rrserver_sdr_local_remove(name)) {
         ws_send_error(client, "Cannot remove local SDR receiver %s", name ? name : "");
      } else {
         dict *reply = dict_new();
         if (reply) {
            dict_add(reply, "name", name);
            rrserver_sdr_send(client, "server-sdr-config", "removed", reply);
            dict_free(reply);
         }
         db_add_audit_event(masterdb, client->chatname, "sdr.local.remove", name);
      }
      return;
   }
   if (!strcmp(action, "tune")) {
      admin_sdr_tune(client, request);
      return;
   }
   if (!strcmp(action, "configure")) {
      admin_sdr_configure(client, request);
      return;
   }
   if (!strcmp(action, "config-list")) {
      if (!admin_actor_has_priv(client, "admin|owner|superadmin")) {
         ws_send_error(client, "SDR configuration inventory requires admin privilege");
         return;
      }
      rrserver_sdr_send(client, "server-sdr-config", "begin", NULL);
      rrserver_sdr_local_foreach(admin_sdr_describe, client);
      rrserver_sdr_send(client, "server-sdr-config", "end", NULL);
      return;
   }
   if (!strcmp(action, "devices-list") || !strcmp(action, "devices-rescan")) {
      if (!admin_actor_has_priv(client, "admin|owner|superadmin")) {
         rrserver_sdr_discovery_error(client, "admin/owner/superadmin privilege required");
         return;
      }
      char error[256] = {0};
      if (!strcmp(action, "devices-rescan")) {
         if (!rrserver_sdr_local_devices_rescan(error, sizeof(error))) {
            rrserver_sdr_discovery_error(client, error);
            return;
         }
         rr_relay_catalog_dirty = true;
      }
      /* Do not re-enumerate hardware on Add: both this chooser and the
       * signed mesh use the exact same cached, server-owned USB catalog. */
      if (!rrserver_sdr_local_devices_foreach(NULL, NULL, error, sizeof(error))) {
         rrserver_sdr_discovery_error(client, error);
         return;
      }
      rr_sdr_catalog_reply_t reply = {.client = client};
      rrserver_sdr_send(client, "server-sdr-devices", "begin", NULL);
      rrserver_sdr_local_devices_foreach(rrserver_sdr_catalog_row, &reply, NULL, 0);
      dict *last = dict_new();
      if (last) {
         dict_add_uint(last, "count", reply.sent);
         rrserver_sdr_send(client, "server-sdr-devices", "end", last);
         dict_free(last);
      }
      return;
   }
   ws_send_error(client, "Unsupported SDR operation");
}
static void rrserver_sdr_request(const char *event, const void *data, size_t length, rrconn_t *client, void *user) {
   (void)event;
   (void)user;
   if (!client || length != sizeof(rr_server_io_t)) {
      return;
   }
   rr_server_io_t *io = (rr_server_io_t *)data;
   if (io->handled || strcmp(dict_get(io->message, "msg.type", ""), "sdr")) {
      return;
   }
   /* Do not consume a request destined for a linked hardware owner,
    * regardless of event listener registration order. */
   const char *owner = dict_get(io->message, "sdr.owner", "");
   const char *room = dict_get(io->message, "sdr.room", "");
   if (*owner && !rr_relay_local_owner(owner)) {
      return;
   }
   if (!*owner && *room) {
      struct catalog *catalog = rr_relay_room_catalog(room);
      if (catalog && !rr_relay_local_owner(catalog->owner)) {
         return;
      }
   }
   const char *action = dict_get(io->message, "sdr.cmd", "");
   if (strcmp(action, "devices-list") && strcmp(action, "devices-rescan") && strcmp(action, "config-list") && strcmp(action, "configure") &&
       strcmp(action, "tune") && strcmp(action, "remove") && strcmp(action, "request-slice") && strcmp(action, "slices-list")) {
      ws_send_error(client, "Unsupported SDR operation");
      io->handled = io->result = true;
      return;
   }
   io->handled = io->result = true;
   if (!client->authenticated || !client->user) {
      ws_send_error(client, "SDR administration requires authentication");
      return;
   }
   rrserver_sdr_command(client, io->message, action);
}

static gboolean admin_lifecycle_scheduled;
static gboolean admin_lifecycle_finish(gpointer arg) {
   restarting = GPOINTER_TO_INT(arg) != 0;
   dying = true;
   return G_SOURCE_REMOVE;
}

static void admin_access_requests(rrconn_t *client, dict *request) {
   const char *action = dict_get(request, "admin.action", "");
   if (!strcmp(action, "rig-backend-stage")) {
      admin_backend_stage(client, request);
      return;
   }
   if (!strcmp(action, "pipeline-inventory")) {
      /* The read-only worker list is visible to every authenticated client.
       * Starting, stopping or reconfiguring any pipeline remains privileged. */
      fwdsp_worker_stats_t workers[128];
      size_t count = fwdsp_stats_snapshot(workers, G_N_ELEMENTS(workers));
      for (size_t i = 0; i < MIN(count, G_N_ELEMENTS(workers)); i++) {
         dict *row = dict_new();
         if (!row) {
            break;
         }
         char number[40];
         dict_add(row, "name", workers[i].name);
         g_snprintf(number, sizeof(number), "%d", workers[i].pid);
         dict_add(row, "pid", number);
         g_snprintf(number, sizeof(number), "%" G_GUINT64_FORMAT, (guint64)workers[i].counters.input_bytes);
         dict_add(row, "input_bytes", number);
         g_snprintf(number, sizeof(number), "%" G_GUINT64_FORMAT, (guint64)workers[i].counters.output_bytes);
         dict_add(row, "output_bytes", number);
         g_snprintf(number, sizeof(number), "%" G_GUINT64_FORMAT, (guint64)workers[i].counters.errors);
         dict_add(row, "errors", number);
         g_snprintf(number, sizeof(number), "%" G_GUINT64_FORMAT, (guint64)workers[i].counters.warnings);
         dict_add(row, "warnings", number);
         rrserver_admin_send(client, "server-pipelines", "row", row);
         dict_free(row);
      }
      dict *end = dict_new();
      if (end) {
         char number[40];
         g_snprintf(number, sizeof(number), "%zu", count);
         dict_add(end, "count", number);
         rrserver_admin_send(client, "server-pipelines", "end", end);
         dict_free(end);
      }
      return;
   }
   if (!strcmp(action, "routing-get") || !strcmp(action, "routing-put") || !strcmp(action, "audio-routing-get") || !strcmp(action, "audio-routing-put")) {
      admin_routing_config(client, request, action);
      return;
   }

   if (!masterdb) {
      ws_send_error(client, "Access request database unavailable");

      return;
   }

   if (!strcmp(action, "access-request-submit")) {
      const char *kind = dict_get(request, "request.kind", "");
      const char *uuid = dict_get(request, "request.uuid", "");
      const char *reason = dict_get(request, "request.reason", "");

      if ((!strcmp(kind, "rig") || !strcmp(kind, "room")) && rr_object_uuid_valid(uuid) && strlen(reason) > 0 && strlen(reason) <= 2048) {
         gboolean ok = sqlite3_exec(masterdb, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
         sqlite3_stmt *st = NULL;
         sqlite3_int64 request_id = 0;

         if (ok) {
            ok = sqlite3_prepare_v2(masterdb,
                                    "SELECT id FROM access_requests WHERE subject_user=?1 COLLATE NOCASE AND subject_host='' AND status='pending' LIMIT 1", -1,
                                    &st, NULL) == SQLITE_OK;

            if (ok) {
               sqlite3_bind_text(st, 1, client->chatname, -1, SQLITE_TRANSIENT);
               int rc = sqlite3_step(st);

               if (rc == SQLITE_ROW) {
                  request_id = sqlite3_column_int64(st, 0);
               } else if (rc != SQLITE_DONE) {
                  ok = FALSE;
               }
            }
            sqlite3_finalize(st);
            st = NULL;
         }

         if (ok) {
            const char *sql = request_id ? "UPDATE access_requests SET reason=substr(reason || char(10) || "
                                           "?1,1,8192),created_at=unixepoch(),resource_kind=?2,resource_uuid=?3 WHERE id=?4"
                                         : "INSERT INTO access_requests(reason,resource_kind,resource_uuid,subject_user,subject_host) VALUES(?1,?2,?3,?4,'')";
            ok = sqlite3_prepare_v2(masterdb, sql, -1, &st, NULL) == SQLITE_OK;

            if (ok) {
               sqlite3_bind_text(st, 1, reason, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 2, kind, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 3, uuid, -1, SQLITE_TRANSIENT);

               if (request_id) {
                  sqlite3_bind_int64(st, 4, request_id);
               } else {
                  sqlite3_bind_text(st, 4, client->chatname, -1, SQLITE_TRANSIENT);
               }
               ok = sqlite3_step(st) == SQLITE_DONE;

               if (ok && !request_id) {
                  request_id = sqlite3_last_insert_rowid(masterdb);
               }
            }
            sqlite3_finalize(st);
            st = NULL;
         }

         if (ok) {
            ok = sqlite3_prepare_v2(masterdb, "INSERT OR IGNORE INTO access_request_targets(request_id,resource_kind,resource_uuid) VALUES(?1,?2,?3)", -1, &st,
                                    NULL) == SQLITE_OK;

            if (ok) {
               sqlite3_bind_int64(st, 1, request_id);
               sqlite3_bind_text(st, 2, kind, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 3, uuid, -1, SQLITE_TRANSIENT);
               ok = sqlite3_step(st) == SQLITE_DONE;
            }
            sqlite3_finalize(st);
         }

         if (ok) {
            char *detail = g_strdup_printf("request=%lld target=%s:%s requeued", (long long)request_id, kind, uuid);
            ok = detail && db_add_audit_event(masterdb, client->chatname, "access.request", detail);
            g_free(detail);
         }

         if (ok) {
            ok = sqlite3_exec(masterdb, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
         }

         if (!ok) {
            sqlite3_exec(masterdb, "ROLLBACK", NULL, NULL, NULL);
         }

         if (ok) {
            rrserver_admin_send(client, "access-requests", "submitted", NULL);
         } else {
            ws_send_error(client, "Unable to save request");
         }
      } else {
         ws_send_error(client, "Request requires rig/room UUID and 1-2048 characters");
      }

      return;
   }

   if (!admin_actor_has_priv(client, "admin|owner")) {
      ws_send_error(client, "Admin or owner required to review access requests");

      return;
   }

   if (!strcmp(action, "access-request-list")) {
      rrserver_admin_send(client, "access-requests", "begin", NULL);
      sqlite3_stmt *st = NULL;
      const char *sql = "SELECT id,subject_user,subject_host,resource_kind,COALESCE((SELECT group_concat(t.resource_kind || ':' || t.resource_uuid, ', ') FROM "
                        "access_request_targets t WHERE t.request_id=access_requests.id),resource_kind || ':' || "
                        "resource_uuid),reason,status,created_at,COALESCE(reviewed_by,'') FROM access_requests ORDER BY (status='pending') DESC,created_at "
                        "ASC,id ASC LIMIT 500";

      if (sqlite3_prepare_v2(masterdb, sql, -1, &st, NULL) == SQLITE_OK) {
         while (sqlite3_step(st) == SQLITE_ROW) {
            dict *row = dict_new();

            if (!row) {
               break;
            }
            const char *keys[] = {"id", "subject_user", "subject_host", "resource_kind", "resource_uuid", "reason", "status", "created_at", "reviewed_by"};

            for (int i = 0; i < 9; i++) {
               const char *v = (const char *)sqlite3_column_text(st, i);
               dict_add(row, keys[i], v ? v : "");
            }

            rrserver_admin_send(client, "access-requests", "row", row);
            dict_free(row);
         }
      }
      sqlite3_finalize(st);
      rrserver_admin_send(client, "access-requests", "end", NULL);

      return;
   }

   if (!strcmp(action, "access-request-review")) {
      const char *id = dict_get(request, "request.id", "");
      const char *decision = dict_get(request, "request.decision", "");
      const char *selected = dict_get(request, "request.grants", "");
      gboolean remote = dict_get_bool(request, "request.remote", false);

      if (!admin_actor_has_priv(client, "owner") || (strcmp(decision, "denied") && strcmp(decision, "granted"))) {
         ws_send_error(client, "Owner privilege and valid decision required");

         return;
      }
      char *end = NULL;
      errno = 0;
      sqlite3_int64 number = strtoll(id, &end, 10);

      if (errno || !*id || *end || number <= 0 || strlen(selected) > 2048) {
         ws_send_error(client, "Invalid access review");

         return;
      }

      if (!strcmp(decision, "granted") && !*selected) {
         ws_send_error(client, "Select at least one privilege or group");

         return;
      }

      /* Lock the request before loading it; all inserts and status changes commit together, never leaving a partially approved request. */
      if (sqlite3_exec(masterdb, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
         ws_send_error(client, "Unable to begin access review");

         return;
      }
      gboolean ok = FALSE;
      sqlite3_stmt *st = NULL;
      char *subject = NULL, *host = NULL, *kind = NULL, *uuid = NULL;

      if (sqlite3_prepare_v2(masterdb, "SELECT subject_user,subject_host,resource_kind,resource_uuid FROM access_requests WHERE id=?1 AND status='pending'", -1,
                             &st, NULL) == SQLITE_OK) {
         sqlite3_bind_int64(st, 1, number);

         if (sqlite3_step(st) == SQLITE_ROW) {
            subject = g_strdup((const char *)sqlite3_column_text(st, 0));
            host = g_strdup((const char *)sqlite3_column_text(st, 1));
            kind = g_strdup((const char *)sqlite3_column_text(st, 2));
            uuid = g_strdup((const char *)sqlite3_column_text(st, 3));
            ok = subject && *subject && host && kind && uuid;
         }
      }
      sqlite3_finalize(st);

      if (ok && !strcmp(decision, "granted")) {
         gchar **tokens = g_strsplit(selected, ",", -1);
         unsigned count = 0;

         for (unsigned i = 0; tokens[i] && ok; i++) {
            const char *token = tokens[i];

            if (!*token || strlen(token) > 128 || strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-@") != strlen(token) ||
                (token[0] == '@' && !token[1]) || ++count > 32) {
               ok = FALSE;
               break;
            }
            const gboolean group = token[0] == '@';
            const char *sql =
               group ? "INSERT INTO privilege_set_assignments(set_id,subject_user,subject_host,resource_kind,resource_uuid,assigned_by,remote_allowed) "
                       "SELECT id,?2,?3,?4,?5,?6,?7 FROM privilege_sets WHERE name=?1 "
                       "ON CONFLICT(set_id,subject_user,subject_host,resource_kind,resource_uuid) "
                       "DO UPDATE SET remote_allowed=excluded.remote_allowed,assigned_by=excluded.assigned_by"
                     : "INSERT INTO resource_privileges(subject_user,subject_host,resource_kind,resource_uuid,privilege,effect,granted_by,remote_allowed) "
                       "SELECT ?1,?2,t.resource_kind,t.resource_uuid,?5,'allow',?6,?7 FROM access_request_targets t WHERE t.request_id=?8 "
                       "ON CONFLICT(subject_user,subject_host,resource_kind,resource_uuid,privilege) "
                       "DO UPDATE SET effect='allow',remote_allowed=excluded.remote_allowed,granted_by=excluded.granted_by";
            st = NULL;
            ok = sqlite3_prepare_v2(masterdb, sql, -1, &st, NULL) == SQLITE_OK;

            if (ok) {
               sqlite3_bind_text(st, 1, group ? token + 1 : subject, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 2, group ? subject : host, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 3, group ? host : kind, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 4, group ? kind : uuid, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 5, group ? uuid : token, -1, SQLITE_TRANSIENT);
               sqlite3_bind_text(st, 6, client->chatname, -1, SQLITE_TRANSIENT);
               sqlite3_bind_int(st, 7, remote ? 1 : 0);
               sqlite3_bind_int64(st, 8, number);
               ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(masterdb) > 0;
            }
            sqlite3_finalize(st);
         }

         g_strfreev(tokens);

         if (!count) {
            ok = FALSE;
         }
      }

      if (ok) {
         st = NULL;
         ok = sqlite3_prepare_v2(masterdb, "UPDATE access_requests SET status=?1,reviewed_at=unixepoch(),reviewed_by=?2 WHERE id=?3 AND status='pending'", -1,
                                 &st, NULL) == SQLITE_OK;

         if (ok) {
            sqlite3_bind_text(st, 1, decision, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, client->chatname, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, number);
            ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(masterdb) == 1;
         }
         sqlite3_finalize(st);
      }

      if (ok) {
         char *who = host && *host ? g_strdup_printf("%s@%s", subject, host) : g_strdup(subject);
         char *detail = g_strdup_printf("request=%s decision=%s subject=%s resource=%s:%s remote=%s grants=%s", id, decision, who ? who : "", kind ? kind : "",
                                        uuid ? uuid : "", remote ? "yes" : "no", !strcmp(decision, "granted") ? selected : "(none)");
         ok =
            detail && db_add_audit_event(masterdb, client->chatname, !strcmp(decision, "granted") ? "access.request.granted" : "access.request.denied", detail);
         g_free(detail);
         g_free(who);
      }

      if (ok) {
         ok = sqlite3_exec(masterdb, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
      }

      if (!ok) {
         sqlite3_exec(masterdb, "ROLLBACK", NULL, NULL, NULL);
      }
      g_free(subject);
      g_free(host);
      g_free(kind);
      g_free(uuid);

      if (ok) {
         rrserver_admin_send(client, "access-requests", "updated", NULL);
      } else {
         ws_send_error(client, "Access review failed; no grants or status changes saved");
      }
   }
}

#endif
/* Handle account/room actions or paginate an allowlisted database view. */
#if defined(RR_HAVE_RUSTYSCRIPT) && defined(USE_SQLITE)
typedef struct {
   rrconn_t *client;
   unsigned count;
} rrserver_script_listing_t;
static void script_admin_row(const char *name, bool loaded, void *user) {
   rrserver_script_listing_t *listing = user;
   dict *row = dict_new();
   if (!row) {
      return;
   }
   dict_add(row, "name", name);
   dict_add_bool(row, "loaded", loaded);
   rrserver_admin_send(listing->client, "scripts", "row", row);
   dict_free(row);
   listing->count++;
}
static void handle_script_admin(rrconn_t *client, dict *request, const char *action) {
   if (!admin_actor_has_priv(client, "admin|owner")) {
      ws_send_error(client, "Admin privilege required for script management");
      return;
   }
   if (!rrserver_script_host) {
      ws_send_error(client, "RustyScript is not enabled on this server");
      return;
   }
   const char *name = dict_get(request, "admin.target", "");
   const char *op = action + 7; /* strip script- prefix */
   if (!strcmp(op, "list")) {
      rrserver_script_listing_t listing = {.client = client};
      rrserver_admin_send(client, "scripts", "begin", NULL);
      rrscript_host_list(rrserver_script_host, script_admin_row, &listing);
      dict *row = dict_new();
      if (row) {
         dict_add_uint(row, "count", listing.count);
         rrserver_admin_send(client, "scripts", "end", row);
         dict_free(row);
      }
      return;
   }
   if (!*name) {
      ws_send_error(client, "Script filename required");
      return;
   }
   char *error = NULL;
   bool ok = false;
   if (!strcmp(op, "load")) {
      ok = rrscript_host_load(rrserver_script_host, name, &error);
   } else if (!strcmp(op, "unload")) {
      ok = rrscript_host_unload(rrserver_script_host, name, &error);
   } else if (!strcmp(op, "reload")) {
      ok = rrscript_host_reload(rrserver_script_host, name, &error);
   } else {
      ws_send_error(client, "Unknown script management action");
      return;
   }
   dict *row = dict_new();
   if (row) {
      dict_add(row, "name", name);
      dict_add(row, "message", ok ? op : (error ? error : "Script operation failed"));
      rrserver_admin_send(client, "scripts", ok ? "success" : "error", row);
      dict_free(row);
   }
   if (!ok) {
      ws_send_error(client, "Script %s failed: %s", op, error ? error : "unknown error");
   }
   g_free(error);
}
#endif

#ifdef USE_SQLITE
/* Server Routing v1 stores a revisioned, validated graph configuration.
 * The configuration is intentionally INERT: no script, audio patch or PTT
 * output is applied by receiving, editing or saving a workspace snapshot. */
typedef struct {
   rrconn_t *client;
   bool configuration_only;
} rr_server_rig_catalog_t;
static bool rr_server_audio_send_port(rrconn_t *client, const rr_audio_route_port_descriptor_t *port) {
   if (!client || !port || !port->block_id) {
      return false;
   }
   dict *row = dict_new();
   if (!row) {
      return false;
   }
   dict_add(row, "block", port->block_id);
   dict_add(row, "kind", port->kind);
   dict_add(row, "port", port->pin_id);
   dict_add(row, "unit", port->unit);
   dict_add(row, "signal", port->signal == RR_AUDIO_ROUTE_PORT_PCM ? "pcm" : port->signal == RR_AUDIO_ROUTE_PORT_BOOLEAN ? "boolean" : "number");
   dict_add(row, "direction", port->output ? "out" : "in");
   char count[16];
   g_snprintf(count, sizeof(count), "%u", port->multiplicity);
   dict_add(row, "multiplicity", count);
   dict_add(row, "valid", "false");
   char pcm_clock[16];
   g_snprintf(pcm_clock, sizeof(pcm_clock), "%u", port->rate_hz);
   dict_add(row, "rate_hz", pcm_clock);
   rrserver_admin_send(client, "server-audio-routing", "port", row);
   dict_free(row);
   return true;
}
typedef struct {
   rrconn_t *client;
   const char *rig_id, *rig_alias;
} rr_server_audio_modem_catalog_t;
static bool admin_sdr_pcm_describe(const struct rr_server_sdr_config *config, bool online, bool connected, void *userdata) {
   rr_server_audio_modem_catalog_t *ctx = userdata;
   if (!ctx) {
      return false;
   }
   char name[96], block_id[128];
   g_snprintf(name, sizeof(name), strstr(config->name, ".slice") ? "%s" : "%s.slice0", config->name);
   g_strlcpy(block_id, name, sizeof(block_id));
   dict *row = dict_new();
   if (!row) {
      return true;
   }
   dict_add(row, "id", block_id);
   dict_add(row, "name", name);
   dict_add(row, "rig_uuid", "");
   dict_add(row, "kind", "sdr-source");
   char number[32];
   g_snprintf(number, sizeof(number), "%u", config->center_hz);
   dict_add(row, "center_hz", number);
   g_snprintf(number, sizeof(number), "%u", config->tune_hz);
   dict_add(row, "tune_hz", number);
   dict_add(row, "mode", config->mode);
   dict_add(row, "online", online ? "true" : "false");
   dict_add(row, "pcm_output_available", connected ? "true" : "false");
   dict_add(row, "ptt_authorized", "false");
   rrserver_admin_send(ctx->client, "server-audio-routing", "modem", row);
   dict_free(row);
   return false;
}
static void rr_server_script_audio_catalog(const rrscript_audio_port_message_t *port, void *userdata) {
   rr_server_audio_modem_catalog_t *ctx = userdata;
   if (!ctx || !port || port->direction != 'O' || (port->rate != 16000 && port->rate != 44100 && port->rate != 48000) || !g_str_has_prefix(port->id, "rrs.")) {
      return;
   }
   dict *row = dict_new();
   if (!row) {
      return;
   }
   dict_add(row, "id", port->id);
   dict_add(row, "name", port->id);
   dict_add(row, "rig_uuid", ctx->rig_id);
   dict_add(row, "kind", "audio-processor");
   dict_add(row, "online", "true");
   dict_add(row, "pcm_output_available", "true");
   dict_add(row, "modem_hq_rate_hz", "0");
   char rate_text[16];
   g_snprintf(rate_text, sizeof(rate_text), "%u", port->rate);
   dict_add(row, "script_pcm_rate_hz", rate_text);
   dict_add(row, "modem_aprs", "false");
   bool network = false, playback = false;
   rrserver_audio_routing_script_status(ctx->rig_id, port->id, &network, &playback);
   dict_add(row, "pcm_network_route_active", network ? "true" : "false");
   dict_add(row, "pcm_playback_route_active", playback ? "true" : "false");
   dict_add(row, "ptt_authorized", "false");
   rrserver_admin_send(ctx->client, "server-audio-routing", "modem", row);
   dict_free(row);
   rr_audio_route_port_descriptor_t descriptor;
   if (rr_audio_route_pcm_endpoint_port(port->id, port->rate, true, &descriptor)) {
      rr_server_audio_send_port(ctx->client, &descriptor);
   }
}
static bool rr_server_audio_modem_describe(const char *name, const char *rig_alias, bool online, bool has_pcm_output, void *userdata) {
   rr_server_audio_modem_catalog_t *ctx = userdata;
   if (!ctx || !name || !rig_alias || g_strcmp0(ctx->rig_alias, rig_alias)) {
      return false;
   }
   char block_id[128];
   g_snprintf(block_id, sizeof(block_id), "modem.%s", name);
   dict *row = dict_new();
   if (!row) {
      return true;
   }
   dict_add(row, "id", block_id);
   dict_add(row, "name", name);
   dict_add(row, "rig_uuid", ctx->rig_id);
   dict_add(row, "kind", "audio-processor");
   dict_add(row, "online", online ? "true" : "false");
   dict_add(row, "pcm_output_available", has_pcm_output ? "true" : "false");
   unsigned hq_rate = rrserver_serial_modem_hq_rate(name);
   char rate_text[16];
   g_snprintf(rate_text, sizeof(rate_text), "%u", hq_rate);
   dict_add(row, "modem_hq_rate_hz", rate_text);
   bool aprs = rrserver_serial_modem_is_aprs(name);
   dict_add(row, "modem_aprs", aprs ? "true" : "false");
   rr_audio_route_matrix_t plan;
   const bool planned = rrserver_audio_routing_plan_modem(ctx->rig_id, name, &plan);
   const bool network = planned && rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_TRANSPORT);
   const bool playback = planned && rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_PLAYBACK);
   dict_add(row, "pcm_network_route_active", online && has_pcm_output && network ? "true" : "false");
   dict_add(row, "pcm_playback_route_active", online && has_pcm_output && playback ? "true" : "false");
   /* A PCM audio output is not permission to key or feed rig TX. */
   dict_add(row, "ptt_authorized", "false");
   rrserver_admin_send(ctx->client, "server-audio-routing", "modem", row);
   dict_free(row);
   for (unsigned output = 0; output < 2; output++) {
      rr_audio_route_port_descriptor_t port;
      if (rr_audio_route_pcm_endpoint_port(block_id, 16000, output != 0, &port)) {
         rr_server_audio_send_port(ctx->client, &port);
      }
   }
   if (aprs) {
      for (unsigned output = 0; output < 2; output++) {
         rr_audio_route_port_descriptor_t port;
         if (rr_audio_route_pcm_endpoint_port(block_id, hq_rate ? hq_rate : 48000, output != 0, &port)) {
            port.pin_id = output ? "PCM_9600_OUT" : "PCM_9600_IN";
            rr_server_audio_send_port(ctx->client, &port);
         }
      }
   }
   return false;
}
static bool rr_server_audio_rig_describe(rr_server_rig_t *radio, void *userdata) {
   rr_server_rig_catalog_t *ctx = userdata;
   const char *id = rr_server_rig_id(radio);
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   if (!id || !*id || !alias) {
      return false;
   }
   char routed_source[256], routed_sink[256];
   const char *source = rrserver_audio_routing_endpoint_for_rig(id,false,routed_source,sizeof(routed_source))
                        ? routed_source : rr_rig_config_get(alias,"audio.source");
   const char *sink = rrserver_audio_routing_endpoint_for_rig(id,true,routed_sink,sizeof(routed_sink))
                      ? routed_sink : rr_rig_config_get(alias,"audio.sink");
   /* Graph-owned physical sound devices override legacy rig-local
    * source/sink=none. Those settings describe fallback fwdsp endpoints,
    * not whether the CAT/control block may expose RX/TX patchbay pins. */
   char selected_capture[256], selected_playback[256];
   const bool graph_rx = rrserver_audio_routing_device_for_rig(id, true, selected_capture, sizeof(selected_capture));
   const bool graph_tx = rrserver_audio_routing_device_for_rig(id, false, selected_playback, sizeof(selected_playback));
   bool rx = graph_rx || !source || g_ascii_strcasecmp(source, "none") != 0;
   bool tx = graph_tx || !sink || g_ascii_strcasecmp(sink, "none") != 0;
   int configured = rr_rig_config_get_int(alias, "audio.rate", cfg_get_int("audio.device-rate", 48000));
   unsigned rate = (configured == 44100 || configured == 48000) ? (unsigned)configured : 48000u;
   dict *item = dict_new();
   if (!item) {
      return true;
   }
   dict_add(item, "id", id);
   dict_add(item, "alias", alias);
   dict_add(item, "kind", "rig");
   const rr_backend_t *backend = rr_server_rig_backend(radio);
   const char *configured_backend = rr_rig_config_get(alias, "backend");
   const char *backend_type = backend && backend->type && backend->type->name ? backend->type->name : configured_backend ? configured_backend : "unknown";
   dict_add(item, "backend_type", backend_type);
   dict_add(item, "backend_id", alias);
   const bool native_yaesu = !strcmp(backend_type, "yaesu");
   const bool backend_hamlib = !strcmp(backend_type, "hamlib") || !strcmp(backend_type, "hamlib-legacy");
   const char *backend_device = rr_rig_config_get(alias, native_yaesu ? "yaesu.device" : "hamlib.device");
   const char *backend_model = rr_rig_config_get(alias, native_yaesu ? "yaesu.model" : "hamlib.model");
   const char *backend_vfos = rr_rig_config_get(alias, "vfos");
   if (!backend_vfos || !*backend_vfos) {
      backend_vfos = "A B";
   }
   dict_add(item, "backend_device", backend_device ? backend_device : "");
   dict_add(item, "backend_model", backend_model ? backend_model : "");
   char backend_baud[24];
   g_snprintf(backend_baud, sizeof(backend_baud), "%d", rr_rig_config_get_int(alias, native_yaesu ? "yaesu.baud" : "hamlib.baud", 38400));
   dict_add(item, "backend_baud", backend_baud);
   dict_add(item, "backend_vfos", backend_vfos);
   dict_add(item, "backend_tx_enabled", backend_hamlib && rr_rig_config_get_bool(alias, "hamlib.tx-enabled", false) ? "true" : "false");
   dict_add_bool(item, "backend_enabled", rr_rig_config_get_bool(alias, "enabled", true));
   dict_add(item, "rig_name", rr_rig_config_get(alias, "name") ? rr_rig_config_get(alias, "name") : alias);
   char numeric[32];
   g_snprintf(numeric, sizeof(numeric), "%d", rr_rig_config_get_int(alias, "reconnect-interval", 30));
   dict_add(item, "reconnect_interval", numeric);
   g_snprintf(numeric, sizeof(numeric), "%d", rr_rig_config_get_int(alias, "state-interval", 15));
   dict_add(item, "state_interval", numeric);
   g_snprintf(numeric, sizeof(numeric), "%d", rr_rig_config_get_int(alias, "hamlib.timeout-ms", cfg_get_int("backend.hamlib-timeout-ms", 250)));
   dict_add(item, "hamlib_timeout", numeric);
   g_snprintf(numeric, sizeof(numeric), "%d", rr_rig_config_get_int(alias, "audio.rate", cfg_get_int("audio.device-rate", 48000)));
   dict_add(item, "audio_rate", numeric);
   const char *audio_backend = rr_rig_config_get(alias, "audio.device-backend");
   dict_add(item, "audio_backend", audio_backend ? audio_backend : (cfg_get("audio.device-backend") ? cfg_get("audio.device-backend") : "pulse"));
   const char *audio_mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   dict_add(item, "audio_mode", audio_mode ? audio_mode : (cfg_get("audio.pipeline-mode") ? cfg_get("audio.pipeline-mode") : "generated"));
   dict_add(item, "rx_independent", rr_rig_config_get_bool(alias, "rx-independent-tuning", false) ? "true" : "false");
   dict_add(item, "audio_per_vfo", rr_rig_config_get_bool(alias, "audio.per-vfo", false) ? "true" : "false");
   /* Report the effective device associations so all client renderers
    * agree on which backend owns which physical capture/playback source. */
   char graph_capture[256], graph_playback[256];
   const char *capture_device =
      rrserver_audio_routing_device_for_rig(id, true, graph_capture, sizeof(graph_capture)) ? graph_capture : rr_rig_config_get(alias, "audio.capture-device");
   const char *playback_device = rrserver_audio_routing_device_for_rig(id, false, graph_playback, sizeof(graph_playback))
                                    ? graph_playback
                                    : rr_rig_config_get(alias, "audio.playback-device");
   if (!capture_device || !*capture_device) {
      capture_device = cfg_get("audio.capture-device");
   }
   if (!playback_device || !*playback_device) {
      playback_device = cfg_get("audio.playback-device");
   }
   dict_add(item, "audio_source", source ? source : "");
   dict_add(item, "audio_sink", sink ? sink : "");
   dict_add(item, "capture_device", capture_device && *capture_device ? capture_device : "default");
   dict_add(item, "playback_device", playback_device && *playback_device ? playback_device : "default");
   dict_add(item, "rx_configured", rx ? "true" : "false");
   dict_add(item, "tx_configured", tx ? "true" : "false");
   bool physical_ready = false, physical_failed = false;
   const bool capture_present = rrserver_media_audio_rig_device_ready(id, true, &physical_ready, &physical_failed);
   dict_add(item, "capture_runtime", !capture_present ? "unwired" : physical_ready ? "ready" : physical_failed ? "failed" : "opening");
   const bool playback_present = rrserver_media_audio_rig_device_ready(id, false, &physical_ready, &physical_failed);
   dict_add(item, "playback_runtime", !playback_present ? "unwired" : physical_ready ? "ready" : physical_failed ? "failed" : "opening");
   char rate_text[16];
   g_snprintf(rate_text, sizeof(rate_text), "%u", rate);
   dict_add(item, "device_rate_hz", rate_text);
   const char *mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   if (!mode) {
      mode = cfg_get("audio.pipeline-mode");
   }
   dict_add(item, "device_backend", mode && !g_ascii_strcasecmp(mode, "generated") ? "pulse" : "configured");
   rrserver_admin_send(ctx->client, ctx->configuration_only ? "server-config-catalog" : "server-audio-routing", "rig", item);
   dict_free(item);
   if (ctx->configuration_only) {
      return false;
   }
   rr_server_audio_modem_catalog_t modems = {.client = ctx->client, .rig_id = id, .rig_alias = alias};
   rrserver_serial_modem_pcm_foreach(rr_server_audio_modem_describe, &modems);
   rrscript_audio_foreach(rr_server_script_audio_catalog, &modems);
   /* The same unbounded device-selection inventory as rrclient.
    * Distinguish selected devices from live endpoints: at present only
    * the per-rig primary device workers are attached to the server HQ
    * buses. Secondary selections are advertised without claiming audio
    * is flowing until the server graph can connect their ports. */
   const char *captures = rr_rig_config_get(alias, "audio.capture-devices");
   const char *playbacks = rr_rig_config_get(alias, "audio.playback-devices");
   if (!captures) {
      captures = cfg_get("audio.capture-devices");
   }
   if (!playbacks) {
      playbacks = cfg_get("audio.playback-devices");
   }
   const char *primary_capture = rr_rig_config_get(alias, "audio.capture-device");
   const char *primary_playback = rr_rig_config_get(alias, "audio.playback-device");
   if (!primary_capture) {
      primary_capture = cfg_get("audio.capture-device");
   }
   if (!primary_playback) {
      primary_playback = cfg_get("audio.playback-device");
   }
   GPtrArray *devices = rr_audio_route_devices_collect(captures, playbacks, primary_capture, primary_playback);
   if (devices) {
      for (guint i = 0; i < devices->len; i++) {
         const rr_audio_route_device_selection_t *dev = g_ptr_array_index(devices, i);
         dict *device_row = dict_new();
         if (!device_row) {
            continue;
         }
         char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, dev->name, -1);
         char device_id[128];
         g_snprintf(device_id, sizeof(device_id), "%s.%s.%.16s", dev->capture ? "src" : "sink", alias, hash ? hash : "");
         g_free(hash);
         dict_add(device_row, "id", device_id);
         dict_add(device_row, "rig_uuid", id);
         dict_add(device_row, "name", dev->name);
         dict_add(device_row, "direction", dev->capture ? "capture" : "playback");
         dict_add(device_row, "primary", dev->primary ? "true" : "false");
         /* Primary designation is a compatibility identity, NOT proof
          * a physical worker is currently open or flowing PCM. */
         rrserver_admin_send(ctx->client, "server-audio-routing", "selected-device", device_row);
         dict_free(device_row);
      }
      g_ptr_array_unref(devices);
   }
   /* Rig is a control block. Legacy RX/TX PCM capability pins remain
    * available through the old model API, but are not patchbay connections. */
   for (unsigned i = 0; i < rr_audio_route_rig_control_port_count(); i++) {
      rr_audio_route_port_descriptor_t port;
      if (rr_audio_route_rig_port_at_rate(id, i, rx, tx, rate, &port) && !rr_server_audio_send_port(ctx->client, &port)) {
         return true;
      }
   }
   /* The client already represents the negotiated codec chain as
    * tx.transport. Publish one duplex endpoint for the server too.
    * fwdsp remains the only encoder/decoder worker and subscription owner. */
   char transport_id[128];
   if (rr_audio_route_transport_id(id, transport_id, sizeof(transport_id))) {
      for (unsigned output = 0; output < 2; output++) {
         rr_audio_route_port_descriptor_t port;
         if (rr_audio_route_transport_port_at(transport_id, output != 0, &port) && !rr_server_audio_send_port(ctx->client, &port)) {
            return true;
         }
      }
   }
   /* Generic device nodes are separate from rig identity and controls.
    * A device can later be rebound without changing the rig's UUID. */
   for (unsigned device = 0; device < 2; device++) {
      const bool capture = device == 0;
      if (!(capture ? rx : tx)) {
         continue;
      }
      char device_id[128];
      rr_audio_route_port_descriptor_t port;
      if (rr_audio_route_device_id(id, capture, device_id, sizeof(device_id)) && rr_audio_route_device_port_at(device_id, capture, rate, &port) &&
          !rr_server_audio_send_port(ctx->client, &port)) {
         return true;
      }
   }
   return false;
}
/* The admin WebSocket error remains for existing clients. The structured
 * rejection is additionally consumed by the GTK SrvRouting editor, so a
 * failed Apply never silently replaces the user's staged graph. */
static void admin_routing_failed(rrconn_t *client, bool audio, const char *reason) {
   if (audio) {
      /* A remote client's status line is not available in a bug report.
       * Record the same rejection on rrserver, without dumping graph data. */
      Log(LOG_WARN, "routing", "SrvRouting rejected for %s: %s",
          client->chatname, reason ? reason : "Unknown routing error");
      dict *row = dict_new();
      if (row) {
         dict_add(row, "message", reason ? reason : "Unknown routing error");
         rrserver_admin_send(client, "server-audio-routing", "rejected", row);
         dict_free(row);
      }
   }
   ws_send_error(client, "%s", reason ? reason : "Unknown routing error");
}
static void admin_routing_config(rrconn_t *client, dict *request, const char *action) {
   const gboolean audio = !strncmp(action, "audio-routing-", 14);
   const gboolean write = !strcmp(action, "routing-put") || !strcmp(action, "audio-routing-put");
   const gint64 routing_started = g_get_monotonic_time();
   if (audio)
      Log(LOG_INFO, "routing", "SrvRouting %s received from %s", action, client->chatname);
   if ((!audio || write) && !admin_actor_has_priv(client, "admin|owner|superadmin")) {
      admin_routing_failed(client, audio, "Server Routing requires administration privilege");
      return;
   }
   const char *graph_name = audio ? "audio" : "default";
   const gboolean editable = admin_actor_has_priv(client, "owner|superadmin");
   if (write && !editable) {
      admin_routing_failed(client, audio, "Only owner or superadmin may edit Server Routing");
      return;
   }
   const gboolean dynamic_config = cfg_get_bool("core.dynamic-config", true);
   sqlite3 *configdb = rr_server_config_db();
   if (!configdb || sqlite3_exec(configdb,
                                 "CREATE TABLE IF NOT EXISTS server_routing_graphs("
                                 "name TEXT PRIMARY KEY, revision INTEGER NOT NULL,"
                                 "snapshot TEXT NOT NULL, updated_by TEXT NOT NULL,"
                                 "updated_at INTEGER NOT NULL)",
                                 NULL, NULL, NULL) != SQLITE_OK) {
      admin_routing_failed(client, audio, "Server Routing database unavailable");
      return;
   }
   /* Reconcile before loading the revision: the returned snapshot and
    * compare-and-swap version must include any newly provisioned page. */
   if (audio && !write && rig.rigs && dynamic_config)
      rr_rig_registry_foreach(rig.rigs, admin_backend_graph_reconcile, NULL);
   const char *initial = audio ? rrserver_audio_routing_default() : "[control]\nversion=2\ngates=0\nwires=0\nserial=0\n";
   sqlite3_stmt *stmt = NULL;
   gint64 revision = 0;
   gchar *existing = NULL;
   if (sqlite3_prepare_v2(configdb, "SELECT revision,snapshot FROM server_routing_graphs WHERE name=?1", -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, graph_name, -1, SQLITE_STATIC);
      if (sqlite3_step(stmt) == SQLITE_ROW) {
         revision = sqlite3_column_int64(stmt, 0);
         const char *value = (const char *)sqlite3_column_text(stmt, 1);
         existing = g_strdup(value ? value : "");
      }
   }
   sqlite3_finalize(stmt);
   if (!existing) {
      g_clear_pointer(&existing, g_free);
      if (audio) {
         existing = rrserver_audio_routing_snapshot();
         if (!existing) {
            existing = g_strdup(initial);
         }
      } else {
         existing = g_strdup(initial);
      }
   }
   gboolean saved = FALSE;
   gboolean runtime_ok = TRUE;
   if (write) {
      const char *data = dict_get(request, "admin.data", "");
      const char *expect = dict_get(request, "admin.target", "");
      char *end = NULL;
      errno = 0;
      gint64 requested = g_ascii_strtoll(expect, &end, 10);
      char *validation_error = NULL;
      char audio_error[256] = {0};
      const gboolean device_change = audio && rrserver_audio_routing_devices_changed(data);
      const gboolean ptt_change = audio && rrserver_audio_routing_ptt_changed(data);
      if (!*expect || !end || *end || errno == ERANGE || requested != revision) {
         admin_routing_failed(client, audio, "Server Routing revision changed; refresh before saving");
      } else if (ptt_change && whos_talking()) {
         admin_routing_failed(client, audio, "PTT control wiring cannot change while a transmitter is active");
      } else if (device_change && whos_talking()) {
         admin_routing_failed(client, audio, "Audio device changes are blocked during an active transmission");
      } else if (audio && !cfg_get_bool("audio.routing.use-engine", true) && (device_change || rrserver_audio_routing_needs_engine(data))) {
         admin_routing_failed(client, audio, "Live HQ playback routing and device selection require audio.routing.use-engine=true");
      } else if (audio ? !rrserver_audio_routing_document_validate(data, audio_error, sizeof(audio_error))
                       : !rr_control_graph_text_validate(data, &validation_error)) {
         char *reason = g_strdup_printf("Server Routing validation failed: %s",
                       audio ? (audio_error[0] ? audio_error : "invalid audio graph") : (validation_error ? validation_error : "invalid graph"));
         admin_routing_failed(client, audio, reason);
         g_free(reason);
      } else {
         gboolean ok = sqlite3_exec(configdb, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
         sqlite3_stmt *put = NULL;
         if (ok && sqlite3_prepare_v2(configdb,
                                      "INSERT INTO server_routing_graphs(name,revision,snapshot,updated_by,updated_at)"
                                      " VALUES(?5,?1,?2,?3,strftime('%s','now'))"
                                      " ON CONFLICT(name) DO UPDATE SET revision=excluded.revision,"
                                      "snapshot=excluded.snapshot,updated_by=excluded.updated_by,"
                                      "updated_at=excluded.updated_at WHERE revision=?4",
                                      -1, &put, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(put, 1, revision + 1);
            sqlite3_bind_text(put, 2, data, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(put, 3, client->chatname, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(put, 4, revision);
            sqlite3_bind_text(put, 5, graph_name, -1, SQLITE_STATIC);
            ok = sqlite3_step(put) == SQLITE_DONE && sqlite3_changes(configdb) == 1;
         } else {
            ok = FALSE;
         }
         sqlite3_finalize(put);
         /* Stage runtime activation before committing the revision. A failed
          * physical reload must leave the previous persistent graph intact.
          * Save a live snapshot separately: the running graph may contain
          * migrated nodes not yet represented by the older DB text. */
         char *previous_live = ok && audio ? rrserver_audio_routing_snapshot() : NULL;
         bool applied_new = false;
         if (ok && audio) {
            const gint64 apply_start = g_get_monotonic_time();
            applied_new = rrserver_audio_routing_apply(data);
            runtime_ok = applied_new;
            Log(runtime_ok ? LOG_INFO : LOG_WARN, "routing",
                "SrvRouting staged graph apply duration=%" G_GINT64_FORMAT "ms success=%d",
                (g_get_monotonic_time() - apply_start) / 1000, runtime_ok);
            if (runtime_ok && device_change) {
               const gint64 reload_start = g_get_monotonic_time();
               runtime_ok = rrserver_media_audio_reload_devices();
               Log(runtime_ok ? LOG_INFO : LOG_WARN, "routing",
                   "SrvRouting staged device reload duration=%" G_GINT64_FORMAT "ms success=%d",
                   (g_get_monotonic_time() - reload_start) / 1000, runtime_ok);
            }
         }
         const bool committed = ok && runtime_ok &&
            sqlite3_exec(configdb, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
         if (!committed) {
            sqlite3_exec(configdb, "ROLLBACK", NULL, NULL, NULL);
            if (audio && applied_new) {
               const char *previous = previous_live ? previous_live : existing;
               const bool restored = rrserver_audio_routing_apply(previous);
               const bool restored_pcm = !device_change || (restored && rrserver_media_audio_reload_devices());
               Log(restored && restored_pcm ? LOG_INFO : LOG_CRIT, "routing",
                   "SrvRouting staged change rejected: previous live graph restore=%s PCM restore=%s; SQLite graph unchanged",
                   restored ? "ok" : "failed", restored_pcm ? "ok" : "failed");
            }
            admin_routing_failed(client, audio,
                 !ok ? "Server Routing save failed or revision conflict" :
                 !runtime_ok ? "SrvRouting live activation failed; previous graph restored, no changes saved (see routing/audio.device log)" :
                 "SrvRouting SQLite commit failed; previous graph restored");
         } else {
            saved = TRUE;
            revision++;
            g_free(existing);
            existing = g_strdup(data);
            if (audio) {
               db_add_audit_event(masterdb, client->chatname, "routing.audio.saved",
                                  "per-rig RX capture, codec and authorized talker playback graph applied; no PTT activation");
               Log(LOG_AUDIT, "routing", "Server PCM graph revision %" G_GINT64_FORMAT " activated and saved by %s",
                   revision, client->chatname);
            } else {
               db_add_audit_event(masterdb, client->chatname, "routing.graph.saved",
                                  "default graph configuration; no TX activation");
               Log(LOG_AUDIT, "routing", "Server Routing revision %" G_GINT64_FORMAT " saved by %s (inert configuration)",
                   revision, client->chatname);
            }
         }
         g_free(previous_live);
      }
      g_free(validation_error);
   }
   /* A rejected PUT is not a GET. Do not send a snapshot that would cause
    * GTK to overwrite and clear the still-unapplied local draft. */
   if (write && !saved) {
      g_free(existing);
      return;
   }
   dict *row = dict_new();
   if (row) {
      char num[32];
      g_snprintf(num, sizeof(num), "%" G_GINT64_FORMAT, revision);
      dict_add(row, "revision", num);
      dict_add_bool(row, "saved", write);
      dict_add_bool(row, "applied", !write || runtime_ok);
      if (write && !runtime_ok)
         dict_add(row, "warning", "Routing saved, but the live PCM graph or audio devices could not be activated; inspect server routing/audio.device logs");
      /* The running graph may have transparently converted old per-rig
       * physical devices into card-owned PCM routes. Show that exact live
       * graph, not the pre-migration SQLite snapshot; Save persists it. */
      char *live_audio = audio ? rrserver_audio_routing_snapshot() : NULL;
      dict_add(row, "data", live_audio ? live_audio : existing ? existing : initial);
      g_free(live_audio);
      dict_add(row, "writable", editable ? "true" : "false");
      dict_add(row, "persistent", dynamic_config ? "true" : "false");
      dict_add(row, "live", audio ? "true" : "false");
      const bool response_sent = rrserver_admin_send(client, audio ? "server-audio-routing" : "server-routing", "snapshot", row);
      if (audio)
         Log(response_sent ? LOG_INFO : LOG_WARN, "routing",
             "SrvRouting %s snapshot revision=%" G_GINT64_FORMAT " saved=%d sent=%d elapsed=%" G_GINT64_FORMAT "ms bytes=%zu",
             action, revision, saved, response_sent, (g_get_monotonic_time() - routing_started) / 1000,
             strlen(dict_get(row, "data", "")));
      dict_free(row);
   }
   if (audio) {
      rr_server_rig_catalog_t rig_catalog = {.client = client};
      rr_rig_registry_foreach(rig.rigs, rr_server_audio_rig_describe, &rig_catalog);
      /* Independent receiver streams must be visible without a rig. */
      rr_server_audio_modem_catalog_t sdr_catalog = {.client = client};
      rrserver_sdr_local_foreach(admin_sdr_pcm_describe, &sdr_catalog);
      /* Descriptors come from the executable server model. Client frontends
       * display them but do not invent capabilities or control semantics. */
      for (unsigned i = 0; i < rrserver_audio_routing_port_count(); i++) {
         rrserver_audio_port_descriptor_t port;
         if (!rrserver_audio_routing_port_at(i, &port)) {
            continue;
         }
         dict *descriptor = dict_new();
         if (!descriptor) {
            break;
         }
         char number[48];
         dict_add(descriptor, "block", port.block_id);
         dict_add(descriptor, "kind", port.kind);
         dict_add(descriptor, "port", port.pin_id);
         dict_add(descriptor, "unit", port.unit);
         dict_add(descriptor, "signal", port.signal == RR_SRV_PORT_PCM ? "pcm" : port.signal == RR_SRV_PORT_BOOLEAN ? "boolean" : "number");
         dict_add(descriptor, "direction", port.output ? "out" : "in");
         g_snprintf(number, sizeof(number), "%u", port.multiplicity);
         dict_add(descriptor, "multiplicity", number);
         g_snprintf(number, sizeof(number), "%u", port.rate_hz);
         dict_add(descriptor, "rate_hz", number);
         dict_add(descriptor, "has_range", port.has_range ? "true" : "false");
         g_ascii_dtostr(number, sizeof(number), port.minimum);
         dict_add(descriptor, "minimum", number);
         g_ascii_dtostr(number, sizeof(number), port.maximum);
         dict_add(descriptor, "maximum", number);
         g_ascii_dtostr(number, sizeof(number), port.current);
         dict_add(descriptor, "current", number);
         dict_add(descriptor, "valid", port.current_valid ? "true" : "false");
         rrserver_admin_send(client, "server-audio-routing", "port", descriptor);
         dict_free(descriptor);
      }
      dict *end = dict_new();
      if (end) {
         rrserver_admin_send(client, "server-audio-routing", "ports-end", end);
         dict_free(end);
      }
   }
   g_free(existing);
}

/* Private, node-local setup catalog. Never publish these rows as mesh
 * relay objects: even device names and local configuration paths are
 * privileged information. Each request is independently authorized. */
typedef struct {
   unsigned count;
   bool factory_only;
} rr_setup_rig_inventory_t;
static bool admin_setup_count_rig(rr_server_rig_t *radio, void *user) {
   rr_setup_rig_inventory_t *inventory = user;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   inventory->count++;
   if (!alias || strcmp(alias, "rig0") ||
       g_strcmp0(rr_rig_config_get(alias, "backend"), "internal") ||
       g_strcmp0(rr_rig_config_get(alias, "audio.source"), "src.pink") ||
       g_strcmp0(rr_rig_config_get(alias, "audio.sink"), "sink.null")) {
      inventory->factory_only = false;
   }
   return false;
}

static bool admin_setup_catalog_allowed(rrconn_t *client) {
   return client && client->authenticated && client->user &&
      admin_actor_has_priv(client, "owner|superadmin");
}

static void admin_setup_catalog(rrconn_t *client, bool full) {
   if (!admin_setup_catalog_allowed(client)) {
      return;
   }
   rr_setup_rig_inventory_t inventory = {.factory_only = true};
   if (rig.rigs) {
      rr_rig_registry_foreach(rig.rigs, admin_setup_count_rig, &inventory);
   }
   char *snapshot = rrserver_audio_routing_snapshot();
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   bool graph_valid = snapshot && rr_audio_route_document_parse(snapshot, document, NULL, 0);
   bool persistent = cfg_get_bool("core.dynamic-config", true);
   /* A stock test rig is not a configured hardware station. Do not prompt
    * on invalid/unknown graph state or a file-managed installation. */
   bool fresh = persistent && graph_valid && inventory.factory_only &&
      inventory.count <= 1 && !document->capture_count && !document->sink_count;
   dict *status = dict_new();
   if (status) {
      dict_add_bool(status, "setup_needed", fresh);
      dict_add_bool(status, "persistent", persistent);
      dict_add_bool(status, "users_writable", !rr_relay_remote_for(client) && has_priv(client->user->uid, "owner"));
      dict_add_bool(status, "graph_valid", graph_valid);
      dict_add_uint(status, "rig_count", inventory.count);
      dict_add_uint(status, "sound_device_count", graph_valid ? document->capture_count : 0);
      dict_add_uint(status, "max_rigs", RR_AUDIO_ROUTE_MAX_RIGS);
      dict_add_uint(status, "max_sound_devices", RR_AUDIO_ROUTE_MAX_CAPTURES);
      dict_add_uint(status, "max_playback_devices", RR_AUDIO_ROUTE_MAX_SINKS);
      dict_add(status, "station", cfg_get("station.name") ? cfg_get("station.name") : "");
      dict_add(status, "schema", "1");
      rrserver_admin_send(client, "server-config-catalog", full ? "begin" : "status", status);
      dict_free(status);
   }
   if (full) {
      for (unsigned i = 0;; i++) {
         const rr_server_setup_setting_t *spec = rr_server_setup_setting_at(i);
         if (!spec) {
            break;
         }
         dict *row = dict_new();
         if (!row) {
            break;
         }
         char *saved = NULL, *active = NULL;
         bool ok = rr_server_setup_setting_read(spec, &saved, &active);
         bool available = true;
         if (spec->module) {
            available = rr_server_setup_module_installed(spec->module);
            dict_add_bool(row, "installed", available);
            dict_add_bool(row, "loaded", rr_find_loaded_module(spec->module) != NULL);
         }
         dict_add(row, "key", spec->key);
         dict_add(row, "label", spec->label);
         dict_add(row, "kind", spec->kind);
         dict_add(row, "choices", spec->choices ? spec->choices : "");
         dict_add(row, "value", saved ? saved : "");
         dict_add(row, "active", active ? active : "");
         dict_add_bool(row, "writable", ok && persistent && (available || !strcmp(saved ? saved : "", "true")));
         dict_add_bool(row, "restart_required", g_strcmp0(saved, active) != 0);
         rrserver_admin_send(client, "server-config-catalog", spec->module ? "module" : "setting", row);
         g_free(saved);
         g_free(active);
         dict_free(row);
      }
      /* Local account administration has stricter rules than general
       * setup. Do not export another site's users or credential records. */
      if (!rr_relay_remote_for(client) && has_priv(client->user->uid, "owner")) {
         for (int i = 0; i < HTTP_MAX_USERS; i++) {
            const http_user_t *u = &http_users[i];
            if (!u->name[0]) {
               continue;
            }
            dict *row = dict_new();
            if (!row) {
               break;
            }
            dict_add(row, "name", u->name);
            dict_add(row, "permissions", u->privs);
            dict_add_bool(row, "enabled", u->enabled);
            dict_add_uint(row, "maxsessions", u->max_sessions);
            dict_add_bool(row, "writable", i != client->user->uid &&
               rrserver_user_target_allowed(client->user, u, false));
            rrserver_admin_send(client, "server-config-catalog", "user", row);
            dict_free(row);
         }
      }
      if (rig.rigs) {
         rr_server_rig_catalog_t catalog = {.client = client, .configuration_only = true};
         rr_rig_registry_foreach(rig.rigs, rr_server_audio_rig_describe, &catalog);
      }
      rr_admin_audio_scan_t scan = {.client = client, .table = "server-config-catalog"};
      rr_audio_host_inventory_foreach(admin_host_audio_row, &scan);
      rr_audio_host_inventory_profiles(admin_host_audio_profile, &scan);
      if (graph_valid) {
         dict *row = dict_new();
         if (row) {
            sqlite3 *db = rr_server_config_db();
            sqlite3_stmt *stmt = NULL;
            sqlite3_int64 revision = 0;
            bool revision_valid = db && sqlite3_prepare_v2(db,
               "SELECT revision FROM server_routing_graphs WHERE name='audio'", -1, &stmt, NULL) == SQLITE_OK;
            if (revision_valid) {
               int rc = sqlite3_step(stmt);
               if (rc == SQLITE_ROW) {
                  revision = sqlite3_column_int64(stmt, 0);
               } else if (rc != SQLITE_DONE) {
                  revision_valid = false;
               }
            }
            sqlite3_finalize(stmt);
            dict_add(row, "data", snapshot);
            char rev[32];
            g_snprintf(rev, sizeof(rev), "%" G_GINT64_FORMAT, (gint64)revision);
            dict_add(row, "revision", rev);
            dict_add_bool(row, "revision_valid", revision_valid);
            rrserver_admin_send(client, "server-config-catalog", "graph", row);
            dict_free(row);
         }
      }
      rrserver_admin_send(client, "server-config-catalog", "end", NULL);
   }
   g_free(snapshot);
   g_free(document);
}

static void admin_setup_reply(rrconn_t *client, const char *action, const char *key, bool ok, const char *message) {
   dict *row = dict_new();
   if (row) {
      dict_add(row, "key", key ? key : "");
      dict_add_bool(row, "ok", ok);
      dict_add(row, "message", message);
      rrserver_admin_send(client, "server-config-catalog", action, row);
      dict_free(row);
   }
}
static void admin_setup_setting_put(rrconn_t *client, dict *request) {
   dict *fields = json2dict(dict_get(request, "admin.data", "{}"));
   const char *key = fields ? dict_get(fields, "key", "") : "";
   bool ok = admin_setup_catalog_allowed(client) && fields &&
      rr_server_setup_setting_save(key, dict_get(fields, "expected", NULL), dict_get(fields, "value", NULL));
   if (ok) {
      Log(LOG_AUDIT, "config.setup", "%s staged server setting %s for restart", client->chatname, key);
   }
   admin_setup_reply(client, "setting-result", key, ok, ok ?
      "Saved for next server start; no live change made." :
      "Setting rejected, stale, unavailable, or not writable. Reload before retrying.");
   dict_free(fields);
}

/* This endpoint intentionally shares the existing local-account hierarchy
 * and edit path, and never allows the wizard to lock its own operator out.
 * CAS protects against overwriting edits made by a second administrator. */
static void admin_setup_user_put(rrconn_t *client, dict *request, bool create) {
   dict *fields = json2dict(dict_get(request, "admin.data", "{}"));
   const char *name = fields ? dict_get(fields, "name", "") : "";
   bool allowed = admin_setup_catalog_allowed(client) && !rr_relay_remote_for(client) &&
      has_priv(client->user->uid, "owner");
   bool ok = false;
   if (allowed && fields && *name) {
      const char *privileges = dict_get(fields, "permissions", NULL);
      const char *sessions = dict_get(fields, "maxsessions", "");
      char *end = NULL;
      errno = 0;
      long n = strtol(sessions, &end, 10);
      bool valid = *sessions && !*end && !errno && n >= 1 && n <= HTTP_MAX_SESSIONS &&
         rrserver_user_privilege_list_valid(privileges, true);
      int uid = http_getuid(name);
      if (create && valid && uid < 0) {
         ok = rrserver_user_create_temp(client, name, privileges, "", "", "", (int)n);
      } else if (!create && valid && uid >= 0 && uid != client->user->uid &&
                 rrserver_user_target_allowed(client->user, &http_users[uid], false)) {
         const http_user_t *u = &http_users[uid];
         const char *enabled = dict_get(fields, "enabled", "");
         const char *old_enabled = dict_get(fields, "expected_enabled", "");
         const char *old_privileges = dict_get(fields, "expected_permissions", NULL);
         const char *old_sessions = dict_get(fields, "expected_maxsessions", "");
         char *old_end = NULL;
         errno = 0;
         long old_n = strtol(old_sessions, &old_end, 10);
         if (old_privileges && !strcmp(old_privileges, u->privs) &&
             !strcmp(old_enabled, u->enabled ? "1" : "0") &&
             *old_sessions && !*old_end && !errno && old_n == u->max_sessions &&
             (!strcmp(enabled, "0") || !strcmp(enabled, "1"))) {
            dict *edit = dict_new();
            dict *envelope = dict_new();
            if (edit && envelope) {
               if (strcmp(privileges, u->privs)) {
                  dict_add(edit, "permissions", privileges);
               }
               if (n != u->max_sessions) {
                  dict_add(edit, "maxsessions", sessions);
               }
               if (strcmp(enabled, old_enabled)) {
                  dict_add(edit, "enabled", enabled);
               }
               char *json = dict2json(edit);
               if (json) {
                  dict_add(envelope, "admin.target", name);
                  dict_add(envelope, "admin.data", json);
                  ok = admin_user_edit(client, envelope);
                  free(json);
               }
            }
            dict_free(edit);
            dict_free(envelope);
         }
      }
   }
   dict *reply = dict_new();
   if (reply) {
      dict_add(reply, "key", name);
      dict_add_bool(reply, "ok", ok);
      dict_add_bool(reply, "created", create);
      dict_add(reply, "message", ok ?
         (create ? "Account created; temporary password sent in a private server notice." : "Account saved.") :
         "Account request rejected or could not be confirmed. Reload before retrying.");
      int uid = ok ? http_getuid(name) : -1;
      if (uid >= 0) {
         const http_user_t *u = &http_users[uid];
         dict_add(reply, "name", u->name);
         dict_add(reply, "permissions", u->privs);
         dict_add_bool(reply, "enabled", u->enabled);
         dict_add_uint(reply, "maxsessions", u->max_sessions);
         dict_add_bool(reply, "writable", uid != client->user->uid);
      }
      rrserver_admin_send(client, "server-config-catalog", "user-result", reply);
      dict_free(reply);
   }
   dict_free(fields);
}

static void admin_setup_login(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)user;
   admin_setup_catalog(client, false);
}

#endif /* USE_SQLITE */

#ifdef USE_SQLITE
/* Only mapped SrvRouting viewers subscribe to runtime readback. This state
 * never belongs in the staged graph or its revision/undo history. The server
 * sends each changed state once, not 5 identical frames per second. */
typedef struct {
   gint64 next_due_us;
   guint interval_ms;
   GHashTable *last_rigs; /* UUID -> last capture/playback runtime pair */
} rr_server_live_viewer_t;
static GHashTable *rr_server_live_viewers; /* rrconn_t* -> viewer, unowned key */
static void rr_server_live_viewer_free(gpointer data) {
   rr_server_live_viewer_t *viewer = data;
   if (!viewer) return;
   g_clear_pointer(&viewer->last_rigs, g_hash_table_unref);
   g_free(viewer);
}
static void rr_server_audio_live_subscribe(rrconn_t *client, bool enabled, const char *rate_text) {
   if (!client) return;
   if (!enabled || !rate_text || !*rate_text) {
      if (rr_server_live_viewers)
         g_hash_table_remove(rr_server_live_viewers, client);
      return;
   }
   char *end = NULL;
   const double rate = g_ascii_strtod(rate_text, &end);
   if (!end || end == rate_text || *end || !isfinite(rate) || rate < .1 || rate > 5.) {
      Log(LOG_WARN, "routing", "Rejected invalid SrvRouting status rate from %s", client->chatname);
      return;
   }
   const guint interval_ms = (guint)(1000. / rate + .5);
   if (!rr_server_live_viewers)
      rr_server_live_viewers = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, rr_server_live_viewer_free);
   rr_server_live_viewer_t *viewer = g_hash_table_lookup(rr_server_live_viewers, client);
   if (!viewer) {
      viewer = g_new0(rr_server_live_viewer_t, 1);
      viewer->last_rigs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      g_hash_table_insert(rr_server_live_viewers, client, viewer);
   }
   viewer->interval_ms = interval_ms;
   viewer->next_due_us = g_get_monotonic_time();
}
typedef struct {
   rrconn_t *client;
   rr_server_live_viewer_t *viewer;
   unsigned count;
   bool failed;
} rr_server_live_status_t;
static bool rr_server_audio_rig_live_status(rr_server_rig_t *radio, void *userdata) {
   rr_server_live_status_t *ctx = userdata;
   const char *id = rr_server_rig_id(radio);
   if (!id || !*id || ++ctx->count > RR_AUDIO_ROUTE_MAX_RIGS)
      return true;
   bool capture_ready = false, capture_failed = false;
   bool playback_ready = false, playback_failed = false;
   const bool capture_present = rrserver_media_audio_rig_device_ready(id, true, &capture_ready, &capture_failed);
   const bool playback_present = rrserver_media_audio_rig_device_ready(id, false, &playback_ready, &playback_failed);
   const char *capture = !capture_present ? "unwired" : capture_ready ? "ready" : capture_failed ? "failed" : "opening";
   const char *playback = !playback_present ? "unwired" : playback_ready ? "ready" : playback_failed ? "failed" : "opening";
   char state[40];
   g_snprintf(state, sizeof(state), "%s/%s", capture, playback);
   if (!g_strcmp0(g_hash_table_lookup(ctx->viewer->last_rigs, id), state))
      return false; /* No bandwidth spent on unchanged state. */
   dict *row = dict_new();
   if (!row) {
      ctx->failed = true;
      return true;
   }
   dict_add(row, "id", id);
   dict_add(row, "capture_runtime", capture);
   dict_add(row, "playback_runtime", playback);
   const bool sent = rrserver_admin_send(ctx->client, "server-audio-routing", "status-rig", row);
   dict_free(row);
   if (!sent) {
      ctx->failed = true;
      return true;
   }
   g_hash_table_replace(ctx->viewer->last_rigs, g_strdup(id), g_strdup(state));
   return false;
}
static void rr_server_audio_live_closed(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event; (void)data; (void)user;
   if (rr_server_live_viewers && client)
      g_hash_table_remove(rr_server_live_viewers, client);
   /* Hardware inventory uses the same tab lifecycle; clear that viewer
    * too so a recycled session pointer cannot inherit its subscription. */
   if (client)
      rrserver_hardware_audio_subscribe(client, false);
}
static void rr_server_audio_live_poll(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event; (void)data; (void)client; (void)user;
   if (!rr_server_live_viewers || !g_hash_table_size(rr_server_live_viewers))
      return;
   const gint64 now_us = g_get_monotonic_time();
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, rr_server_live_viewers);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      rrconn_t *viewer_client = key;
      rr_server_live_viewer_t *viewer = value;
      /* Never dereference a retained pointer before checking the active
       * connection list. Session-close also removes it eagerly. */
      bool connected = false;
      for (rrconn_t *peer = http_client_list; peer; peer = peer->next)
         if (peer == viewer_client) { connected = true; break; }
      if (!connected || !viewer_client->authenticated || !viewer_client->is_ws) {
         g_hash_table_iter_remove(&iter);
         continue;
      }
      if (now_us < viewer->next_due_us)
         continue;
      viewer->next_due_us = now_us + (gint64)viewer->interval_ms * 1000;
      rr_server_live_status_t state = {.client = viewer_client, .viewer = viewer};
      if (rig.rigs)
         rr_rig_registry_foreach(rig.rigs, rr_server_audio_rig_live_status, &state);
      if (state.failed) {
         Log(LOG_WARN, "routing", "Stopping SrvRouting runtime status for %s: delivery failed", viewer_client->chatname);
         g_hash_table_iter_remove(&iter);
      }
   }
}
#endif

/* Delete is a privileged rig operation, never a generic block delete.
 * Validate the current revision before touching backend configuration, then
 * persist the graph and retirement marker together in one SQLite transaction.
 * The marker also hides aliases configured in rig.instances after restart. */
static void admin_rig_delete(rrconn_t *client, dict *request) {
   const char *uuid = dict_get(request, "admin.target", "");
   const char *expected = dict_get(request, "admin.data", "");
   rr_server_rig_t *radio = rig.rigs ? rr_rig_registry_find_uuid(rig.rigs, uuid) : NULL;
   const char *alias = radio ? rr_rig_registry_alias(rig.rigs, radio) : NULL;
   char saved_alias[64];
   g_strlcpy(saved_alias, alias ? alias : "", sizeof(saved_alias));
   alias = saved_alias;
   if (!admin_actor_has_priv(client, "owner|superadmin") ||
       !cfg_get_bool("core.dynamic-config", true) || !radio || !alias ||
       whos_talking() || !*expected) {
      admin_backend_stage_failed(client, !radio ? "Rig no longer exists" :
          whos_talking() ? "Cannot delete a rig while any transmitter is active" :
          "Rig deletion requires owner privileges and dynamic configuration");
      return;
   }
   char *end = NULL;
   errno = 0;
   gint64 requested = g_ascii_strtoll(expected, &end, 10);
   if (errno || !end || *end) {
      admin_backend_stage_failed(client, "Invalid routing revision for rig deletion");
      return;
   }
   sqlite3 *db = rr_server_config_db();
   sqlite3_stmt *stmt = NULL;
   gint64 revision = 0;
   bool ok = db && sqlite3_prepare_v2(db,
       "SELECT revision FROM server_routing_graphs WHERE name='audio'",
       -1, &stmt, NULL) == SQLITE_OK;
   if (ok) {
      ok = sqlite3_step(stmt) == SQLITE_ROW;
      if (ok) {
         revision = sqlite3_column_int64(stmt, 0);
      }
   }
   sqlite3_finalize(stmt);
   if (!ok || requested != revision) {
      admin_backend_stage_failed(client, "Routing revision changed; refresh before deleting rig");
      return;
   }
   char *old = rrserver_audio_routing_snapshot();
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   ok = old && doc && rr_audio_route_document_parse(old, doc, NULL, 0) &&
        rr_audio_route_document_remove_rig(doc, uuid, alias);
   char *next = ok ? rr_audio_route_document_format(doc) : NULL;
   if (!next || !rrserver_audio_routing_document_validate(next, NULL, 0)) {
      admin_backend_stage_failed(client, "Unable to remove dependent rig routing safely");
      g_free(old);
      g_free(doc);
      g_free(next);
      return;
   }
   ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
   stmt = NULL;
   if (ok) {
      ok = sqlite3_prepare_v2(db,
         "UPDATE server_routing_graphs SET revision=?1,snapshot=?2,"
         "updated_by=?3,updated_at=strftime('%s','now')"
         " WHERE name='audio' AND revision=?4", -1, &stmt, NULL) == SQLITE_OK;
   }
   if (ok) {
      sqlite3_bind_int64(stmt, 1, revision + 1);
      sqlite3_bind_text(stmt, 2, next, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 3, client->chatname, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(stmt, 4, revision);
      ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1;
   }
   sqlite3_finalize(stmt);
   stmt = NULL;
   if (ok) {
      ok = sqlite3_prepare_v2(db,
          "DELETE FROM server_rig_backend_settings WHERE alias=?1",
          -1, &stmt, NULL) == SQLITE_OK;
   }
   if (ok) {
      sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);
   stmt = NULL;
   if (ok) {
      ok = sqlite3_prepare_v2(db,
         "INSERT INTO server_rig_backend_settings(alias,key,value)"
         " VALUES(?1,'deleted','true')", -1, &stmt, NULL) == SQLITE_OK;
   }
   if (ok) {
      sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);
   if (ok) {
      ok = sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
      admin_backend_stage_failed(client, "Rig deletion transaction failed; configuration unchanged");
   } else {
      bool applied = rrserver_audio_routing_apply(next);
      /* A failed graph reload must not skip backend retirement. */
      bool backend_retired = rr_backend_remove_rig_live(alias);
      bool retired = applied && backend_retired;
      if (!retired) {
         Log(LOG_CRIT, "admin.backend",
             "Rig %s persisted deleted; live cleanup incomplete (graph=%d backend=%d); restart rrserver",
             alias, applied, backend_retired);
      }
      dict *row = dict_new();
      if (row) {
         dict_add(row, "alias", alias);
         dict_add(row, "id", uuid);
         dict_add_ulong(row, "revision", (unsigned long)(revision + 1));
         dict_add_bool(row, "live", retired);
         dict_add_bool(row, "restart_required", !retired);
         rrserver_admin_send(client, "server-audio-routing", "rig-deleted", row);
         dict_free(row);
      }
      Log(LOG_AUDIT, "admin.backend", "Rig %s deleted by %s persisted=1 live=%d", alias, client->chatname, retired);
      event_emit("inventory.changed", NULL, NULL);
   }
   g_free(next);
   g_free(doc);
   g_free(old);
}
static void rrserver_handle_admin_cmd(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)user;

   if (!client || !client->authenticated || !client->user) {
      return;
   }
#ifdef USE_SQLITE
   dict *request = data ? json2dict(data) : NULL;

   if (!request) {
      return;
   }
   const char *action = dict_get(request, "admin.action", "");
   if (!strcmp(action, "rig-delete")) {
      admin_rig_delete(client, request);
      dict_free(request);
      return;
   }
   if (!strcmp(action, "server-config-user-put") || !strcmp(action, "server-config-user-add")) {
      admin_setup_user_put(client, request, !strcmp(action, "server-config-user-add"));
      dict_free(request);
      return;
   }
   if (!strcmp(action, "server-config-setting-put")) {
      admin_setup_setting_put(client, request);
      dict_free(request);
      return;
   }
   if (!strcmp(action, "server-config-catalog-get")) {
      if (admin_setup_catalog_allowed(client)) {
         admin_setup_catalog(client, true);
      } else {
         ws_send_error(client, "Owner or superadmin privilege required for server configuration catalog");
      }
      dict_free(request);
      return;
   }
   /* A graph editor explicitly subscribes only while its tab is mapped.
    * Authentication was checked above; subscriptions do not authorize edits
    * or transmit audio. */
   if (!strcmp(action, "audio-routing-subscribe") || !strcmp(action, "audio-routing-unsubscribe")) {
      const bool subscribing = !strcmp(action, "audio-routing-subscribe");
      rrserver_hardware_audio_subscribe(client, subscribing);
      rr_server_audio_live_subscribe(client, subscribing, dict_get(request, "admin.data", ""));
      dict_free(request);
      return;
   }
#ifdef RR_HAVE_RUSTYSCRIPT
   if (!strncmp(action, "script-", 7)) {
      handle_script_admin(client, request, action);
      dict_free(request);
      return;
   }
#endif

   if (!strcmp(action, "identity-list") || !strcmp(action, "peer-remove")) {
      if (!admin_actor_has_priv(client, "admin|owner")) {
         ws_send_error(client, "Admin or owner privilege required to manage peering");
         dict_free(request);

         return;
      }

      if (!strcmp(action, "identity-list")) {
         dict *local = dict_new();

         if (local) {
            dict_add(local, "uuid", rrserver_links_node());
            dict_add(local, "domain", cfg_get("domain"));
            dict_add(local, "site", cfg_get("station.name"));
            rrserver_admin_send(client, "identities", "begin", local);
            dict_free(local);
         }
         sqlite3_stmt *stmt = NULL;
         const char *sql = "SELECT domain,owner_uuid,catalog_pubkey,tls_spki_sha256 FROM mesh_explicit_trust ORDER BY domain,owner_uuid LIMIT 500";

         if (sqlite3_prepare_v2(masterdb, sql, -1, &stmt, NULL) == SQLITE_OK) {
            while (sqlite3_step(stmt) == SQLITE_ROW) {
               dict *row = dict_new();

               if (!row) {
                  break;
               }
               dict_add(row, "domain", (const char *)sqlite3_column_text(stmt, 0));
               dict_add(row, "uuid", (const char *)sqlite3_column_text(stmt, 1));
               dict_add(row, "catalog_key", (const char *)sqlite3_column_text(stmt, 2));
               dict_add(row, "tls_spki", (const char *)sqlite3_column_text(stmt, 3));
               rrserver_admin_send(client, "identities", "row", row);
               dict_free(row);
            }
         } else {
            ws_send_error(client, "Trust table unavailable");
         }
         sqlite3_finalize(stmt);
         rrserver_admin_send(client, "identities", "end", NULL);
      } else {
         const char *uuid = dict_get(request, "admin.target", "");
         const char *confirmation = dict_get(request, "admin.data", "");
         const char *domain = cfg_get("domain");

         if (!g_uuid_string_is_valid(uuid) || !strcmp(uuid, rrserver_links_node()) || strcmp(confirmation, uuid)) {
            ws_send_error(client, "Select a remote peer UUID and confirm it exactly");
         } else {
            sqlite3_stmt *stmt = NULL;
            bool ok = sqlite3_exec(masterdb, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
            /* Removing peering only removes dial/enrollment records. It MUST NOT change signing keys, TLS pins, trust, or catalogs. */
            const char *queries[] = {"DELETE FROM mesh_bootstrap_peers WHERE domain=?1 AND node_uuid=?2",
                                     "DELETE FROM mesh_link_endpoints WHERE domain=?1 AND node_uuid=?2"};
            unsigned removed = 0;

            for (unsigned i = 0; ok && i < G_N_ELEMENTS(queries); ++i) {
               if (sqlite3_prepare_v2(masterdb, queries[i], -1, &stmt, NULL) != SQLITE_OK) {
                  ok = sqlite3_errcode(masterdb) == SQLITE_ERROR && strstr(sqlite3_errmsg(masterdb), "no such table:") != NULL;
               } else {
                  sqlite3_bind_text(stmt, 1, domain, -1, SQLITE_TRANSIENT);
                  sqlite3_bind_text(stmt, 2, uuid, -1, SQLITE_TRANSIENT);
                  ok = sqlite3_step(stmt) == SQLITE_DONE;

                  if (ok) {
                     removed += (unsigned)sqlite3_changes(masterdb);
                  }
               }
               sqlite3_finalize(stmt);
               stmt = NULL;
            }

            if (ok && !removed) {
               ok = false;
            }

            if (ok) {
               ok = sqlite3_exec(masterdb, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
            }

            if (!ok) {
               sqlite3_exec(masterdb, "ROLLBACK", NULL, NULL, NULL);
               ws_send_error(client, "Peering removal failed or peer is unknown");
            } else {
               char *detail = g_strdup_printf("uuid=%s domain=%s rows=%u", uuid, domain, removed);

               if (detail) {
                  db_add_audit_event(masterdb, client->chatname, "mesh.peering.removed", detail);
                  g_free(detail);
               }
               Log(LOG_AUDIT, "mesh.peering", "%s removed peering for %s without revoking identity trust", client->chatname, uuid);
               ws_send_notice(client, "Removed peering configuration for %s; keys and trust retained.", uuid);
               rrserver_admin_send(client, "identities", "updated", NULL);
            }
         }
      }
      dict_free(request);

      return;
   }

   /* SrvRouting rig Enable/Disable: an owner-only persisted setting.
    * An accepted request is not proof of a successful worker transition. */
   if (!strcmp(action, "rig-enabled-set")) {
      const char *alias = dict_get(request, "admin.target", "");
      const char *setting = dict_get(request, "admin.data", "");
      rr_server_rig_t *radio = rig.rigs ? rr_rig_registry_find_alias(rig.rigs, alias) : NULL;
      sqlite3 *db = rr_server_config_db();
      if (!admin_actor_has_priv(client, "owner|superadmin") || !radio ||
          (strcmp(setting, "true") && strcmp(setting, "false")) || !db) {
         admin_backend_stage_failed(client, "Rig enable/disable denied (permissions, unknown rig or invalid state)");
      } else if (whos_talking()) {
         admin_backend_stage_failed(client, "Release PTT before changing rig enabled state");
      } else if (sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS server_rig_backend_settings("
                              "alias TEXT NOT NULL,key TEXT NOT NULL,value TEXT NOT NULL,"
                              "PRIMARY KEY(alias,key))", NULL, NULL, NULL) != SQLITE_OK) {
         admin_backend_stage_failed(client, "Cannot open rig settings database");
      } else {
         sqlite3_stmt *stmt = NULL;
         bool saved = sqlite3_prepare_v2(db,
            "INSERT INTO server_rig_backend_settings(alias,key,value) VALUES(?1,'enabled',?2)"
            " ON CONFLICT(alias,key) DO UPDATE SET value=excluded.value",
            -1, &stmt, NULL) == SQLITE_OK;
         if (saved) {
            sqlite3_bind_text(stmt, 1, alias, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, setting, -1, SQLITE_TRANSIENT);
            saved = sqlite3_step(stmt) == SQLITE_DONE;
         }
         sqlite3_finalize(stmt);
         if (!saved) {
            admin_backend_stage_failed(client, "Cannot persist rig enabled setting");
         } else {
            /* Full per-rig reload is required. The isolated Hamlib worker
             * shortcut assumes an already running worker and cannot disable
             * a backend. It also preserves the graph's existing identities. */
            rr_server_rig_t *target = rr_rig_registry_find_alias(rig.rigs, alias);
            const bool enabling = !strcmp(setting, "true");
            if (!enabling && target) rrserver_media_audio_detach_rig(target);
            bool ready = rr_backend_reconfigure_rig_live(alias);
            if (ready && enabling && target) {
               ready = rrserver_media_audio_start_rig(target);
               if (!ready) rr_rig_set_halted(target, true);
            }
            Log(ready ? LOG_AUDIT : LOG_WARN, "admin.backend",
                "user=%s rig=%s enabled=%s worker_transition=%s", client->chatname,
                alias, setting, ready ? "ok" : "FAILED");
            dict *reply = dict_new();
            if (reply) {
               dict_add(reply, "alias", alias);
               dict_add_bool(reply, "enabled", !strcmp(setting, "true"));
               dict_add_bool(reply, "live", ready);
               if (!ready) dict_add(reply, "warning", "Saved, but backend transition failed; rig remains halted for TX safety");
               rrserver_admin_send(client, "server-audio-routing", "backend-staged", reply);
               dict_free(reply);
            }
         }
      }
      dict_free(request);
      return;
   }
   /* Explicit lifecycle requests are processed by the destination node only.
    * A remote operator needs destination-granted remote-admin and owner
    * privileges. Restart/shutdown refer to rrserver, never the host OS. */
   if (!strcmp(action, "server-manage")) {
      const char *operation = dict_get(request, "admin.data", "");
      const bool restart = !strcmp(operation, "restart");
      const bool shutdown = !strcmp(operation, "shutdown");
      if (!restart && !shutdown) {
         ws_send_error(client, "Invalid server lifecycle operation");
      } else if (admin_lifecycle_scheduled) {
         ws_send_error(client, "Server lifecycle transition already scheduled");
      } else if (!admin_actor_has_priv(client, "owner|superadmin")) {
         ws_send_error(client, "Server lifecycle requires owner or superadmin on the destination");
         Log(LOG_WARN, "admin.lifecycle", "Rejected %s request for %s", operation,
             client->chatname);
      } else {
         dict *reply = dict_new();
         if (reply) {
            dict_add(reply, "operation", operation);
            dict_add(reply, "node", rrserver_links_node());
            rrserver_admin_send(client, "server-lifecycle", "accepted", reply);
            dict_free(reply);
         }
         Log(LOG_AUDIT, "admin.lifecycle", "%s requested by %s for local node %s",
             operation, client->chatname, rrserver_links_node());
         /* Allow a relayed acknowledgement to traverse the LTE mesh before
          * shutdown. Only one transition can be scheduled. */
         admin_lifecycle_scheduled = true;
         g_timeout_add(1200, admin_lifecycle_finish,
                       GINT_TO_POINTER(restart ? 1 : 0));
      }
      dict_free(request);
      return;
   }
   /* Authenticated cluster inventory for SrvRouting. Advertised aliases are
    * display-only; destination UUIDs and validated next hops are authoritative. */
   if (!strcmp(action, "mesh-nodes-list")) {
      rrserver_admin_send(client, "server-mesh-nodes", "begin", NULL);
      for (struct catalog *node = rr_relay_catalogs; node; node = node->next) {
         if (rr_relay_local_owner(node->owner) ||
             strcmp(dict_get(node->descriptor, "object.type", ""), "node") ||
             !rrserver_links_route(node->owner)) {
            continue;
         }
         dict *row = dict_new();
         if (!row) {
            continue;
         }
         dict_add(row, "uuid", node->owner);
         dict_add(row, "alias", dict_get(node->descriptor, "object.alias", node->owner));
         dict_add(row, "via", rrserver_links_route(node->owner));
         rrserver_admin_send(client, "server-mesh-nodes", "row", row);
         dict_free(row);
      }
      rrserver_admin_send(client, "server-mesh-nodes", "end", NULL);
      dict_free(request);
      return;
   }
   /* These are distinct admin protocol actions, not /admin table queries.
    * Dispatch before the general admin gate: audio graph reads and worker
    * inventory are available to authenticated viewers; writes and legacy
    * control graphs enforce their own role checks in admin_routing_config.
    * The dispatcher owns the request and frees it exactly once. */
   if (!strncmp(action, "access-request-", 15) || !strcmp(action, "routing-get") || !strcmp(action, "routing-put") || !strcmp(action, "audio-routing-get") ||
       !strcmp(action, "audio-routing-put") || !strcmp(action, "pipeline-inventory") ||
       !strcmp(action, "rig-backend-stage")) {
      admin_access_requests(client, request);
      dict_free(request);

      return;
   }

   /* Emergency halt targets an immutable rig UUID. Never accept a client supplied user identity or route the request to an unrelated rig. */
   if (!strcmp(action, "estop-trip") || !strcmp(action, "estop-reset")) {
      bool reset = !strcmp(action, "estop-reset");
      bool permitted = admin_actor_has_priv(client, reset ? "owner|estop.reset" : "owner|admin|estop");
      const char *uuid = dict_get(request, "admin.target", "");
      rr_server_rig_t *target = rr_rig_registry_find_uuid(rig.rigs, uuid);

      if (!target && uuid[0] == '#') {
         target = rrserver_rig_for_room(uuid);
      }
      const char *rig_id = target ? rr_server_rig_id(target) : uuid;
      /* Echo the original room/UUID target in replies so the client can correlate the acknowledgment with the switch it actually operated. */
      const char *reply_target = uuid;

      if (!permitted || !target) {
         ws_send_error(client, permitted ? "Unknown local rig ID for E-STOP" : "E-STOP privilege denied");
         dict_free(request);

         return;
      }

      if (reset) {
         /* A reset must never be capable of re-enabling an unverified TX state. Prove hardware key-up while the interlock is still set. */
         rr_server_rig_t *previous = rig.ptt_rig;
         rig.ptt_rig = target;
         bool release_failed = rr_ptt_set_all_off_reason("emergency-reset-check");
         rig.ptt_rig = previous;

         if (release_failed) {
            Log(LOG_AUDIT, "estop", "Rig %s reset REFUSED: release unverified (user=%s)", rig_id, client->chatname);
            ws_send_error(client, "E-STOP reset denied: PTT release unverified for rig %s", reply_target);
         } else {
            rr_rig_set_halted(target, false);
            Log(LOG_AUDIT, "estop", "Rig %s reset by %s", rig_id, client->chatname);
            ws_send_notice(client, "Rig E-STOP reset: %s", reply_target);
         }
      } else {
         rr_rig_set_halted(target, true);
         Log(LOG_AUDIT, "estop", "Rig %s HALTED by %s; releasing all mapped PTT VFOs", rig_id, client->chatname);
         rr_server_rig_t *previous = rig.ptt_rig;
         rig.ptt_rig = target;
         bool release_failed = rr_ptt_set_all_off_reason("emergency-stop");
         rig.ptt_rig = previous;

         if (release_failed) {
            ws_send_error(client, "Rig E-STOP latched but hardware release not confirmed: %s", reply_target);
         } else {
            ws_send_notice(client, "Rig E-STOP latched: %s", reply_target);
         }
      }
      dict_free(request);

      return;
   }
   bool authorized = admin_actor_has_priv(client, "admin|owner");

   if (!authorized) {
      ws_send_error(client, "Admin privileges required (remote: remote-admin plus admin or owner grant)");
      dict_free(request);

      return;
   }
   /* Node controls are exported through one generic, typed namespace. The old /admin backlight spelling remains an alias for clients that have not yet switched
    * to /admin control display.brightness. */
   /* GPIO is always owned by rrserver, never by the remote GTK process.
    * Read-only inventory requires admin; changes require owner/superadmin.
    * Only configured line IDs are writable, never arbitrary chip paths. */
   if (g_str_has_prefix(action, "gpio-")) {
      const bool write = strcmp(action, "gpio-list") != 0 && strcmp(action,"gpio-status") != 0;
      if (write && !admin_actor_has_priv(client, "owner|superadmin")) {
         ws_send_error(client, "Owner permission required for GPIO changes");
         dict_free(request); return;
      }
      if (!strcmp(action,"gpio-status")) {
         rr_gpio_blocks_foreach(rig.hardware,admin_gpio_state_row,client);
         rrserver_admin_send(client,"server-gpio","status-end",NULL);
      } else if (!strcmp(action, "gpio-list")) {
         rrserver_admin_send(client, "server-gpio", "begin", NULL);
         unsigned sent_lines=0;
         bool truncated=false;
         for (unsigned i=0; i<64; i++) {
            rrgpio_chip_info chip;
            if (!rrgpio_host_chip(i,&chip)) {
               if (errno != ENOENT)
                  Log(LOG_WARN,"hardware.gpio","chip discovery index=%u: %s",i,strerror(errno));
               break;
            }
            dict *item=dict_new();
            dict_add(item,"path",chip.path);
            dict_add(item,"name",chip.name);
            dict_add(item,"label",chip.label);
            dict_add_int(item,"lines",chip.lines);
            rrserver_admin_send(client,"server-gpio","chip",item);
            dict_free(item);
            for (unsigned offset=0; offset<chip.lines; ++offset) {
               if (sent_lines>=1024) { truncated=true; break; }
               rrgpio_line_info line;
               if (!rrgpio_host_line(chip.path,offset,&line)) continue;
               dict *row=dict_new();
               dict_add(row,"chip",chip.path);
               dict_add_int(row,"offset",offset);
               dict_add(row,"name",line.name);
               dict_add(row,"consumer",line.consumer);
               dict_add_bool(row,"used",line.used);
               dict_add_bool(row,"active_low",line.active_low);
               rrserver_admin_send(client,"server-gpio","line",row);
               sent_lines++;
               dict_free(row);
            }
         }
         rr_gpio_blocks_foreach(rig.hardware, admin_gpio_block_row, client);
         rr_gpio_blocks_links_foreach(admin_gpio_link_row, client);
         dict *end=dict_new();
         dict_add_bool(end,"available",rrgpio_host_available());
         dict_add_bool(end,"truncated",truncated);
         rrserver_admin_send(client,"server-gpio","end",end);
         dict_free(end);
      } else if (!strcmp(action,"gpio-configure")) {
         dict *arg=json2dict(dict_get(request,"admin.data",""));
         const char *name=arg?dict_get(arg,"name",""):"";
         const char *chip=arg?dict_get(arg,"chip",""):"";
         const char *offset=arg?dict_get(arg,"offset",""):"";
         char *last=NULL;
         errno=0;
         unsigned long number=strtoul(offset,&last,10);
         bool valid=arg && *name && *chip && *offset && g_ascii_isdigit(*offset) &&
                    last && !*last && !errno && number<=UINT_MAX;
         bool ok=valid && rr_gpio_blocks_add(masterdb,rig.hardware,name,chip,dict_get(arg,"device_class","gpio"),(unsigned)number,
                         dict_get_bool(arg,"output",false),
                         dict_get_bool(arg,"active_low",false),
                         dict_get_bool(arg,"safe",false));
         if (!ok) ws_send_error(client,"GPIO configuration rejected: %s",strerror(errno));
         else {
            Log(LOG_AUDIT,"hardware.gpio","user=%s configured %s",client->chatname,name);
            rrserver_admin_send(client,"server-gpio","changed",NULL);
         }
         dict_free(arg);
      } else if (!strcmp(action,"gpio-remove")) {
         const char *name=dict_get(request,"admin.data","");
         if (!rr_gpio_blocks_remove(masterdb,rig.hardware,name))
            ws_send_error(client,"GPIO removal rejected: %s",strerror(errno));
         else {
            Log(LOG_AUDIT,"hardware.gpio","user=%s removed %s",client->chatname,name);
            rrserver_admin_send(client,"server-gpio","changed",NULL);
         }
      } else if (!strcmp(action,"gpio-move")) {
         dict *arg=json2dict(dict_get(request,"admin.data",""));
         const char *name=arg?dict_get(arg,"name",""):"";
         const char *x=arg?dict_get(arg,"x",""):"";
         const char *y=arg?dict_get(arg,"y",""):"";
         char *endx=NULL,*endy=NULL;
         double dx=g_ascii_strtod(x,&endx),dy=g_ascii_strtod(y,&endy);
         bool ok=arg && *name && *x && *y && endx && !*endx && endy && !*endy &&
                 isfinite(dx) && isfinite(dy) && rr_gpio_blocks_move(masterdb,name,dx,dy);
         if (!ok) ws_send_error(client,"GPIO block position rejected");
         else rrserver_admin_send(client,"server-gpio","changed",NULL);
         dict_free(arg);
      } else if (!strcmp(action,"gpio-connect") || !strcmp(action,"gpio-disconnect")) {
         dict *arg=json2dict(dict_get(request,"admin.data",""));
         const char *source=arg?dict_get(arg,"source",""):"";
         const char *target=arg?dict_get(arg,"target",""):"";
         const char *pin=arg?dict_get(arg,"source_pin",""):"";
         char *end=NULL;
         errno=0;
         unsigned long number=strtoul(pin,&end,10);
         bool linking=!strcmp(action,"gpio-connect");
         bool valid=arg && *source && *target &&
                    (!linking || (*pin && g_ascii_isdigit(*pin) && end && !*end &&
                                 !errno && number<=UINT_MAX));
         bool ok=valid && (linking
               ? rr_gpio_blocks_link(masterdb,source,(unsigned)number,target)
               : rr_gpio_blocks_unlink(masterdb,source,target));
         if (!ok) ws_send_error(client,"GPIO control wire rejected: %s",strerror(errno));
         else {
            Log(LOG_AUDIT,"hardware.gpio","user=%s %s GPIO %s -> %s",
                client->chatname,linking?"connected":"disconnected",source,target);
            rrserver_admin_send(client,"server-gpio","changed",NULL);
         }
         dict_free(arg);
      } else if (!strcmp(action,"gpio-set")) {
         dict *arg=json2dict(dict_get(request,"admin.data",""));
         const char *name=arg?dict_get(arg,"name",""):"";
         bool ok=arg && (dict_get_type(arg,"value")==VAL_BOOL ||
                           !strcmp(dict_get(arg,"value",""),"0") ||
                           !strcmp(dict_get(arg,"value",""),"1")) &&
                 rr_gpio_blocks_set(name,dict_get_bool(arg,"value",false));
         if (!ok) ws_send_error(client,"GPIO set rejected (unconfigured, input or busy)");
         else {
            Log(LOG_AUDIT,"hardware.gpio","user=%s queued block=%s value=%u",
                client->chatname,name,dict_get_bool(arg,"value",false));
            rrserver_admin_send(client,"server-gpio","queued",NULL);
         }
         dict_free(arg);
      } else {
         ws_send_error(client,"Unknown GPIO admin action");
      }
      dict_free(request);
      return;
   }
   const char *admin_data = dict_get(request, "admin.data", "");
   if (!strcmp(admin_data, "audio-devices") || !strcmp(action, "audio-devices-list") || !strcmp(action, "audio-devices-rescan")) {
      admin_audio_devices_list(client, !strcmp(action, "audio-devices-rescan"));
      dict_free(request);
      return;
   }
   if (!strcmp(action, "audio-card-configure")) {
      /* In file-only mode these choices are held by the RAM config DB and
       * discarded on shutdown, just like the server routing graph. */
      /* A discovered card is node-local configuration, not a stream.
       * Only owners can persist an activation/profile choice, and neither
       * discovery nor selection grants room/media access. */
      if (!admin_actor_has_priv(client, "owner|superadmin")) {
         ws_send_error(client, "Owner privilege required for audio card configuration");
      } else if (whos_talking()) {
         ws_send_error(client, "Release PTT before changing audio card configuration");
      } else {
         const char *name = dict_get(request, "admin.target", "");
         const char *setting = dict_get(request, "admin.data", "");
         const char *separator = strchr(setting, '|');
         gboolean valid = separator && separator == setting + 1 && (setting[0] == '0' || setting[0] == '1');
         if (!valid || !*name) {
            ws_send_error(client, "Invalid audio card request (name=%s, selection=%s)", *name ? "present" : "missing", valid ? "valid" : "malformed");
         } else if (!rrserver_audio_card_set(name, setting[0] == '1', separator + 1)) {
            ws_send_error(client, "Audio card configuration could not be saved; see server audio.device log");
         } else {
            /* Persisted profile selection is applied immediately on this
             * server, then affected PCM handles are rebuilt in place.
             * Never require restarting rrserver or dropping rrprotocol. */
            const bool enable=setting[0]=='1';
            const char *profile=separator+1;
            bool profile_ok=true;
            if (enable && *profile)
               profile_ok=rr_audio_host_set_profile("pulse",name,profile);
            const bool runtime_ok=profile_ok && rrserver_media_audio_reload_devices();
            if (!runtime_ok)
               Log(LOG_WARN,"audio.device",
                   "Card %s saved, but live activation failed (profile=%s, profile_ok=%d); "
                   "check endpoint logs and retry Apply Routing",name,profile,profile_ok);
            (void)rrserver_hardware_audio_refresh();
            dict *updated = dict_new();
            if (updated) {
               dict_add(updated, "name", name);
               dict_add(updated, "selected", enable ? "true" : "false");
               dict_add(updated, "profile", profile);
               dict_add(updated, "restart_required", "false");
               dict_add(updated, "applied", runtime_ok ? "true" : "false");
               rrserver_admin_send(client, "audio-devices", "configured", updated);
               dict_free(updated);
            }
            char *detail = g_strdup_printf("card=%s selected=%d profile=%s", name, enable, profile);
            if (detail) {
               db_add_audit_event(masterdb, client->chatname, "audio.card.configure", detail);
               g_free(detail);
            }
         }
      }
      dict_free(request);
      return;
   }

   if (!strcmp(action, "rig-access") || !strcmp(action, "room-access")) {
      const char *subject = dict_get(request, "admin.target", "");
      const char *mode = dict_get(request, "admin.data", "");
      const char *at = strchr(subject, '@');
      char username[HTTP_USER_LEN + 1] = {0};
      const char *host = at ? at + 1 : "";
      bool valid = (at ? (size_t)(at - subject) : strlen(subject)) <= HTTP_USER_LEN && (at ? at > subject : *subject) && strlen(host) < 128 &&
                   (!strcmp(mode, "allow") || !strcmp(mode, "revoke"));

      if (valid) {
         size_t n = at ? (size_t)(at - subject) : strlen(subject);
         memcpy(username, subject, n);

         for (const char *p = username; *p; p++) {
            if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-' && *p != '.') {
               valid = false;
            }
         }

         for (const char *p = host; *p; p++) {
            if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
               valid = false;
            }
         }
      }

      if (!admin_actor_has_priv(client, "owner") || !valid) {
         ws_send_error(client, "Owner privilege and a valid user@site are required");
      } else if (!(!strcmp(action, "rig-access") ? admin_full_rig_access(username, host, !strcmp(mode, "allow"))
                                                 : admin_all_rooms_access(username, host, !strcmp(mode, "allow")))) {
         ws_send_error(client, "Unable to update resource access assignment");
      } else {
         db_add_audit_event(masterdb, client->chatname, !strcmp(mode, "allow") ? "rig-access-grant" : "rig-access-revoke", subject);
         rrserver_admin_send(client, "assignments", "updated", NULL);
      }
      dict_free(request);

      return;
   }

   /* Key enrollment must be deliberate; never auto-trust a key presented during login. This command is only available to TLS-connected admins. */
   if (!strcmp(action, "key-add") || !strcmp(action, "key-revoke")) {
      if (!client->native_transport || !(rr_transport_capabilities(client->native_transport) & RR_TRANSPORT_TLS_AUTHENTICATED)) {
         ws_send_error(client, "Client key management requires a TLS admin connection");
      } else {
         char username[128] = {0}, key_id[97] = {0}, pubkey[65] = {0}, trailing[2] = {0};
         int parsed = sscanf(admin_data, "%127s %96s %64s %1s", username, key_id, pubkey, trailing);
         bool add = !strcmp(action, "key-add");
         bool valid = add ? parsed == 3 : parsed == 2;

         if (!valid) {
            ws_send_error(client,
                          add ? "Usage: /admin key-add <username> <key-id> <base64-ed25519-public-key>" : "Usage: /admin key-revoke <username> <key-id>");
         } else {
            bool ok = add ? db_user_key_add(masterdb, username, key_id, pubkey, "") : db_user_key_revoke(masterdb, username, key_id);

            if (!ok) {
               ws_send_error(client, "Client key update failed: invalid, duplicate, unknown or revoked key");
            } else {
               char *details = g_strdup_printf("user=%s key-id=%s", username, key_id);

               if (details) {
                  db_add_audit_event(masterdb, client->chatname, add ? "client-key-enrolled" : "client-key-revoked", details);
                  g_free(details);
               }
               ws_send_notice(client, "Client key %s for user %s (id %s)", add ? "enrolled" : "revoked", username, key_id);
            }
         }
      }
      dict_free(request);

      return;
   }

   if (!strcmp(admin_data, "subjects")) {
      if (!admin_actor_has_priv(client, "owner")) {
         ws_send_error(client, "Only owners may enumerate grant subjects");
         dict_free(request);

         return;
      }
      rrserver_admin_send(client, "subjects", "begin", NULL);

      for (int i = 0; i < HTTP_MAX_USERS; i++) {
         if (!http_users[i].name[0] || !http_users[i].enabled) {
            continue;
         }
         dict *row = dict_new();

         if (!row) {
            continue;
         }
         dict_add(row, "user", http_users[i].name);
         dict_add(row, "host", "");
         dict_add(row, "label", http_users[i].name);
         sqlite3_stmt *profile = NULL;

         if (sqlite3_prepare_v2(masterdb,
                                "SELECT COALESCE(email,''),COALESCE(real_name,''),COALESCE(phone,''),"
                                "COALESCE(permissions,'') FROM users WHERE name=?1 COLLATE NOCASE",
                                -1, &profile, NULL) == SQLITE_OK) {
            sqlite3_bind_text(profile, 1, http_users[i].name, -1, SQLITE_TRANSIENT);

            if (sqlite3_step(profile) == SQLITE_ROW) {
               const char *fields[] = {"email", "real_name", "phone", "privileges"};

               for (int field = 0; field < 4; field++) {
                  const char *value = (const char *)sqlite3_column_text(profile, field);

                  if (value) {
                     dict_add(row, fields[field], value);
                  }
               }
            }
         }
         sqlite3_finalize(profile);
         rrserver_admin_send(client, "subjects", "row", row);
         dict_free(row);
      }

      for (struct directory *entry = rr_relay_directories; entry; entry = entry->next) {
         const char *host = entry->node;

         for (struct catalog *site = rr_relay_catalogs; site; site = site->next) {
            if (!strcmp(site->owner, entry->node) && !strcmp(dict_get(site->descriptor, "object.type", ""), "node")) {
               host = dict_get(site->descriptor, "object.alias", entry->node);
               break;
            }
         }

         for (unsigned i = 0; i < dict_get_uint(entry->users, "count", 0); i++) {
            char key[64];
            snprintf(key, sizeof(key), "user.%u.name", i);
            const char *name = dict_get(entry->users, key, "");

            if (!*name || !strcmp(host, cfg_get("station.name"))) {
               continue;
            }
            dict *row = dict_new();

            if (!row) {
               continue;
            }
            char label[256];
            snprintf(label, sizeof(label), "%s@%s", name, host);
            dict_add(row, "user", name);
            dict_add(row, "host", host);
            dict_add(row, "label", label);
            snprintf(key, sizeof(key), "user.%u.email", i);
            dict_add(row, "email", dict_get(entry->users, key, ""));
            snprintf(key, sizeof(key), "user.%u.real_name", i);
            dict_add(row, "real_name", dict_get(entry->users, key, ""));
            snprintf(key, sizeof(key), "user.%u.phone", i);
            dict_add(row, "phone", dict_get(entry->users, key, ""));
            snprintf(key, sizeof(key), "user.%u.privileges", i);
            dict_add(row, "privileges", dict_get(entry->users, key, ""));
            rrserver_admin_send(client, "subjects", "row", row);
            dict_free(row);
         }
      }

      /* The directory snapshot also advertises reusable privilege names, never permission decisions. The owning server still authorizes. */
#ifdef USE_SQLITE

      if (masterdb) {
         sqlite3_stmt *groups = NULL;

         if (sqlite3_prepare_v2(masterdb, "SELECT name FROM privilege_sets ORDER BY name COLLATE NOCASE", -1, &groups, NULL) == SQLITE_OK) {
            while (sqlite3_step(groups) == SQLITE_ROW) {
               const char *name = (const char *)sqlite3_column_text(groups, 0);

               if (!name || !*name) {
                  continue;
               }
               dict *row = dict_new();

               if (!row) {
                  break;
               }
               dict_add(row, "kind", "privilege-group");
               dict_add(row, "name", name);
               rrserver_admin_send(client, "subjects", "row", row);
               dict_free(row);
            }
         }
         sqlite3_finalize(groups);
      }
#endif
      rrserver_admin_send(client, "subjects", "end", NULL);
      dict_free(request);

      return;
   }

   if (!strcmp(admin_data, "controls")) {
      rrserver_admin_send(client, "controls", "begin", NULL);
      rrserver_platform_control_foreach(admin_control_visit, client);
      rrserver_admin_send(client, "controls", "end", NULL);
      dict_free(request);

      return;
   }

   if (!strncmp(admin_data, "control ", 8)) {
      char name[64], extra[2];
      int requested = -1;
      int count = sscanf(admin_data + 8, "%63s %d %1s", name, &requested, extra);

      if ((count != 1 && count != 2) || (count == 2 && requested < 0)) {
         ws_send_error(client, "Usage: /admin control NAME [nonnegative-integer]");
         dict_free(request);

         return;
      }
      rr_platform_control_state_t state;
      bool ok = count == 1 ? rrserver_platform_control_get(name, &state) : rrserver_platform_control_set(name, requested, &state);

      if (!ok) {
         rr_platform_control_state_t available;

         if (!rrserver_platform_control_get(name, &available)) {
            ws_send_error(client, "Node control '%s' is unavailable or cannot be read on this server", name);
         } else if (count == 2 && !available.writable) {
            ws_send_error(client, "Node control '%s' is read-only (current: %d%s)", name, available.current, available.unit);
         } else if (count == 2 && (requested < available.minimum || requested > available.maximum)) {
            ws_send_error(client, "Node control '%s': value %d%s is outside %d to %d%s", name, requested, available.unit, available.minimum, available.maximum,
                          available.unit);
         } else if (count == 2 && available.step > 0 && (requested - available.minimum) % available.step) {
            ws_send_error(client, "Node control '%s': value %d%s must increase in steps of %d from %d%s", name, requested, available.unit, available.step,
                          available.minimum, available.unit);
         } else {
            ws_send_error(client, "Node control '%s': %s failed; backend rejected it or could not confirm its state", name, count == 2 ? "write" : "read");
         }
      } else {
         if (count == 2) {
            db_add_audit_event(masterdb, client->chatname, "platform.control", name);
            rrserver_objects_platform_changed(&state);
         }
         admin_control_reply(client, &state, "state");
      }
      dict_free(request);

      return;
   }

   if (admin_group_action(client, action, request)) {
      dict_free(request);

      return;
   }

   if (admin_resource_action(client, action, request)) {
      dict_free(request);

      return;
   }

   if (admin_privset_action(client, action, request)) {
      dict_free(request);

      return;
   }

   if (!strcmp(action, "session-kick") || !strcmp(action, "session-kick-all")) {
      admin_sessions_kick(client, dict_get(request, "admin.target", ""), !strcmp(action, "session-kick-all"));
      dict_free(request);

      return;
   }

   if (!strcmp(dict_get(request, "admin.data", ""), "sessions")) {
      admin_sessions_list(client);
      dict_free(request);

      return;
   }

   if (!strcmp(action, "user-edit")) {
      admin_user_edit(client, request);
      dict_free(request);

      return;
   }

   if (!strcmp(action, "room-purge-one")) {
      const char *room = dict_get(request, "admin.target", "");
      const char *confirmation = dict_get(request, "admin.data", "");
      bool exists = false, deleted = false;
      if (!room || !*room || !masterdb || !db_room_status(masterdb, room, &exists, &deleted) || !exists || !deleted) {
         ws_send_error(client, "Only an existing banned room can be permanently deleted");
         dict_free(request);
         return;
      }
      if (strcmp(confirmation, room)) {
         ws_send_error(client, "Confirm permanent deletion with the exact room name");
         dict_free(request);
         return;
      }
      bool ok = sqlite3_exec(masterdb, "SAVEPOINT room_purge_one;", NULL, NULL, NULL) == SQLITE_OK;
      const char *queries[] = {"DELETE FROM chat_log WHERE msg_dest=?1 COLLATE NOCASE;",
                               "DELETE FROM room_vfos WHERE room=?1 COLLATE NOCASE;",
                               "DELETE FROM rooms WHERE name=?1 COLLATE NOCASE AND deleted=1;"};
      for (size_t i = 0; ok && i < G_N_ELEMENTS(queries); i++) {
         sqlite3_stmt *st = NULL;
         ok = sqlite3_prepare_v2(masterdb, queries[i], -1, &st, NULL) == SQLITE_OK;
         if (ok) {
            sqlite3_bind_text(st, 1, room, -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(st) == SQLITE_DONE;
            if (ok && i == G_N_ELEMENTS(queries) - 1)
               ok = sqlite3_changes(masterdb) == 1;
         }
         sqlite3_finalize(st);
      }
      if (ok)
         ok = db_add_audit_event(masterdb, client->chatname, "room.permanently-deleted", room);
      if (ok)
         ok = sqlite3_exec(masterdb, "RELEASE room_purge_one;", NULL, NULL, NULL) == SQLITE_OK;
      if (!ok) {
         sqlite3_exec(masterdb, "ROLLBACK TO room_purge_one; RELEASE room_purge_one;", NULL, NULL, NULL);
         ws_send_error(client, "Permanent room deletion failed; no changes committed");
      } else {
         Log(LOG_AUDIT, "admin", "%s permanently deleted banned room %s", client->chatname, room);
         rrserver_admin_send(client, "rooms", "changed", NULL);
      }
      dict_free(request);
      return;
   }

   if (!strcmp(action, "room-purge-deleted")) {
      if (!masterdb || sqlite3_exec(masterdb, "SAVEPOINT admin_room_purge;", NULL, NULL, NULL) != SQLITE_OK) {
         ws_send_error(client, "Cannot begin deleted-room purge");
         dict_free(request);
         return;
      }
      const char *queries[] = {"DELETE FROM chat_log WHERE msg_dest COLLATE NOCASE IN (SELECT name FROM rooms WHERE deleted=1);",
                               "DELETE FROM room_vfos WHERE room COLLATE NOCASE IN (SELECT name FROM rooms WHERE deleted=1);",
                               "DELETE FROM rooms WHERE deleted=1;"};
      bool ok = true;
      int purged = 0;
      for (size_t i = 0; i < G_N_ELEMENTS(queries) && ok; i++) {
         ok = sqlite3_exec(masterdb, queries[i], NULL, NULL, NULL) == SQLITE_OK;
         if (ok && i == 2) {
            purged = sqlite3_changes(masterdb);
         }
      }
      if (ok) {
         char detail[64];
         g_snprintf(detail, sizeof(detail), "rooms=%d", purged);
         ok = db_add_audit_event(masterdb, client->chatname, "room.purged-deleted", detail);
      }
      if (ok) {
         ok = sqlite3_exec(masterdb, "RELEASE admin_room_purge;", NULL, NULL, NULL) == SQLITE_OK;
      }
      if (!ok) {
         Log(LOG_WARN, "admin", "Deleted-room purge failed: %s", sqlite3_errmsg(masterdb));
         sqlite3_exec(masterdb, "ROLLBACK TO admin_room_purge; RELEASE admin_room_purge;", NULL, NULL, NULL);
         ws_send_error(client, "Deleted-room purge failed; no changes committed");
      } else {
         dict *result = dict_new();
         if (result) {
            dict_add_int(result, "count", purged);
            rrserver_admin_send(client, "rooms", "purged", result);
            dict_free(result);
         }
         Log(LOG_AUDIT, "admin", "%s permanently purged %d deleted rooms", client->chatname, purged);
      }
      dict_free(request);
      return;
   }

   if (!strcmp(action, "room-remove")) {
      const char *room = dict_get(request, "admin.target", "");
      bool exists, deleted;

      if (db_room_status(masterdb, room, &exists, &deleted) && exists && !deleted) {
         dict *removal = dict_new();

         if (removal) {
            dict_add(removal, "msg.type", "admin");
            dict_add(removal, "talk.cmd", "room-removed");
            dict_add(removal, "talk.user", client->chatname);
            dict_add_ulong(removal, "msg.ts", now);
            dict_add(removal, "talk.room", room);
            dict_add(removal, "admin.action", "admin-remove");
            dict_add_bool(removal, "talk.force", false);
            dict_add_bool(removal, "talk.history", false);
            const char *token = dict_get(request, "admin.data", "");

            if (*token) {
               dict_add(removal, "talk.confirmation", token);
            }
            char *json = dict2json(removal);
            rrserver_handle_room_delete("room.delete", json, client, NULL);
            free(json);
            dict_free(removal);
         }
      } else {
         ws_send_error(client, "Room is unavailable for removal");
      }
      dict_free(request);

      return;
   }
   char input[256], table[16] = "users", cursor_text[32] = "", extra[2];
   snprintf(input, sizeof(input), "%s", dict_get(request, "admin.data", ""));
   dict_free(request);
   int argc = sscanf(input, "%15s %31s %1s", table, cursor_text, extra);
   char *end = NULL;
   errno = 0;
   long long before = cursor_text[0] ? strtoll(cursor_text, &end, 10) : 0;
   const char *sql = NULL;

   if (!strcasecmp(table, "users")) {
      strcpy(table, "users");
      sql = "SELECT rowid AS cursor,uid,name,enabled,permissions,email,maxsessions,password_set,password_expires,password_change_required FROM users WHERE "
            "(?=0 OR rowid<?) ORDER BY rowid DESC LIMIT 100";
   } else if (!strcasecmp(table, "quotas")) {
      strcpy(table, "quotas");
      sql = "SELECT u.rowid AS cursor,u.name,COALESCE(t.credits,'unset') AS tx_remaining,COALESCE(g.tx_seconds,0) AS "
            "tx_used,COALESCE(g.bandwidth_remaining,'unlimited') AS bandwidth_remaining,COALESCE(g.tx_text_bytes+g.tx_binary_bytes,0) AS "
            "bandwidth_tx_used,COALESCE(g.rx_text_bytes+g.rx_binary_bytes,0) AS bandwidth_rx_used FROM users u LEFT JOIN tx_credits t ON t.name=u.name COLLATE "
            "NOCASE LEFT JOIN user_usage g ON g.name=u.name COLLATE NOCASE WHERE (?=0 OR u.rowid<?) ORDER BY u.rowid DESC LIMIT 100";
   } else if (!strcasecmp(table, "rooms")) {
      strcpy(table, "rooms");
      sql = "SELECT rowid AS cursor,name,uuid,deleted,topic,has_vfos,vfo_mask FROM rooms WHERE (?=0 OR rowid<?) ORDER BY rowid DESC LIMIT 100";
   } else if (!strcasecmp(table, "privsets")) {
      strcpy(table, "privsets");
      sql = "SELECT s.id AS cursor,s.name,s.description,s.created_by,s.created_at,"
            "COALESCE((SELECT group_concat(CASE WHEN e.effect='deny' THEN '!' || e.privilege ELSE e.privilege END, ',') "
            "FROM privilege_set_entries e WHERE e.set_id=s.id),'') AS privileges "
            "FROM privilege_sets s WHERE (?=0 OR s.id<?) ORDER BY s.id DESC LIMIT 100";
   } else if (!strcasecmp(table, "setentries")) {
      strcpy(table, "setentries");
      sql = "SELECT e.rowid AS cursor,s.name AS set_name,e.privilege,e.effect "
            "FROM privilege_set_entries e JOIN privilege_sets s ON s.id=e.set_id "
            "WHERE (?=0 OR e.rowid<?) ORDER BY e.rowid DESC LIMIT 100";
   } else if (!strcasecmp(table, "assignments")) {
      strcpy(table, "assignments");
      sql = "SELECT a.id AS cursor,s.name AS set_name,a.subject_user,a.subject_host,"
            "a.resource_kind,a.resource_uuid,a.expires_at,a.remote_allowed FROM privilege_set_assignments a "
            "JOIN privilege_sets s ON s.id=a.set_id "
            "WHERE (?=0 OR a.id<?) ORDER BY a.id DESC LIMIT 100";
   } else if (!strcasecmp(table, "grants")) {
      strcpy(table, "grants");
      sql = "SELECT id AS cursor,subject_user,subject_host,resource_kind,"
            "resource_uuid,privilege,effect,expires_at,remote_allowed FROM resource_privileges "
            "WHERE (?=0 OR id<?) ORDER BY id DESC LIMIT 100";
   } else if (!strcasecmp(table, "groups")) {
      strcpy(table, "groups");
      /* Group rows followed by their privilege and membership children. All entries carry a group_name for stable client-side grouping. */
      sql = "SELECT cursor,group_name,entry_type,entry_name,entry_detail FROM ("
            "SELECT 1 AS cursor,name AS group_name,'group' AS entry_type,"
            "name AS entry_name,description AS entry_detail FROM user_groups "
            "UNION ALL "
            "SELECT 2 AS cursor,group_name,'privilege' AS entry_type,"
            "resource_kind || ':' || resource_name AS entry_name,"
            "privilege || ' (' || effect || ')' AS entry_detail FROM user_group_privileges "
            "UNION ALL "
            "SELECT 3 AS cursor,group_name,'member' AS entry_type,"
            "subject_user AS entry_name,subject_host AS entry_detail FROM user_group_members"
            ") WHERE (?=0 OR cursor<?) ORDER BY group_name COLLATE NOCASE,cursor,entry_name LIMIT 10000";
   } else if (!strcasecmp(table, "audit")) {
      strcpy(table, "audit");
      sql = "SELECT id AS cursor,id,timestamp,username,event_type,details,session_id FROM audit_log WHERE (?=0 OR id<?) ORDER BY id DESC LIMIT 100";
   } else if (!strcasecmp(table, "ptt")) {
      strcpy(table, "ptt");
      sql = "SELECT id AS cursor,id,server,start_time,username,vfo,frequency,mode,duration,stop_reason,recording_id,supervision_ticket,supervising_elmers FROM "
            "ptt_log WHERE (?=0 OR id<?) ORDER BY id DESC LIMIT 100";
   }

   if (argc > 2 || !sql || errno == ERANGE || before < 0 || (end && (*end || end == cursor_text))) {
      ws_send_error(client, "Usage: /admin users|rooms|quotas|audit|ptt|privsets|setentries|assignments|grants [before-id]");

      return;
   }
   sqlite3_stmt *statement = NULL;

   if (!masterdb || sqlite3_prepare_v2(masterdb, sql, -1, &statement, NULL) != SQLITE_OK) {
      Log(LOG_CRIT, "db", "Admin %s listing prepare failed: %s", table, masterdb ? sqlite3_errmsg(masterdb) : "database is not open");
      ws_send_error(client, "Database administration is unavailable; see the server database log");

      return;
   }

   if (sqlite3_bind_int64(statement, 1, before) != SQLITE_OK || sqlite3_bind_int64(statement, 2, before) != SQLITE_OK) {
      Log(LOG_CRIT, "db", "Admin %s listing bind failed: %s", table, sqlite3_errmsg(masterdb));
      sqlite3_finalize(statement);
      ws_send_error(client, "Unable to prepare database listing");

      return;
   }
   dict *metadata = dict_new();

   if (!metadata) {
      sqlite3_finalize(statement);

      return;
   }
   dict_add_bool(metadata, "append", before != 0);

   if (!rrserver_admin_send(client, table, "begin", metadata)) {
      dict_free(metadata);
      sqlite3_finalize(statement);

      return;
   }
   int result, count = 0;
   long long last = 0;
   while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
      dict *row = dict_new();

      if (!row) {
         break;
      }

      for (int col = 0; col < sqlite3_column_count(statement); col++) {
         const char *value = (const char *)sqlite3_column_text(statement, col);
         dict_add(row, sqlite3_column_name(statement, col), value ? value : "");
      }

      last = sqlite3_column_int64(statement, 0);
      bool sent = rrserver_admin_send(client, table, "row", row);
      dict_free(row);

      if (!sent) {
         break;
      }
      count++;
   }

   if (result != SQLITE_DONE && result != SQLITE_ROW) {
      Log(LOG_CRIT, "db", "Admin %s listing step failed (SQLite %d): %s", table, result, sqlite3_errmsg(masterdb));
      ws_send_error(client, "Unable to finish database listing");
   }

   if (sqlite3_finalize(statement) != SQLITE_OK) {
      Log(LOG_CRIT, "db", "Admin %s listing finalize failed: %s", table, sqlite3_errmsg(masterdb));
   }
   char next[32];
   snprintf(next, sizeof(next), "%lld", count == 100 ? last : 0);
   dict_add(metadata, "next", next);
   rrserver_admin_send(client, table, "end", metadata);
   dict_free(metadata);
#else
   (void)data;
   ws_send_error(client, "Database administration requires SQLite");
#endif
}

/* Register this domain's server-owned protocol listeners. */
void rrserver_events_admin_register(void) {
   event_on("admin.cmd", rrserver_handle_admin_cmd, NULL);
#ifdef USE_SQLITE
   event_on_binary(RR_SERVER_ROUTE_EVENT, rrserver_sdr_request, NULL);
   event_on("room.part", requested_sdr_room_part, NULL);
   event_on("protocol.session.closed", requested_sdr_closed, NULL);
   event_on("server.poll", requested_sdr_poll, NULL);
   event_on("protocol.session.closed", rr_server_audio_live_closed, NULL);
   event_on("server.poll", rr_server_audio_live_poll, NULL);
   event_on("send-cat-state", admin_setup_login, NULL);
#endif
}
