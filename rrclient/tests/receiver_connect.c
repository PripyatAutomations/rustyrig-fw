// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include <assert.h>
#include <rrclient/receiver.connect.c>
/* Directory fetch status belongs to the separate catalog fixture. */
bool receiver_directory_busy(void) {
   return false;
}

const char *receiver_directory_last_error(void) {
   return NULL;
}

const char *receiver_directory_source_url(void) {
   return "";
}

time_t now;
static rrconn_t alpha = {.is_ws = true, .authenticated = true}, beta;
static unsigned catalog_checks, upstream_checks;
/* Standalone core/test environment: all the receiver lifecycle and
 * request assertions below still run against receiver.connect.c itself. */
GMainContext *rrclient_core_context(void) {
   return g_main_context_default();
}
int rrclient_connection_state(const char *profile) {
   return profile && !strcmp(profile, "alpha") && alpha.authenticated ? 1 : 0;
}
const char *rrclient_connection_iter(unsigned index) {
   return index ? NULL : "alpha";
}
bool rrclient_room_is_joined(const char *room) {
   (void)room;
   return false;
}
bool ws_room_name_valid(const char *room) {
   return room && room[0] == '#' && room[1] != '\0';
}
bool receiver_directory_record_connection(const char *url) {
   (void)url;
   return true;
}
bool receiver_directory_import(const char *path) {
   (void)path;
   return false;
}
bool receiver_directory_set_favorite(const char *url, bool favorite) {
   (void)url;
   (void)favorite;
   return false;
}
bool receiver_directory_set_state(const char *url, const char *state, const char *reason) {
   (void)url;
   (void)state;
   (void)reason;
   return false;
}
bool rrclient_receiver_catalog_request(bool force) {
   assert(!force);
   catalog_checks++;
   return true;
}
bool receiver_directory_refresh_force(bool force) {
   (void)force;
   return false;
}
const char *receiver_directory_status(void) {
   return "";
}
char *receiver_directory_info(void) {
   return g_strdup("");
}
bool receiver_directory_refresh_due(void) {
   return true;
}
bool receiver_directory_refresh(void) {
   upstream_checks++;
   return true;
}
void rrclient_receiver_catalog_init(void) {
}

static receiver_directory_entry_t receiver = {.driver = "kiwi", .url = "http://receiver.invalid:8073/", .ext_api = 2};

static dict *sent;
static unsigned joins;
static void dispatch_immediately(event_dispatch_fn_t callback, void *arg, void *user) {
   (void)user;
   callback(arg);
}
const receiver_directory_entry_t *receiver_directory_find_url(const char *url) {
   return !strcmp(receiver.url, url) ? &receiver : NULL;
}

size_t receiver_directory_count(void) {
   return 1;
}

const receiver_directory_entry_t *receiver_directory_receiver(size_t index) {
   assert(!index);

   return &receiver;
}

bool receiver_directory_entry_accessible(const receiver_directory_entry_t *r) {
   return r && r->ext_api > 0;
}

const char *rrclient_selected_server(void) {
   return "alpha";
}

rrconn_t *rrclient_active_connection(void) {
   return &alpha;
}

const char *rrclient_connection_name(const rrconn_t *connection) {
   assert(connection == &alpha);

   return "alpha";
}

rrconn_t *rrclient_connection_find(const char *profile) {
   assert(!strcmp(profile, "alpha"));

   return &alpha;
}

void rrclient_connection_dispatch(rrconn_t *connection, void (*callback)(void *), void *data) {
   assert(connection == &alpha);
   callback(data);
}

bool ui_print(const char *room, const char *fmt, ...) {
   return true;
}

bool ws_send_dict(rrconn_t *from, rrconn_t *to, dict *message, int opcode) {
   assert(to == &alpha);
   if (!strcmp(dict_get(message, "talk.cmd", ""), "join")) {
      assert(!strcmp(dict_get(message, "talk.target", ""), "#test-rig1"));
      joins++;
      return true;
   }
   dict_free(sent);
   sent = dict_new();
   dict_merge(sent, message);

   return true;
}

bool cmd_join(int argc, char **args) {
   assert(argc == 2 && !strcmp(args[1], "#test-rig1"));
   joins++;

   return false;
}

static void reply(rrconn_t *connection, const char *request, const char *error) {
   dict *result = dict_new(), *message = dict_new();
   dict_add(result, "request", request);
   dict_add(result, "room", "#test-rig1");
   dict_add(result, "error", error);
   char *json = dict2json(result);
   dict_add(message, "msg.type", "bridge");
   dict_add(message, "bridge.cmd", "result");
   dict_add(message, "bridge.data", json);
   event_emit_dict("ws.msg.bridge", connection, message);
   free(json);
   dict_free(message);
   dict_free(result);
}

int main(void) {
   event_init();
   assert(event_domain_register("core", dispatch_immediately, NULL));
   rrclient_receiver_connect_init();
   /* An authenticated cluster forbids implicit upstream requests. The
    * standalone client retains a daily direct-fetch fallback. */
   catalog_next_check = 0;
   receiver_directory_maintenance(NULL);
   assert(catalog_checks == 1 && upstream_checks == 0);
   alpha.authenticated = false;
   catalog_next_check = 0;
   receiver_directory_maintenance(NULL);
   assert(upstream_checks == 1);
   alpha.authenticated = true;
   assert(rrclient_receiver_connect_room_ex(receiver.url, false, NULL, true));
   assert(sent && !strcmp(dict_get(sent, "msg.type", ""), "bridge"));
   assert(!strcmp(dict_get(sent, "bridge.cmd", ""), "connect"));
   assert(*dict_get(sent, "bridge.data", ""));
   assert(!rrclient_receiver_connect_room_ex(receiver.url, false, NULL, true));
   char *request = g_strdup(pending.request);
   reply(&beta, request, "");
   reply(&alpha, "stale", "");
   assert(!joins);
   reply(&alpha, request, "");
   assert(joins == 1 && pending.request);
   assert(!rrclient_receiver_is_connected(receiver.url));
   event_emit("client.room.joined", &alpha, "#test-rig1");
   assert(!pending.request && rrclient_receiver_is_connected(receiver.url));
   g_free(request);
   assert(rrclient_receiver_connect(receiver.url, true));
   reply(&alpha, pending.request, "");
   assert(joins == 1 && !pending.request);
   assert(rrclient_receiver_connect_room_ex(receiver.url, false, NULL, true));
   request = g_strdup(pending.request);
   event_emit("disconnected", &alpha, NULL);
   reply(&alpha, request, "");
   assert(joins == 1);
   g_free(request);
   assert(rrclient_receiver_connect_room_ex(receiver.url, false, NULL, true));
   reply(&alpha, pending.request, "websdr.connect required");
   assert(joins == 1);
   assert(rrclient_receiver_connect_room_ex("http://manual.invalid:8073/", false, NULL, true));
   reply(&alpha, pending.request, "");
   assert(joins == 2 && pending.request);
   event_emit("client.room.joined", &alpha, "#test-rig1");
   assert(!pending.request);
   receiver.ext_api = 0;
   assert(!rrclient_receiver_connect_room_ex(receiver.url, false, NULL, true));
   rrclient_receiver_connect_shutdown();
   event_shutdown();
   dict_free(sent);
   puts("PASS: receiver actions bind server/request, join only on success, ignore stale replies and honor API policy");
}
