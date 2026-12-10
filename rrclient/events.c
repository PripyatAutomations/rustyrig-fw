//
// rrclient/events.c: event listeners for shared protocol events from
// librrprotocol
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <rrclient/nick.color.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdbool.h>
#include <ctype.h>
#include <string.h>
#include <stdio.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librustyui/tui.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/connman.h>
#include <rrclient/files.h>
#include <rrclient/cmd.h>
#include <rrclient/userlist.h>
#include <rrclient/typing.h>
#include <rrclient/irc.whois.h>
#include <rrclient/rooms.h>
#include <rrclient/voice.h>
#include <rrclient/media.h>
#include <rrclient/ui.h>
#include <rrclient/ui.navigation.h>
#include <rrclient/vfo.h>
#include <rrclient/audio.h>
#include <rrclient/vfo.snapshot.h>
#include <rrclient/objects.h>
#include <rrclient/local.bridge.h>
#include <limits.h>
#include <rrclient/frontend.h>
#include <rrclient/supervision.h>
#include <rrclient/dcc.h>
#include <rrclient/media.direct.h>

// These belong in headers
extern void rrclient_objects_register_events(void);
extern void rrclient_irc_register_events(void);
extern void rrclient_media_register_events(void);
extern void rrclient_wsjtx_init(void);                                      // media.c
extern void rrclient_media_available(dict *d, rrconn_t *cptr);              // media.c
extern void rrclient_media_subscribed(dict *d, rrconn_t *cptr, bool unsub); // media.c
extern void rrclient_media_chan_removed(dict *d);                           // media.c
extern const char *login_user;                                              // from connman.c
extern char session_token[HTTP_TOKEN_LEN + 1];

extern int ws_connected; // in librustyaxe/tui.window.c BUT belongs in rrclient!
bool cfg_ui_bell_chat = false;
static tui_window_t *rrclient_tui_room_window(const char *room, bool create);

void rrclient_update_connection_ui(int connected) {
   ws_connected = connected;

   if (!rrclient_present_context()) {
      return;
   }
   // XXX: This should move to authenticated, so we show yellow 'til server has
   // approved us...
   const rr_frontend_ops_t *ops = frontend_ops();

   if (ops && ops->name && !strcmp(ops->name, "gtk")) {
      /* Serialized value, not a borrowed connection pointer. */
      event_emit_message(&(rr_event_message_t){.name = "client.ui.connection.state", .sender = "core", .payload = &connected, .length = sizeof(connected)});
   } else if (ops && ops->conn_button_update) {
      ops->conn_button_update(connected);
   }
}

char sb_online[128]; // due to formatting (24 char real)
char sb_window[128]; // due to formatting (16 char real)
char sb_vfo[32];
const char *current_vfo = "A";

// Refresh status bar online status section
void tui_refresh_sb_online(void) {
   if (!rrclient_present_context()) {
      return;
   }
   memset(sb_online, 0, sizeof(sb_online));

   if (ws_connected == 1) {
      snprintf(sb_online, sizeof(sb_online), "\00314[\00309ONLINE\00314]\017");
   } else if (ws_connected == 0) {
      snprintf(sb_online, sizeof(sb_online), "\00314[\00304OFFLINE\00314]\017");
   } else if (ws_connected == -1) {
      snprintf(sb_online, sizeof(sb_online), "\00314[\00308Trying\00314]\017");
   }
}

// Refresh statusbar window name section
void tui_refresh_sb_window(void) {
   tui_window_t *tw = tui_active_window();
   memset(sb_window, 0, sizeof(sb_window));
   const char *win_color = "\00311";

   if (tw->title[0] == '&' || tw->title[0] == '#') {
      win_color = "\00313";
   }
   snprintf(sb_window, sizeof(sb_window), "\00314[%s%s\00314]\017", win_color, tw->title);
}

// Refresh statusbar VFO section
// Reads the central VFO state saved by vfo_set_dict() - the same copy
// the GTK UI uses.  Shows the ACTIVE VFO (single upper case letter).
// Never hardcode values here.
void tui_refresh_sb_vfo(void) {
   memset(sb_vfo, 0, sizeof(sb_vfo));

   char vfo_str[2] = {vfo_state_get_active(), 0};
   const char *vfo = vfo_state_get(vfo_str, "cat.state.vfo", vfo_str);
   long freq = vfo_state_get_long(vfo_str, "cat.state.freq", 0);
   const char *mode = vfo_state_get(vfo_str, "cat.state.mode", "---");
   long width = vfo_state_get_long(vfo_str, "cat.state.width", 0);

   if (freq == 0 && !strcmp(mode, "---")) {
      snprintf(sb_vfo, sizeof(sb_vfo), "<VFO %s: unavailable>", vfo);

      return;
   }
   // Show freq in kHz with hz precision: 7200000 -> 7200.000
   snprintf(sb_vfo, sizeof(sb_vfo), "<VFO %s: %.3f/%s@%ld>", vfo, freq / 1000.0, mode, width);
}

static void rrclient_backpressure(const char *event, const char *data, rrconn_t *cptr, void *user) {
   ui_print("status", "%s%s; command was not sent", get_chat_ts(now), data ? data : "Outgoing queue full");
}

/* Only forward transitions for the currently selected VFO. A change in VFO selection or a disconnect invalidates the last delivered snapshot. */
static bool last_ptt_valid;
static bool last_ptt_active;
static char last_ptt_vfo;

static void rrclient_notify_ptt_online(bool online) {
   const rr_frontend_ops_t *ops = frontend_ops();

   if (!ops || !ops->ptt_set_online) {
      return;
   }

   if (ops->name && !strcmp(ops->name, "gtk")) {
      const char state = online ? '1' : '0';
      event_emit_message(&(rr_event_message_t){.name = "client.ui.ptt.online", .sender = "core", .payload = &state, .length = sizeof(state)});
   } else if (rrclient_present_context()) {
      ops->ptt_set_online(online);
   }
}

static void rrclient_set_offline(void) {
   last_ptt_valid = false;

   if (login_user) {
      free((void *)login_user);
      login_user = NULL;
   }

   rrclient_update_connection_ui(0);
   userlist_clear_all();
   rrclient_rooms_disconnect();
   vfo_state_disconnect();

   if (frontend_ops()) {
      // PTT button goes back to dark grey while offline
      if (rrclient_present_context()) {
         rrclient_notify_ptt_online(false);
      }

      // Hide the userlist again when we disconnect
      if (cfg_get_bool("ui.auto-show-userlist", true)) {
         if (rrclient_present_context()) {
            frontend_ops()->userlist_set_visible(false);
         }
      }
   }

   if (!rrclient_connection_context()) {
      return;
   }

   ws_connected = false;
   // Connection lifetime belongs to connman; CLOSE may still be pending.
}

static void rrclient_handle_alert(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   time_t msg_ts = dict_get_time_t(d, "alert.ts", 0);
   const char *msg_from = dict_get(d, "alert.from", (char *)"*unknown*");
   const char *msg_data = dict_get(d, "alert.msg", (char *)"*No message*");
   const char *msg_type = dict_get(d, "alert.type", (char *)"warning");

   // Print a colorized version of the test
   // XXX: Should we make a function to strip color escapes for below?
   ui_print(NULL, "%s\00304*** \00304ALERT \00304***\017 %s: %s", get_chat_ts(msg_ts), msg_from, msg_data);

   char my_msg[512];
   memset(my_msg, 0, sizeof(my_msg));
   snprintf(my_msg, sizeof(my_msg), "*** ALERT ***\nFrom: %s\nMessage:\n\t%s", msg_from, msg_data);
   Log(LOG_INFO, "proto.alert", "*** ALERT From: %s --- ***", msg_from, msg_data);

   if (frontend_ops()) {
      frontend_ops()->bell();
      frontend_ops()->alert(my_msg);
   }
   dict_free(d);
}

// Server TX timed out (TOT) - flag it on the PTT button (orange) via the
// dedicated ptt.tot-expired message from the server
// PARITY: rustyrig-www/js/webui.rigctl.js ptt_tot_expired()
static void rrclient_handle_ptt_tot(const char *event, const char *data, rrconn_t *cptr, void *user) {
   int tot_secs = 0;
   const char *tot_user = NULL, *tot_vfo = NULL, *tot_mode = NULL;
   long tot_freq = 0;
   int tot_width = 0;

   if (data) {
      dict *d = json2dict(data);

      if (d) {
         tot_secs = dict_get_int(d, "ptt.tot.secs", 0);
         tot_user = dict_get(d, "ptt.tot.user", NULL);
         tot_vfo = dict_get(d, "ptt.tot.vfo", NULL);
         tot_mode = dict_get(d, "ptt.tot.mode", NULL);
         tot_freq = dict_get_long(d, "ptt.tot.freq", 0);
         tot_width = dict_get_int(d, "ptt.tot.width", 0);

         if (tot_user || tot_vfo || tot_mode) {
            ui_print(NULL, "\00304PTT Halted: %s on VFO %s @ %ld Hz %s %d Hz after %d seconds\017", tot_user ? tot_user : "unknown user",
                     tot_vfo ? tot_vfo : "?", tot_freq, tot_mode ? tot_mode : "?", tot_width, (tot_secs > 0 ? tot_secs : cfg_get_int("rig.tot", 300)));
         }
         dict_free(d);
      }
   }

   // Show the timeout in the TUI scrollback (both UIs print to scrollback)
   if (!tot_user && !tot_vfo && !tot_mode) {
      ui_print(NULL, "\00304PTT Halted: Talk Timeout after %d seconds\017", (tot_secs > 0 ? tot_secs : cfg_get_int("rig.tot", 300)));
   }

   if (frontend_ops()) {
      if (rrclient_present_context()) {
         frontend_ops()->ptt_tot_expired(tot_secs);
      }
   }
}

static void rrclient_handle_auth(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      return;
   }

   const char *a_cmd = dict_get(d, "auth.cmd", NULL);

   if (a_cmd && strcasecmp(a_cmd, "authorized") == 0) {
      time_t a_ts = dict_get_time_t(d, "msg.ts", now);
      const char *a_user = dict_get(d, "auth.user", NULL);
      const char *a_token = dict_get(d, "auth.token", NULL);
      const char *a_privs = dict_get(d, "auth.privs", NULL);

      /* PARITY: rustyrig-www/js/webui.auth.js (server-assigned guest name). */
      if (a_user && (!login_user || strcmp(login_user, a_user))) {
         char *name = strdup(a_user);

         if (name) {
            free((void *)login_user);
            login_user = name;
         }
      }

      ui_print(NULL, "%s\00311Welcome back, \00308%s\00311! You have \00309%s\00311 privileges", get_chat_ts(a_ts), a_user, a_privs);

      if (ui_mode == UI_MODE_TUI) {
         tui_refresh_sb_online();
      }
      /* The server joins the site lobby. Extra room joins are client preferences and are sent only when configured on this server profile. */
      const char *autojoin = server_name ? get_server_property(server_name, "autojoin") : NULL;

      if (autojoin && *autojoin) {
         char *list = strdup(autojoin);

         if (list) {
            char *save = NULL;

            for (char *room = strtok_r(list, ", \t\r\n", &save); room; room = strtok_r(NULL, ", \t\r\n", &save)) {
               rrclient_room_request_join(room);
            }

            free(list);
         }
      }
   }
   dict_free(d);
}

static void rrclient_handle_autherr(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   // The kick path sends auth.error (see ws_kick_client in librrprotocol)
   const char *error_msg = dict_get(d, "auth.error", NULL);

   if (!error_msg) {
      error_msg = dict_get(d, "error.msg", NULL);
   }
   const char *profile = rrclient_connection_name(cptr);
   Log(LOG_INFO, "ws.auth", "AUTHENTICATION ERROR on %s: %s", profile && *profile ? profile : "(unknown server)", error_msg ? error_msg : "unknown");

   // Show the error in the UI and stop the reconnect engine: retrying with
   // bad credentials just hammers the server. PARITY: webui.auth.js stops
   // reconnecting on auth errors too.
   ui_print(NULL, "%s\00304Authentication error: %s\017", get_chat_ts(now), (error_msg ? error_msg : "unknown error"));

   dict_dump(d, NULL);
   dict_free(d);
}

/* PARITY: rustyrig-www/js/webui.rigctl.js ptt_confirm_state(). Only authoritative updates for our displayed VFO acknowledge local PTT. */
static void rrclient_confirm_ptt(const char *who, const char *vfo, bool active) {
   if (!who || !login_user || strcasecmp(who, login_user)) {
      return;
   }
   char current[2] = {vfo_state_get_active(), '\0'};

   if (vfo && *vfo && strcasecmp(vfo, current)) {
      return;
   }

   if (last_ptt_valid && last_ptt_vfo == current[0] && last_ptt_active == active) {
      return;
   }
   last_ptt_valid = true;
   last_ptt_vfo = current[0];
   last_ptt_active = active;

   if (frontend_ops() && !strcmp(frontend_ops()->name, "gtk")) {
      /* This event is self-contained: no rrconn_t and no frontend pointer. Its callback runs in the named GTK event domain. */
      const char value = active ? '1' : '0';
      Log(LOG_DEBUG, "ui.event", "PTT confirmed: core emitting client.ui.ptt.state=%s via event bus", active ? "ON" : "OFF");
      event_emit_message(&(rr_event_message_t){.name = "client.ui.ptt.state", .sender = "core", .payload = &value, .length = sizeof(value)});
   } else if (frontend_ops() && frontend_ops()->ptt_set_state) {
      if (rrclient_present_context()) {
         frontend_ops()->ptt_set_state(active);
      }
   }
}

static void rrclient_handle_object_observation(const char *event, const char *data, rrconn_t *client, void *user) {
   vfo_update_ui();
}

static void rrclient_handle_cat(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      return;
   }

   const char *scope = dict_get(d, "cat.room", NULL);
   const struct rr_client_media_chan *selected = rrclient_media_current_channel(false);

   if (selected && ((scope && strcasecmp(scope, selected->room) && !ws_room_same_rig(selected->room, scope) && !ws_room_same_rig(scope, selected->room)) ||
                    (!scope && selected->rig != 0))) {
      dict_free(d);

      return;
   }

   if (dict_get_type(d, "cat.state.vfo") == VAL_END && dict_get(d, "cat.vfo", NULL)) {
      dict_add(d, "cat.state.vfo", dict_get(d, "cat.vfo", NULL));
   }
   // vfo_set_dict() saves all cat.* keys into the central VFO state, namespaced
   // by the VFO letter from the dict (cat.state.vfo), and pushes the update for
   // the active VFO to the UI (GTK widgets or TUI statusbar).
   // All UIs read from that saved state - never from the event dict.
   char current[2] = {vfo_state_get_active(), '\0'};
   const char *cmd = dict_get(d, "cat.cmd", NULL);

   if (cmd && !strcasecmp(cmd, "ptt") && (dict_get_type(d, "cat.ptt") != VAL_END)) {
      dict_add_bool(d, "cat.state.ptt", dict_get_bool(d, "cat.ptt", false));
      dict_add(d, "cat.state.vfo", dict_get(d, "cat.vfo", current));
   }
   vfo_set_dict(NULL, d);

   if (dict_get_type(d, "cat.state.ptt") != VAL_END) {
      rrclient_confirm_ptt(dict_get(d, "cat.user", login_user), dict_get(d, "cat.state.vfo", NULL), dict_get_bool(d, "cat.state.ptt", false));
   }
   dict_free(d);
}

static void rrclient_handle_catcmd(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   /*
    *  const char *from = dict_get(d, "talk.from", NULL);
    *  time_t msg_ts = dict_get_time_t(d, "msg.ts", 0);
    *  const char *msg_type = dict_get(d, "talk.msg_type", NULL);
    *  const char *msg_data = dict_get(d, "talk.data", NULL);
    */
   dict_free(d);
}

static void rrclient_handle_hello(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   const char *m_hwver = dict_get(d, "hello.hwver", (char *)"misconfigured radio");
   const char *m_swver = dict_get(d, "hello.swver", (char *)"1.2.3.4");
   ui_print(NULL, "%s\00308Your host is running \00309%s\00308 on \00309%s", get_chat_ts(0), m_swver, m_hwver);
   dict_free(d);
}

static void rrclient_handle_log(const char *event, const char *data, rrconn_t *cptr, void *user) {
   dict *d = json2dict(data);
   char logmsg[512];
   memset(logmsg, 0, sizeof(logmsg));

   if (d) {
      const char *log_from = dict_get(d, "log.from", (char *)"*unknown*");
      const char *log_msg = dict_get(d, "log.msg", (char *)"*empty*");
      const char *log_subsys = dict_get(d, "log.subsys", (char *)"*unknown*");
      const char *log_prio = dict_get(d, "log.prio", (char *)"info");
      time_t log_ts = dict_get_time_t(d, (char *)"msg.ts", now);

      snprintf(logmsg, sizeof(logmsg), "[%s] <%s.%s> From %s: %s", get_chat_ts(log_ts), log_subsys, log_prio, log_from, log_msg);
   }
}

static void rrclient_handle_talk_msg(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      Log(LOG_WARN, "ws.chat", "talk.msg with unparseable json");

      return;
   }

   /* Finish the event's window selection and buffered writes before painting.
    * tui_vprint() records the dirty screen while this batch is deferred, and the flush at the end guarantees one complete log-area redraw. */
   if (ui_mode == UI_MODE_TUI) {
      tui_redraw_defer();
   }

   const char *from = dict_get(d, "talk.from", "?");
   time_t msg_ts = dict_get_time_t(d, "msg.ts", 0);
   const char *msg_type = dict_get(d, "talk.msg_type", NULL);
   const char *msg_data = dict_get(d, "talk.data", NULL);
   const char *msg_cmd = dict_get(d, "talk.cmd", NULL);
   const char *target_room = dict_get(d, "talk.target", NULL);
   bool private_msg = dict_get_bool(d, "talk.query", false) || (msg_type && (strcasecmp(msg_type, "priv") == 0 || strcasecmp(msg_type, "privmsg") == 0));
   /* Room and private messages both use talk.target.  Give every explicit target its own numbered window; the status window is reserved for the client log. */
   const char *output_room = target_room;

   if (!output_room && !private_msg) {
      if (ui_mode == UI_MODE_TUI) {
         tui_window_t *active = tui_active_window();

         if (active && active->title[0] && strcasecmp(active->title, "status") != 0) {
            output_room = rrclient_window_room(active->title);
         }
      } else if (frontend_ops()) {
         output_room = frontend_ops()->chat_current_room();
      }
   }

   if (private_msg && from && login_user && strcasecmp(from, login_user) != 0) {
      output_room = from;
   }

   if (ui_mode == UI_MODE_TUI && output_room) {
      tui_window_t *window = rrclient_tui_room_window(output_room, true);

      if (window && cptr) {
         window->cptr = cptr;
      }
   }

   if (!private_msg && msg_type && msg_data && (!strcasecmp(msg_type, "pub") || !strcasecmp(msg_type, "action"))) {
      userlist_note_spoke(output_room, from);
   }

   if (frontend_ops() && output_room) {
      if (frontend_ops()->chat_incoming) {
         /* GTK subscribes to the original talk.msg on its own event domain. Never enter gtk_chat_incoming() from a network/core callback. */
         if (!frontend_ops()->name || strcmp(frontend_ops()->name, "gtk")) {
            const char *unread =
               msg_data && msg_type && strncasecmp(msg_type, "replay-", 7) && (from && (!login_user || strcasecmp(from, login_user))) ? msg_data : NULL;
            frontend_ops()->chat_incoming(output_room, private_msg, unread, login_user);
         }
      } else if (strcasecmp(output_room, ws_authoritative_room()) != 0) {
         if (private_msg) {
            frontend_ops()->chat_query_add(output_room);
         } else {
            frontend_ops()->chat_room_add(output_room);
         }
      }
   }

   const char *raw_from = from;
   char decorated_from[HTTP_USER_LEN + 8];

   if (cptr && !cptr->is_ws && private_msg && userlist_is_oper(from)) {
      snprintf(decorated_from, sizeof(decorated_from), "!%s", from);
      from = decorated_from;
   } else if (!private_msg) {
      struct rr_user *member = userlist_find_in_room(from, output_room);

      if (member) {
         userlist_display_name(member, decorated_from, sizeof(decorated_from));
         from = decorated_from;
      }
   }

   /* Preserve privilege prefix rendering, but give the actual nickname a deterministic color independent of its server or current room. */
   char colored_from[HTTP_USER_LEN + 48];
   rr_nick_color_t nickname_color = rr_nick_color(raw_from);
   const char *nick_color = colored_from;

   if (from && strchr("~&@%+!", from[0]) && from[1]) {
      const char *prefix_color = from[0] == '+' ? "\00313" : from[0] == '@' ? "\00311" : from[0] == '!' ? "\00305" : "\00310";
      snprintf(colored_from, sizeof(colored_from), "%s%c\017\004%s%s\017", prefix_color, from[0], nickname_color.hex + 1, from + 1);
   } else {
      snprintf(colored_from, sizeof(colored_from), "\004%s%s\017", nickname_color.hex + 1, from ? from : "?");
   }
   bool mention = false;

   if (msg_data && login_user && *login_user && raw_from && strcasecmp(raw_from, login_user)) {
      size_t n = strlen(login_user);

      for (const char *p = msg_data; *p; p++) {
         if (!strncasecmp(p, login_user, n) && (p == msg_data || !isalnum((unsigned char)p[-1])) && (!p[n] || !isalnum((unsigned char)p[n]))) {
            mention = true;
            break;
         }
      }
   }
   const char *angle = mention ? "\00308" : "\00310";

   if (msg_cmd && strcasecmp(msg_cmd, "replay-start") == 0) {
      ui_print(output_room, "\00304>>>\017 Start of chat chat replay. \00304<<<\017");
   } else if (msg_cmd && strcasecmp(msg_cmd, "replay-complete") == 0) {
      ui_print(output_room, "\00304>>>\017 Finished chat replay. \00304<<<\017");
   } else if (msg_type && msg_data) {
      if (strcasecmp(msg_type, "action") == 0) {
         ui_print(output_room, "%s\00310*\017 %s %s", get_chat_ts(msg_ts), nick_color, msg_data);
      } else if (strcasecmp(msg_type, "pub") == 0) {
         if (login_user != NULL && strcmp(raw_from, login_user) == 0) {
            ui_print(output_room, "%s\00308=>\017 %s", get_chat_ts(msg_ts), msg_data);
         } else {
            ui_print(output_room, "%s%s<\017%s%s>\017 %s", get_chat_ts(msg_ts), angle, nick_color, angle, msg_data);
         }
      } else if (strcasecmp(msg_type, "replay-pub") == 0) {
         ui_print(output_room, "%s%s<\017%s%s>\017 %s", get_chat_ts(msg_ts), angle, nick_color, angle, msg_data);
      } else if (strcasecmp(msg_type, "replay-action") == 0) {
         ui_print(output_room, "%s\00310*\017 %s %s", get_chat_ts(msg_ts), nick_color, msg_data);
      } else if (strcasecmp(msg_type, "priv") == 0) {
         if (raw_from && login_user && strcasecmp(raw_from, login_user) == 0) {
            ui_print(output_room, "%s\00309->\017 %s", get_chat_ts(msg_ts), msg_data);
         } else {
            ui_print(output_room, "%s\00309*\017%s\00309*\017 %s", get_chat_ts(msg_ts), from ? from : "?", msg_data);
         }
      } else if (strcasecmp(msg_type, "notice") == 0) {
         ui_print(output_room, "%s\00308-%s-\017 %s", get_chat_ts(msg_ts), from ? from : "?", msg_data);
      } else if (strcasecmp(msg_type, "replay-priv") == 0 || strcasecmp(msg_type, "replay-privmsg") == 0) {
         ui_print(output_room, "%s\00306*\017%s\00306*\017 %s %s", get_chat_ts(msg_ts), from, msg_data);
      }
      cfg_ui_bell_chat = cfg_get_bool("ui.bell.chat", false);

      if (cfg_ui_bell_chat) {
         ui_message_bell();
      }
   }

   if (ui_mode == UI_MODE_TUI) {
      tui_redraw_flush();
   }
   dict_free(d);
}

static void rrclient_handle_connection(const char *event, const char *data, rrconn_t *cptr, void *user) {
   /* Connection events are per-server. A late callback from a background IRC profile must not mark the selected RustyRig WebSocket session offline. Normal
    * connman dispatch activates the event owner before invoking us. */
   if (cptr && cptr != rrclient_connection_context()) {
      Log(LOG_WARN, "connman", "Ignoring %s for foreign session %p (active=%p)", event, (void *)cptr, (void *)rrclient_connection_context());

      return;
   }

   if (strcasecmp(event, "connecting") == 0) {
      ui_print(NULL, "%s*** \00308Connecting\017 ***", get_chat_ts(now));
      rrclient_update_connection_ui(-1);
   } else if (strcasecmp(event, "connected") == 0) {
      if (!data) {
         return;
      }

      dict *d = json2dict(data);
      const char *user = dict_get(d, "auth.user", NULL);

      if (user) {
         // XXX: multiserver bug, discard old value if saved so we can store new without a
         // leak
         if (login_user) {
            free((void *)login_user);
         }
         login_user = strdup(user);
         ui_print(NULL, "%s*** \00303Connected, logging in as %s\017 ***", get_chat_ts(now), login_user);
      }

      rrclient_update_connection_ui(-1);

      if (frontend_ops()) {
         if (rrclient_present_context()) {
            rrclient_notify_ptt_online(true);
         } // button turns green once we're online
      }
      dict_free(d);
   } else if (strcasecmp(event, "authorized") == 0) {
      ui_print(NULL, "%s*** \00303Logged in!\017 ***", get_chat_ts(now));
      rrclient_update_connection_ui(1);

      if (frontend_ops()) {
         if (rrclient_present_context()) {
            rrclient_notify_ptt_online(true);
         }
      }
      cmd_list(0, NULL);
   } else if (strcasecmp(event, "disconnect") == 0 || strcasecmp(event, "disconnected") == 0 || strcasecmp(event, "irc.disconnected") == 0) {
      ui_print(NULL, "%s*** \00304DISCONNECTED\017 ***", get_chat_ts(now));
      rrclient_supervision_clear(cptr);
      rrclient_set_offline();

      if (frontend_ops() && cfg_get_bool("ui.auto-show-userlist", true)) {
         if (rrclient_present_context()) {
            frontend_ops()->userlist_set_visible(false);
         }
      }
   } else if (strcasecmp(event, "http.error") == 0) {
      // Fatal connection-level error (MG_EV_ERROR, cli.main.c) - the conn is gone
      const char *err = NULL;

      if (data) {
         dict *d = json2dict(data);

         if (d) {
            const char *msg = dict_get(d, "error.msg", NULL);
            err = (msg ? strdup(msg) : NULL);
            dict_free(d);
         }
      }

      if (frontend_ops()) {
         if (rrclient_present_context()) {
            frontend_ops()->chat_show_status();
         }
      }

      if (err) {
         ui_print(NULL, "%s\00304*** Unable to reach server: %s\017", get_chat_ts(now), err);
      } else {
         ui_print(NULL, "%s\00304*** Unable to reach server\017", get_chat_ts(now));
      }
      free((void *)err);
      rrclient_supervision_clear(cptr);
      rrclient_set_offline();
   } else if (strcasecmp(event, "error") == 0) {
      // Non-fatal protocol error message from the server (cli.error.c);
      // display it in chat but do NOT drop the connection
      const char *err = NULL;
      const char *from = NULL;
      const char *output = "status";

      if (data) {
         dict *d = json2dict(data);

         if (d) {
            const char *msg = dict_get(d, "error.msg", NULL);
            const char *src = dict_get(d, "error.from", NULL);
            err = (msg ? strdup(msg) : NULL);
            from = (src ? strdup(src) : NULL);
            const char *target = dict_get(d, "error.target", "");
            if (*target && cptr) {
               const char *window = rrclient_window_find_for_connection(cptr, target);
               if (window) {
                  output = window;
               }
            }
            dict_free(d);
         }
      }
      ui_print(output, "%s\00304*** ERROR%s%s:\017 %s", get_chat_ts(now), (from ? " from " : ""), (from ? from : ""), (err ? err : "unknown error"));
      free((void *)err);
      free((void *)from);
   }

   if (ui_mode == UI_MODE_TUI) {
      tui_refresh_sb_online();
   }
}

static void rrclient_handle_freq(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);
   long freq = dict_get_long(d, "cat.state.freq", 0);

   if (frontend_ops()) {
      if (rrclient_present_context()) {
         frontend_ops()->freq_set(freq);
      }
   }
   dict_free(d);
}

static tui_window_t *rrclient_tui_room_window(const char *room, bool create) {
   if (!room || !*room) {
      return tui_window_find("status");
   }
   const char *window_name = rrclient_window_name(room);
   tui_window_t *window = tui_window_find(window_name);

   if (!window && create) {
      window = tui_window_create(rrclient_window_name(room));

      if (window) {
         rrclient_irc_query_opened(rrclient_connection_context(), room);
      }
   }

   if (window) {
      window->cptr = rrclient_connection_for_window(window_name);

      if (!window->cptr) {
         window->cptr = rrclient_connection_context();
      }
   }

   return window;
}

/* GTK receives these protocol events directly on its own domain. */
static bool rrclient_gtk_event_frontend(void) {
   const rr_frontend_ops_t *ops = frontend_ops();

   return ops && ops->name && !strcmp(ops->name, "gtk");
}

static void rrclient_handle_join(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   const char *m_user = dict_get(d, "talk.user", NULL);
   const char *m_ip = dict_get(d, "talk.ip", NULL);
   const char *m_target = dict_get(d, "talk.target", NULL);
   const char *m_room = dict_get(d, "talk.room", NULL);
   time_t m_ts = dict_get_time_t(d, "msg.ts", now);
   const char *s_unknown = "<UNKNOWN>";

   const char *nickname = cptr && !cptr->is_ws ? cptr->nick : login_user;
   if (m_room) {
      if (m_user && nickname && strcasecmp(m_user, nickname) == 0) {
         /* The server includes the room's VFO mapping on our join event. Clear any stale client-side mapping when joining an ordinary room; otherwise its top
          * line incorrectly retains PTT/VFO state from the rig room. */
         /* A server-directed JOIN is authoritative, even without a local JOIN intent (SDR auto-rooms and IRC redirects). Create the room before applying its
          * advertised VFO/control state. */
         rrclient_room_join(m_room);
         rrclient_room_set_offline(m_room, false);
         bool has_vfos = dict_get_bool(d, "room.has-vfos", false);
         rrclient_room_set_has_vfos(m_room, has_vfos);
         const char *room_uuids = dict_get(d, "talk.vfos", "");

         /* A room-vfo UUID announcement may arrive before JOIN is processed. A zero legacy mask in that JOIN must not discard an SDR binding. */
         bool sdr = strlen(m_room) == 13 && !strncasecmp(m_room, "#sdr-", 5);
         bool existing_sdr_binding = sdr && *rrclient_room_vfos(m_room);

         if (room_uuids && *room_uuids) {
            rrclient_room_set_vfos(m_room, room_uuids);
         } else if (!existing_sdr_binding) {
            rrclient_room_set_vfo_mask(m_room, has_vfos ? dict_get_ulong(d, "room.vfo-mask", 0) : 0);
         }
         rrclient_room_set_control_flags(m_room, dict_get_bool(d, "room.tx-control", has_vfos && ws_room_rig_base(m_room)),
                                         dict_get_bool(d, "room.rx-tunable", false));
         rrclient_room_set_rx_tuning_mask(m_room, dict_get_ulong(d, "room.rx-tuning-mask", 0));
         /* JOIN carries authoritative VFO eligibility; don't infer it
          * from the temporary empty room record created above. Start
          * receive-only chat audio, never microphone/rig PTT. */
         if (!has_vfos) rrclient_room_voice_auto_listen(m_room);

         if (sdr) {
            Log(LOG_INFO, "sdr.status", "JOIN %s: advertised has-vfos=%s mask=0x%lx UUIDs=%s; retained=%s", m_room, has_vfos ? "yes" : "no",
                dict_get_ulong(d, "room.vfo-mask", 0), room_uuids && *room_uuids ? room_uuids : "(none)",
                *rrclient_room_vfos(m_room) ? rrclient_room_vfos(m_room) : "(none)");

            if (!*rrclient_room_vfos(m_room)) {
               ui_print(m_room, "SDR room joined (stage 1/3); no VFO announced yet. Receiver attachment must succeed before tuning controls appear.");
            }
         }

         if (frontend_ops()) {
            (!rrclient_gtk_event_frontend() ? frontend_ops()->userlist_room_vfos_changed(m_room) : (void)0);
         }

         if (has_vfos) {
            rrclient_media_room_joined(m_room);
         }

         if (dict_get_bool(d, "room.site", false)) {
            ws_set_authoritative_room(m_room);

            if (rrclient_present_context()) {
               const rr_frontend_ops_t *ops = frontend_ops();

               if (ops && ops->name && !strcmp(ops->name, "gtk")) {
                  /* Owned payload is copied by the domain event bus. */
                  event_emit_message(
                     &(rr_event_message_t){.name = "client.ui.chat.authoritative-room", .sender = "core", .payload = m_room, .length = strlen(m_room) + 1});
               } else if (ops && ops->chat_set_authoritative_room) {
                  ops->chat_set_authoritative_room(m_room);
               }
            }
         }

         if (ui_mode == UI_MODE_TUI) {
            tui_window_t *window = rrclient_tui_room_window(m_room, true);

            if (window && cptr) {
               window->cptr = cptr;
            }

            if (rrclient_present_context()) {
               tui_window_focus(rrclient_window_name(m_room));
            }
         }
      }

      /* Room join announcements identify the member; roster userinfo messages carry the complete per-room user state. */
      if (m_user && (!nickname || strcasecmp(m_user, nickname) != 0)) {
         userlist_add_or_update(d);
      }

      if (frontend_ops() && m_user && nickname && strcasecmp(m_user, nickname) == 0) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->chat_room_add(m_room) : (void)0);
      }
      const char *userhost = dict_get(d, "talk.userhost", "");

      if (cptr && !cptr->is_ws) {
         ui_print(m_room, "%s\00303*\017 %s%s%s%s joined %s", get_chat_ts(m_ts), m_user ? m_user : "", *userhost ? " (" : "", userhost, *userhost ? ")" : "",
                  m_room);
      } else {
         ui_print(m_room, "%s* %s joined room %s", get_chat_ts(m_ts), m_user, m_room);
      }
      dict_free(d);

      return;
   }
   ui_print(NULL, "%s* %s (%s) joined %s", get_chat_ts(m_ts), m_user, m_ip, m_target);

   if (!userlist_add_or_update(d)) {
      Log(LOG_CRIT, "rrclient.events", "OOM in userlist_add_or_update");
   }
   // need to fire update user list!
   dict_free(d);
}

static void rrclient_handle_room_vfo(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *room = dict_get(d, "talk.room", NULL);
   const char *vfos = dict_get(d, "talk.vfos", "");

   if (room) {
      if (dict_get_type(d, "room.has-vfos") != VAL_END) {
         rrclient_room_set_has_vfos(room, dict_get_bool(d, "room.has-vfos", false));
      }
      /* UUID-backed SDR bindings are not represented by the old native VFO bitmask. A zero mask must not erase their VFO controls. */
      if (*vfos) {
         rrclient_room_set_vfos(room, vfos);
      } else if (dict_get_type(d, "room.vfo-mask") != VAL_END) {
         rrclient_room_set_vfo_mask(room, dict_get_ulong(d, "room.vfo-mask", 0));
      } else {
         rrclient_room_set_vfos(room, "");
      }
      rrclient_room_set_control_flags(room, dict_get_bool(d, "room.tx-control", false), dict_get_bool(d, "room.rx-tunable", false));
      rrclient_room_set_rx_tuning_mask(room, dict_get_ulong(d, "room.rx-tuning-mask", 0));
      if (rrclient_room_has_vfos(room)) {
         /* A chat room that acquires VFOs immediately loses room voice;
          * never leave its microphone session alive as a ghost block. */
         rrclient_room_voice_auto_leave(room);
      }

      if (!strncasecmp(room, "#sdr-", 5)) {
         const char *binding = rrclient_room_vfos(room);
         uint32_t mask = rrclient_room_vfo_mask(room);
         bool tunable = rrclient_room_rx_tunable(room);
         Log(LOG_INFO, "sdr.status", "SDR room %s: VFO announcement received; bindings=%s mask=0x%x rx-tunable=%s", room, *binding ? binding : "(none)", mask,
             tunable ? "yes" : "no");

         if (!*binding && !mask) {
            ui_print(room, "SDR %s: connected room has no VFO binding yet; tuning controls unavailable", room);
         } else {
            ui_print(room, "SDR %s: receiver VFO attached; RX tuning %s", room, tunable ? "available" : "awaiting capabilities");
         }
      }

      if (frontend_ops()) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->userlist_room_vfos_changed(room) : (void)0);
      }
      ui_print(room, "\00308Room %s VFOs:\017 %s", room, *vfos ? vfos : "(none)");
   }
   dict_free(d);
}

static void rrclient_handle_room_vfo_list(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *vfos = dict_get(d, "talk.vfos", "");
   const char *room = dict_get(d, "talk.room", NULL);
   const char *output = ui_active_window_name();

   if (room && *room) {
      ui_print(output, "\00308VFO mappings for %s:\017", room);
   } else {
      ui_print(output, "\00308Room/VFO mappings:\017");
   }

   if (!vfos || !*vfos) {
      ui_print(output, "  (none)");
   } else {
      char *lines = strdup(vfos);
      char *save = NULL;

      for (char *line = lines ? strtok_r(lines, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
         ui_print(output, "  %s", line);
      }

      free(lines);
   }
   dict_free(d);
}

static void rrclient_handle_room_topic(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *room = dict_get(d, "talk.room", NULL);
   const char *topic = dict_get(d, "talk.topic", "");
   const char *from = dict_get(d, "talk.user", NULL);
   bool query = dict_get_bool(d, "talk.query", false);

   if (room) {
      rrclient_room_set_topic(room, topic);

      if (ui_mode == UI_MODE_TUI) {
         tui_window_t *window = rrclient_tui_room_window(room, true);

         if (window) {
            snprintf(window->status_line, sizeof(window->status_line), "%s", topic);
         }
      }

      if (frontend_ops()) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->chat_room_topic(room, topic) : (void)0);
      }

      /* PARITY: rustyrig-www/js/webui.chat.js topic notices. A query's user identifies the requester, not necessarily the original topic setter. */
      if (!query && from && *from) {
         ui_print(room, "%s\00308Topic set by %s:\017 %s", get_chat_ts(dict_get_time_t(d, "msg.ts", now)), from, *topic ? topic : "(none)");
      } else {
         ui_print(room, "%s\00308Topic:\017 %s", get_chat_ts(dict_get_time_t(d, "msg.ts", now)), *topic ? topic : "(none)");
      }
   }
   dict_free(d);
}

/* PARITY: rustyrig-www/js/webui.chat.js LIST decoration leaves completion names unchanged. */
static bool room_list_remote(const char *list, const char *room) {
   size_t length = strlen(room);

   for (const char *p = list; *p;) {
      while (*p == ' ') {
         p++;
      }
      size_t token = strcspn(p, " ");

      if (token == length && !strncasecmp(p, room, length)) {
         return true;
      }
      p += token;
   }

   return false;
}

static void rrclient_handle_room_state(const char *event, const char *data, rrconn_t *cptr, void *user) {
   dict *d = data ? json2dict(data) : NULL;

   if (!d) {
      return;
   }
   const char *room = dict_get(d, "talk.room", "");
   bool offline = !dict_get_bool(d, "talk.connected", false);
   rrclient_room_set_offline(room, offline);

   if (offline) {
      userlist_remove_room(room);
   }

   if (frontend_ops() && frontend_ops()->room_state_changed) {
      (!rrclient_gtk_event_frontend() ? frontend_ops()->room_state_changed(room) : (void)0);
   }

   if (frontend_ops() && rrclient_present_context()) {
      if (frontend_ops()->userlist_redraw) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->userlist_redraw() : (void)0);
      }

      if (frontend_ops()->ptt_refresh) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->ptt_refresh() : (void)0);
      }
   }
   ui_print(room, "%sRoom %s", get_chat_ts(now), offline ? "OFFLINE; chat draft retained until its owner returns" : "ONLINE");
   dict_free(d);
}

static void rrclient_handle_room_list(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *rooms = dict_get(d, "talk.rooms", "");
   rrclient_rooms_set_available(rooms);
   rrclient_rooms_rejoin_available();
   const char *remote = dict_get(d, "talk.remote-rooms", "");
   const char *servers = dict_get(d, "talk.servers", NULL);

   const char *tree = dict_get(d, "talk.tree", NULL);
   const char *output = rrclient_gtk_event_frontend() ? ws_authoritative_room() : ui_active_window_name();
   if (tree && *tree) {
      /* Keep the flat list in the completion cache, but render a readable
       * server/room tree. One line per UI print avoids IRC frame limits. */
      gchar **lines = g_strsplit(tree, "\n", -1);
      for (gchar **line = lines; line && *line; line++) {
         if (**line) {
            ui_print(output && *output ? output : NULL, "%s%s", get_chat_ts(now), *line);
         }
      }
      g_strfreev(lines);
      dict_free(d);
      return;
   }
   if (servers) {
      ui_print(output && *output ? output : NULL, "%sServers (↗ remote): %s", get_chat_ts(now), servers);
   }
   size_t capacity = strlen(rooms) * 5 + 1;
   char *listed = calloc(1, capacity);

   if (listed) {
      for (unsigned i = 0; rrclient_room_available_iter(i); i++) {
         if (*listed) {
            strlcat(listed, " ", capacity);
         }

         if (room_list_remote(remote, rrclient_room_available_iter(i))) {
            strlcat(listed, "↗", capacity);
         }
         strlcat(listed, rrclient_room_available_iter(i), capacity);
      }

      /* Network events run on the core thread. Never read the GTK notebook selection here: route the site room directory to its lobby. */
      ui_print(output && *output ? output : NULL, "%s\00308Available rooms:\017 %s", get_chat_ts(now), *listed ? listed : "(none)");
      free(listed);
   }
   dict_free(d);
}

static void rrclient_handle_room_deleted(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *room = dict_get(d, "talk.room", NULL);

   if (room) {
      userlist_remove_room(room);
      rrclient_media_room_removed(room);
      rrclient_room_part(room);
      rrclient_room_available_remove(room);

      if (frontend_ops()) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->chat_room_remove(room) : (void)0);
      }

      if (ui_mode == UI_MODE_TUI) {
         tui_window_t *window = tui_window_find(rrclient_window_name(room));

         if (window) {
            tui_window_destroy(window);
         }
         tui_window_focus("status");
      }
      const char *reason = dict_get(d, "talk.reason", "");

      if (reason && *reason && strlen(room) == 13 && !strncasecmp(room, "#sdr-", 5)) {
         /* The GTK directory owns presentation; the client core emits the same event for all frontends without touching widgets. */
         event_emit("client.receiver-directory.show", cptr, NULL);
         event_emit("client.receiver-directory.failed", cptr, reason);
      }
      const char *actor = dict_get(d, "talk.user", "");

      if (actor && *actor) {
         ui_print(NULL, "\00308Room %s was removed by %s\017", room, actor);
      } else {
         ui_print(NULL, "\00308Room %s was removed by an administrator\017", room);
      }
   }
   dict_free(d);
}

static void rrclient_handle_part(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *room = dict_get(d, "talk.room", NULL);

   if (!room) {
      room = dict_get(d, "talk.target", NULL);
   }
   const char *member = dict_get(d, "talk.user", NULL);
   const char *session = dict_get(d, "talk.session", NULL);
   bool kicked = dict_get_bool(d, "talk.kicked", false);

   if (member && room) {
      userlist_remove_by_name_room(member, room);
   }
   /* Usernames are not unique across simultaneous sessions.  The server echoes the authenticated session token on the PART confirmation so only the client that
    * requested the part closes its room tab. */
   bool is_self = session && *session && session_token[0] && strcmp(session, session_token) == 0;

   if (cptr && !cptr->is_ws && cptr->server && member && !strcasecmp(member, cptr->nick)) {
      is_self = true;
   }

   if (room && is_self && kicked) {
      /* A kick revokes membership, but the channel tab and its history survive. Keep its input active for /join; ordinary messages are blocked by the
       * offline-room guard until the server confirms a new JOIN. */
      userlist_remove_room(room);
      rrclient_media_room_parted(room);
      rrclient_room_set_offline(room, true);
      ui_print(room, "%s* You were kicked from %s. Use /join %s to rejoin.", get_chat_ts(dict_get_time_t(d, "msg.ts", now)), room, room);
   } else if (room && is_self) {
      /* PART ends our membership in this room, not just our own roster entry. Drop the complete snapshot so a subsequent JOIN starts clean. */
      userlist_remove_room(room);
      rrclient_media_room_parted(room);
      rrclient_room_part(room);

      if (frontend_ops()) {
         (!rrclient_gtk_event_frontend() ? frontend_ops()->chat_room_remove(room) : (void)0);
      }

      if (ui_mode == UI_MODE_TUI) {
         tui_window_t *window = tui_window_find(rrclient_window_name(room));

         if (window) {
            tui_window_destroy(window);
         }
         tui_window_focus("status");
      }
      ui_print(NULL, "\00308Left room %s\017", room);
   }
   dict_free(d);
}

static void rrclient_handle_mode(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data || !frontend_ops()) {
      return;
   }

   if (rrclient_present_context()) {
      frontend_ops()->mode_set((const char *)data);
   }
}

static void rrclient_handle_admin_result(const char *event, const char *data, rrconn_t *connection, void *user) {
   /* The admin GTK table consumes ordinary admin results; script management
    * is a text command and must report in the active chat/status UI. */
   dict *script_reply = data ? json2dict(data) : NULL;
   if (script_reply && !strcmp(dict_get(script_reply, "talk.target", ""), "scripts")) {
      const char *action = dict_get(script_reply, "talk.action", "");
      const char *payload = dict_get(script_reply, "talk.data", "{}");
      dict *row = json2dict(payload);
      if (!strcmp(action, "row")) {
         ui_print(NULL, "[server scripts] %s  %s", row ? dict_get(row, "name", "") : "", row && dict_get_bool(row, "loaded", false) ? "loaded" : "available");
      } else if (!strcmp(action, "success")) {
         ui_print(NULL, "[server scripts] %s: %s", row ? dict_get(row, "name", "") : "", row ? dict_get(row, "message", "completed") : "completed");
      } else if (!strcmp(action, "error")) {
         ui_print(NULL, "[server scripts] %s: %s", row ? dict_get(row, "name", "") : "", row ? dict_get(row, "message", "failed") : "failed");
      } else if (!strcmp(action, "begin")) {
         ui_print(NULL, "[server scripts] available scripts:");
      } else if (!strcmp(action, "end")) {
         ui_print(NULL, "[server scripts] end of list");
      }
      if (row) {
         dict_free(row);
      }
      dict_free(script_reply);
      return;
   }
   if (script_reply) {
      const char *table = dict_get(script_reply, "talk.target", "");
      const char *action = dict_get(script_reply, "talk.action", "");
      const char *profile = rrclient_connection_name(connection);
      /* Expose only the designated setup catalog and typed configuration
       * acknowledgements, never the generic admin results (credentials,
       * user administration and security payloads may be sensitive). */
      if (profile && *profile && connection && connection->authenticated &&
          (!strcmp(table, "server-config-catalog") ||
           (!strcmp(table, "server-audio-routing") &&
            (!strcmp(action, "backend-staged") || !strcmp(action, "backend-failed") ||
             !strcmp(action, "snapshot") || !strcmp(action, "rejected"))))) {
         dict *row = json2dict(dict_get(script_reply, "talk.data", "{}"));
         if (row) {
            dict_add(row, "profile", profile);
            dict_add(row, "owner", dict_get(script_reply, "talk.server", ""));
            dict_add(row, "action", action);
            dict_add(row, "table", table);
            event_emit_dict(!strcmp(table, "server-config-catalog") ? "client.server.config.catalog" :
                            "client.server.config.routing", NULL, row);
            dict_free(row);
         }
      }
      dict_free(script_reply);
   }
   (void)event;
   (void)user;

   if (frontend_present() && frontend_ops()->admin_result) {
      frontend_ops()->admin_result(data, connection);

      return;
   }
   dict *reply = data ? json2dict(data) : NULL;

   if (!reply) {
      return;
   }

   if (!strcmp(dict_get(reply, "talk.action", ""), "row")) {
      ui_print(NULL, "%s: %s", dict_get(reply, "talk.target", ""), dict_get(reply, "talk.data", ""));
   } else if (!strcmp(dict_get(reply, "talk.action", ""), "end")) {
      ui_print(NULL, "Admin pagination: %s (use /admin <table> <next> for more)", dict_get(reply, "talk.data", ""));
   }
   dict_free(reply);
}

static void rrclient_handle_sdr_result(const char *event, const char *data, rrconn_t *connection, void *user) {
   (void)event;
   (void)user;
   if (!data) {
      return;
   }
   /* The owning rrserver reports USB hotplug as an SDR inventory change.
    * Ask the GTK resource browser to invalidate its cached hardware rows
    * immediately. Otherwise a removed dongle stays listed until the next
    * periodic signed inventory refresh. This is metadata only: no local
    * USB probing or rrsdr invocation happens in the client. */
   dict *notice = json2dict(data);
   if (notice) {
      if (!strcmp(dict_get(notice, "sdr.action", ""), "changed") && !strcmp(dict_get(notice, "sdr.target", ""), "server-sdr-devices")) {
         event_emit("client.resources.sdr-hardware-changed", NULL, NULL);
      }
      dict_free(notice);
   }
   if (frontend_present() && frontend_ops()->admin_result) {
      frontend_ops()->admin_result(data, connection);
   }
}

static void rrclient_handle_admin_command_request(const char *event, const char *payload, rrconn_t *unused_connection, void *unused) {
   (void)event;
   (void)unused_connection;
   (void)unused;
   dict *request = payload ? json2dict(payload) : NULL;

   if (!request) {
      Log(LOG_WARN, "admin", "Ignoring malformed GTK administration command");

      return;
   }
   const char *profile = dict_get(request, "profile", "");
   const char *request_id = dict_get(request, "client.request.id", "");
   const char *command = dict_get(request, "command", "");
   rrconn_t *connection = rrclient_connection_find(profile);
   bool accepted = false;
   const char *result = "Select a connected RustyRig server and Refresh";

   if (connection && connection->is_ws && connection->authenticated) {
      dict *message = dict_new();

      if (message) {
         const bool sdr_command = !strcmp(command, "sdr-devices-list") || !strcmp(command, "sdr-devices-rescan") || !strcmp(command, "sdr-config-list") ||
                                  !strcmp(command, "sdr-configure") || !strcmp(command, "sdr-tune") || !strcmp(command, "sdr-remove") ||
                                  !strcmp(command, "sdr-request-slice") || !strcmp(command, "sdr-slices-list");
         if (sdr_command) {
            dict_add(message, "msg.type", "sdr");
            dict_add(message, "sdr.cmd",
                     !strcmp(command, "sdr-devices-list")     ? "devices-list"
                     : !strcmp(command, "sdr-devices-rescan") ? "devices-rescan"
                     : !strcmp(command, "sdr-config-list")    ? "config-list"
                     : !strcmp(command, "sdr-configure")      ? "configure"
                     : !strcmp(command, "sdr-tune")           ? "tune"
                     : !strcmp(command, "sdr-request-slice")  ? "request-slice"
                     : !strcmp(command, "sdr-slices-list")    ? "slices-list"
                                                              : "remove");
            dict_add(message, "sdr.data", dict_get(request, "tail", ""));
            const char *owner = dict_get(request, "sdr.owner", NULL);
            if (owner && *owner) {
               dict_add(message, "sdr.owner", owner);
            }
            accepted = ws_send_dict(NULL, connection, message, WEBSOCKET_OP_TEXT);
            result = accepted ? "" : "Unable to send SDR request";
         } else {
            dict_add(message, "msg.type", "talk");

            bool access_action = !strncmp(command, "access-request-", 15);

            if (!strncmp(command, "group-", 6) || !strncmp(command, "privset-", 8) || !strncmp(command, "resource-", 9) || !strcmp(command, "rig-access") ||
                !strcmp(command, "room-access") || !strcmp(command, "user-edit") || !strcmp(command, "room-remove") || !strcmp(command, "room-purge-one") || !strcmp(command, "room-purge-deleted") ||
                !strcmp(command, "session-kick") || !strcmp(command, "session-kick-all") || !strcmp(command, "routing-get") ||
                !strcmp(command, "routing-put") || !strcmp(command, "audio-routing-get") || !strcmp(command, "audio-routing-put") ||
                !strcmp(command, "audio-routing-subscribe") || !strcmp(command, "audio-routing-unsubscribe") ||
                !strcmp(command, "audio-routing-status") || !strcmp(command, "mesh-nodes-list") ||
                !strcmp(command, "audio-devices-list") || !strcmp(command, "audio-devices-rescan") || !strcmp(command, "audio-card-configure") ||
                 !strcmp(command, "gpio-list") || !strcmp(command, "gpio-status") || !strcmp(command, "gpio-configure") || !strcmp(command, "gpio-remove") || !strcmp(command, "gpio-set") || !strcmp(command, "gpio-connect") || !strcmp(command, "gpio-disconnect") || !strcmp(command, "gpio-move") ||
                !strcmp(command, "server-manage") || !strcmp(command, "server-config-catalog-get") ||
                !strcmp(command, "server-config-setting-put") || !strcmp(command, "server-config-user-put") ||
                !strcmp(command, "server-config-user-add") ||
                !strcmp(command, "rig-backend-stage") || !strcmp(command, "rig-enabled-set") || !strcmp(command, "pipeline-inventory") || access_action) {
               dict_add(message, "talk.action", command);
               dict_add(message, "talk.cmd", "admin");
            } else {
               dict_add(message, "talk.cmd", command);
            }
            dict_add(message, "talk.data", dict_get(request, "tail", ""));
            /* The connected profile identifies the transport, while a signed
             * mesh owner UUID identifies the remote administration target. */
            const char *mesh_owner = dict_get(request, "mesh.owner", "");
            if (*mesh_owner && (!strcmp(command, "audio-routing-get") ||
                                !strcmp(command, "audio-routing-put") ||
                                !strcmp(command, "routing-get") ||
                                !strcmp(command, "routing-put") ||
                                !strcmp(command, "audio-routing-subscribe") ||
                                !strcmp(command, "audio-routing-unsubscribe") ||
                                !strcmp(command, "audio-routing-status") ||
                                !strcmp(command, "pipeline-inventory") ||
                                g_str_has_prefix(command, "sdr-") ||
                                g_str_has_prefix(command, "rig-") ||
                                g_str_has_prefix(command, "audio-") ||
                                g_str_has_prefix(command, "gpio-") ||
                                g_str_has_prefix(command, "server-config-") ||
                                !strcmp(command, "server-manage"))) {
               dict_add(message, "talk.server", mesh_owner);
            }
            const char *target = dict_get(request, "target", "");

            if (access_action && *target) {
               dict_add(message, "request.id", target);
            } else if (*target) {
               dict_add(message, "talk.target", target);
            }
            const char *fields[] = {"user.email", "user.real_name", "user.phone", "user.maxsessions", "request.decision", "request.grants", "request.remote"};

            for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
               const char *value = dict_get(request, fields[i], NULL);

               if (value) {
                  dict_add(message, fields[i], value);
               }
            }

            accepted = ws_send_dict(NULL, connection, message, WEBSOCKET_OP_TEXT);
            result = accepted ? "" : "Unable to send administration request";
         }
         dict_free(message);
      } else {
         result = "Unable to allocate administration request";
      }
   }
   dict *reply = dict_new();

   if (reply) {
      dict_add(reply, "profile", profile);
      dict_add(reply, "client.request.id", request_id);
      dict_add_bool(reply, "accepted", accepted);
      dict_add(reply, "message", result);
      event_emit_dict("client.admin.command-result", NULL, reply);
      dict_free(reply);
   }

   if (!accepted) {
      Log(LOG_WARN, "admin", "Administration request rejected for profile=%s command=%s: %s", profile, command, result);
   }
   dict_free(request);
}

static void rrclient_admin_profile_request(const char *event, const char *payload, rrconn_t *unused_connection, void *unused) {
   (void)event;
   (void)payload;
   (void)unused_connection;
   (void)unused;
   dict *reply = dict_new();

   if (reply) {
      const char *profile = rrclient_selected_server();
      dict_add(reply, "profile", profile ? profile : "");
      event_emit_dict("client.admin.profile", NULL, reply);
      dict_free(reply);
   }
}

static void rrclient_server_cycle_request(const char *event, const char *payload, rrconn_t *connection, void *unused) {
   (void)event;
   (void)payload;
   (void)connection;
   (void)unused;
   rrclient_connection_cycle();
}

static void rrclient_admin_select_profile(const char *event, const char *profile, rrconn_t *unused_connection, void *unused) {
   (void)event;
   (void)unused_connection;
   (void)unused;

   if (profile && *profile && !rrclient_connection_select(profile)) {
      Log(LOG_WARN, "admin", "Cannot select unknown or unavailable server profile %s", profile);
   }
}

static void rrclient_admin_sites_request(const char *event, const char *payload, rrconn_t *unused_connection, void *unused) {
   (void)event;
   (void)unused_connection;
   (void)unused;
   dict *request = payload ? json2dict(payload) : NULL;

   if (!request) {
      Log(LOG_WARN, "admin", "Ignoring malformed GTK server-profile request");

      return;
   }
   const char *request_id = dict_get(request, "request.id", "");

   for (unsigned i = 0;; i++) {
      const char *profile = rrclient_connection_iter(i);

      if (!profile) {
         break;
      }
      rrconn_t *connection = rrclient_connection_find(profile);

      if (!connection || !connection->is_ws || !connection->authenticated) {
         continue;
      }
      dict *site = dict_new();

      if (!site) {
         continue;
      }
      dict_add(site, "request.id", request_id);
      dict_add(site, "profile", profile);
      event_emit_dict("client.admin.site", NULL, site);
      dict_free(site);
   }

   dict *complete = dict_new();

   if (complete) {
      dict_add(complete, "request.id", request_id);
      event_emit_dict("client.admin.sites-complete", NULL, complete);
      dict_free(complete);
   }
   dict_free(request);
}

// Generic ws.msg.talk listener: the specific commands are dispatched by
// ws_handle_talk_msg() into dedicated events (userinfo, join, talk.msg,
// chat.replay, ...). We register a handler so the event system doesn't fire
// NOMATCH for every talk message.
static void rrclient_handle_talk(const char *event, const char *data, rrconn_t *cptr, void *user) {
   Log(LOG_CRAZY, "ws.talk", "ws.msg.talk: %s", (data ? data : "<NULL>"));
}

static const char *rrclient_replay_room(dict *d) {
   const char *room = dict_get(d, "talk.target", NULL);

   if (room && *room) {
      return room;
   }

   if (ui_mode == UI_MODE_TUI) {
      tui_window_t *window = tui_active_window();

      if (window && window->title[0] && strcasecmp(window->title, "status") != 0) {
         return rrclient_window_room(window->title);
      }
   }

   if (frontend_ops()) {
      return frontend_ops()->chat_current_room();
   }

   return NULL;
}

static void rrclient_handle_chat_replay(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      return;
   }

   const char *cmd = dict_get(d, "talk.cmd", NULL);
   const char *room = rrclient_replay_room(d);

   if (room && ui_mode == UI_MODE_TUI) {
      rrclient_tui_room_window(room, true);
   }

   if (room && frontend_ops()) {
      frontend_ops()->chat_room_add(room);
   }

   if (cmd && strcasecmp(cmd, "replay-start") == 0) {
      ui_print(room, "\00304>>>\017 Start of chat replay. \00304<<<\017");
   } else if (cmd && (strcasecmp(cmd, "replay-complete") == 0)) {
      ui_print(room, "\00304>>>\017 Finished chat replay. \00304<<<\017");
   }
   dict_free(d);
}

static void rrclient_handle_nomatch(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data || !*data) {
      return;
   }
   Log(LOG_CRAZY, "ws.nomatch", "Got NOMATCH hit with json: %s", data);

   dict *d = json2dict(data);

   if (!d) {
      Log(LOG_DEBUG, "ws.nomatch", "NOMATCH json unparseable");

      return;
   }

   const char *msg_type = dict_get(d, "msg.type", NULL);
   /* The WebSocket dispatcher publishes ws.msg.* before calling its
    * dedicated protocol route. A missing optional ws.msg.object/property
    * observer is not an unhandled protocol message: both families have
    * registered handlers in ws_routes_cli. Avoid noisy false warnings
    * during catalog snapshots (especially when SrvRouting opens). */
   if (msg_type && (!strcmp(msg_type, "object") ||
                    !strcmp(msg_type, "property"))) {
      dict_free(d);
      return;
   }
   time_t msg_ts = dict_get_time_t(d, "msg.ts", now);

   // Chat commands which have no dedicated event yet; show them in the UI
   if (msg_type && strcasecmp(msg_type, "talk") == 0) {
      const char *cmd = dict_get(d, "talk.cmd", NULL);
      const char *room = rrclient_replay_room(d);

      if (room && ui_mode == UI_MODE_TUI) {
         rrclient_tui_room_window(room, true);
      }

      if (room && frontend_ops()) {
         frontend_ops()->chat_room_add(room);
      }

      if (cmd && strcasecmp(cmd, "replay-start") == 0) {
         ui_print(room, "%s\00304>>>\017 Start of chat replay. \00304<<<\017", get_chat_ts(msg_ts));
      } else if (cmd && (strcasecmp(cmd, "replay-complete") == 0)) {
         ui_print(room, "%s\00304>>>\017 Finished chat replay. \00304<<<\017", get_chat_ts(msg_ts));
      } else {
         Log(LOG_DEBUG, "ws.nomatch", "Unhandled talk cmd:|%s|", (cmd ? cmd : "<NONE>"));
      }
   } else {
      Log(LOG_DEBUG, "ws.nomatch", "Unhandled msg.type:|%s|", (msg_type ? msg_type : "<NONE>"));
   }
   dict_free(d);
}

// Server notices (msg.type notice, e.g. !help output, kick/logout notices).
// Registered so they display instead of falling through to NOMATCH.
static bool callsign_notice_active = false;

static int callsign_field_rank(const char *key) {
   static const char *order[] = {"callsign", "name",   "email",   "address1",          "address2", "county",        "state",        "zip",
                                 "country",  "wgs_84", "heading", "license_effective", "cached",   "cache_fetched", "cache_expiry", NULL};

   for (int i = 0; order[i]; i++) {
      if (strcmp(key, order[i]) == 0) {
         return i;
      }
   }

   return 1000;
}

typedef struct {
   const char *key;
   char *value;
} callsign_field_t;

static int callsign_field_cmp(const void *a, const void *b) {
   const callsign_field_t *fa = a;
   const callsign_field_t *fb = b;
   int ra = callsign_field_rank(fa->key);
   int rb = callsign_field_rank(fb->key);

   if (ra != rb) {
      return ra - rb;
   }

   return strcmp(fa->key, fb->key);
}

static void rrclient_handle_callsign(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   bool done = dict_get_bool(d, "callsign.done", false);
   const char *status = dict_get(d, "callsign.status", NULL);

   if (status || dict_get_bool(d, "callsign.done", false)) {
      if (!callsign_notice_active) {
         callsign_notice_active = true;
         ui_print(NULL, "%s\00308CALLSIGN\017:", get_chat_ts(dict_get_time_t(d, "msg.ts", now)));
      }
   }

   if (status) {
      rrclient_print_callsign_line(status);
   }
   callsign_field_t fields[64] = {0};
   size_t field_count = 0;
   const char *key = NULL;
   char *value = NULL;
   int rank = 0;
   while ((rank = dict_enumerate(d, rank, &key, &value)) >= 0) {
      if (key && value && strncmp(key, "callsign.fields.", 16) == 0 && field_count < 64) {
         fields[field_count].key = key + 16;
         fields[field_count].value = value;
         field_count++;
      }
   }
   qsort(fields, field_count, sizeof(fields[0]), callsign_field_cmp);

   for (size_t i = 0; i < field_count; i++) {
      char line[1152];
      snprintf(line, sizeof(line), "%s: %s", fields[i].key, fields[i].value);
      rrclient_print_callsign_line(line);
   }

   if (done) {
      callsign_notice_active = false;
      dict *completed = dict_new();
      if (completed) {
         dict_add_bool(completed, "done", true);
         event_emit_dict("client.lookup.line", NULL, completed);
         dict_free(completed);
      }
   }
   dict_free(d);
}

static void rrclient_handle_notice(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      return;
   }

   time_t msg_ts = dict_get_time_t(d, "msg.ts", now);
   const char *msg = dict_get(d, "notice.msg", NULL);
   const char *target = dict_get(d, "notice.target", "");
   const char *output = ui_active_window_name();
   /* PARITY: rustyrig-www/js/webui.js notice rendering. */
   if (*target) {
      const char *window = cptr ? rrclient_window_find_for_connection(cptr, target) : NULL;
      output = window ? window : "status";
   }

   if (msg) {
      /* This notice is a bearer credential. Deliver a copy to GTK through its event domain, but avoid JSON serialization or general logging. */
      static const char invitation_prefix[] = "One-time enrollment token (base64, confidential): ";

      if (g_str_has_prefix(msg, invitation_prefix)) {
         const char *token = msg + sizeof(invitation_prefix) - 1;
         size_t token_len = strlen(token);

         if (token_len > 0 && token_len < 8192 && strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") == token_len) {
            event_emit_message(&(rr_event_message_t){.name = "client.ui.mesh.enrollment-token", .sender = "core", .payload = token, .length = token_len + 1});
         }
      }
      bool admin_notice = g_str_has_prefix(msg, "USER: temporary password for ") || g_str_has_prefix(msg, "USER: failed to add ") ||
                          g_str_has_prefix(msg, "USER: account already exists: ") || g_str_has_prefix(msg, "USER: no user slots are available") ||
                          g_str_has_prefix(msg, "USER: administrators cannot create ") ||
                          (g_str_has_prefix(msg, "USER: added ") && strstr(msg, " with temporary password ")) ||
                          g_str_has_prefix(msg, "USER: password changed for ") || g_str_has_prefix(msg, "USER: failed to reset password for ") ||
                          g_str_has_prefix(msg, "USER: failed to change password for ") || g_str_has_prefix(msg, "USER: insufficient privilege to modify ");

      if (admin_notice && cptr) {
         const char *profile = rrclient_connection_name(cptr);
         dict *notice = dict_new();

         if (notice) {
            dict_add(notice, "profile", profile ? profile : "");
            dict_add(notice, "notice.msg", msg);
            event_emit_dict("client.ui.admin.notice", NULL, notice);
            dict_free(notice);
         }
      }

      if (!strncmp(msg, "Rig E-STOP ", 11)) {
         dict *notice = dict_new();

         if (notice) {
            dict_add(notice, "profile", cptr ? rrclient_connection_name(cptr) : "");
            dict_add(notice, "message", msg);
            char *json = dict2json(notice);

            if (json) {
               event_emit("client.estop.notice.owned", NULL, json);
               free(json);
            }
            dict_free(notice);
         }
      }
      // Notices are plain text, one line per notice.
      bool callsign_field = strncmp(msg, "Callsign:", 9) == 0 || strncmp(msg, "Cached:", 7) == 0 || strncmp(msg, "Name:", 5) == 0 ||
                            strncmp(msg, "Class:", 6) == 0 || strncmp(msg, "Grid:", 5) == 0 || strncmp(msg, "WGS-84:", 7) == 0 ||
                            strncmp(msg, "Heading:", 8) == 0 || strncmp(msg, "DXCC:", 5) == 0 || strncmp(msg, "Email:", 6) == 0 ||
                            strncmp(msg, "Address1:", 9) == 0 || strncmp(msg, "Address2:", 9) == 0 || strncmp(msg, "State:", 6) == 0 ||
                            strncmp(msg, "Zip:", 4) == 0 || strncmp(msg, "County:", 7) == 0 || strncmp(msg, "License Effective:", 18) == 0 ||
                            strncmp(msg, "License Expires:", 16) == 0 || strncmp(msg, "Country:", 8) == 0;

      if (strncmp(msg, "200 OK ", 7) == 0) {
         callsign_notice_active = true;
         ui_print(output, "%s\00308NOTICE\017:", get_chat_ts(msg_ts));
         rrclient_print_callsign_line(msg);
      } else if (callsign_field && callsign_notice_active) {
         rrclient_print_callsign_line(msg);

         if (strncmp(msg, "Country:", 8) == 0) {
            callsign_notice_active = false;
         }
      } else {
         callsign_notice_active = false;
         ui_print(output, "%s\00308NOTICE\017: %s", get_chat_ts(msg_ts), msg);
      }
   }
   dict_free(d);
}

static void rrclient_handle_quit(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   const char *masked_ip = "ip.hidden";
   const char *m_user = dict_get(d, "talk.user", NULL);
   const char *m_ip = dict_get(d, "talk.ip", (char *)masked_ip);
   const char *m_reason = dict_get(d, "talk.reason", NULL);
   const char *m_target = dict_get(d, "talk.room", NULL);

   if (!m_target) {
      m_target = ws_authoritative_room();
   }

   time_t m_ts = dict_get_time_t(d, "msg.ts", now);
   const char *s_unknown = "<UNKNOWN>";

   if (!m_user) {
      dict_free(d);

      return;
   }

   ui_print(m_target, "%s* %s (%s) quit from %s: %s", get_chat_ts(m_ts), m_user, m_ip, m_target, m_reason);

   /* PARITY: rustyrig-www/js/webui.chat.js:UserCache.remove; a quit is per session. */
   int sessions = dict_get_int(d, "talk.sessions", 0);
   struct rr_user *current = userlist_find_in_room(m_user, m_target);

   if (sessions > 0) {
      if (current) {
         userlist_update_sessions(m_user, m_target, sessions);
      } else {
         dict *remaining = dict_new();

         if (remaining) {
            dict_add(remaining, "talk.user", m_user);
            dict_add(remaining, "talk.room", m_target);
            dict_add_int(remaining, "talk.sessions", sessions);
            userlist_add_or_update(remaining);
            dict_free(remaining);
         }
      }
   } else if (current) {
      userlist_remove_by_name_room(m_user, m_target);
   }
   dict_free(d);
}

static void rrclient_handle_userinfo(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);
   const char *ptt_room = d ? dict_get(d, "talk.ptt-room", NULL) : NULL;
   const char *selected_room = rrclient_media_active_room();
   bool same_rig =
      !ptt_room || !*ptt_room || !selected_room || !*selected_room || !strcasecmp(ptt_room, selected_room) || ws_room_same_rig(selected_room, ptt_room);

   if (d && (same_rig || !dict_get_bool(d, "talk.tx", false)) && (dict_get_type(d, "talk.tx") != VAL_END)) {
      rrclient_confirm_ptt(dict_get(d, "talk.user", NULL), dict_get(d, "talk.ptt-vfo", NULL), dict_get_bool(d, "talk.tx", false));
   }

   if (!userlist_add_or_update(d)) {
      Log(LOG_CRIT, "rrclient.events", "OOM in userlist_add_or_update");
   }
   dict_free(d);
}

static void rrclient_handle_whois(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      Log(LOG_DEBUG, "ws.whois", "whois reply unparseable");

      return;
   }
   // Flat whois reply from srv.chat.c: talk.username/email/privs/muted/sessions,
   // talk.connected/last_heard (unix ts) and talk.ua. Rendered IRC-style in chat.
   const char *s_none = "(none)";
   const char *s_unknown = "(unknown)";
   const char *username = dict_get(d, "talk.username", s_none);
   const char *email = dict_get(d, "talk.email", s_none);
   const char *privs = dict_get(d, "talk.privs", s_none);
   const char *ua = dict_get(d, "talk.ua", s_unknown);
   const char *output = ui_active_window_name();
   bool muted = dict_get_bool(d, "talk.muted", false);
   time_t connected = dict_get_time_t(d, "talk.connected", 0);
   time_t last_heard = dict_get_time_t(d, "talk.last_heard", 0);
   int sessions = dict_get_int(d, "talk.sessions", 0);

   ui_print(output, "\00310***\017 \002Whois for %s\017", username);
   ui_print(output, "\00310***\017 Email:      %s", email);
   ui_print(output, "\00310***\017 Privileges: %s", privs);
   const char *site_location = dict_get(d, "talk.site-location", NULL);
   const char *site_description = dict_get(d, "talk.site-description", NULL);

   if (site_location) {
      ui_print(output, "\00310***\017 Server location: %s", site_location);
   }

   if (site_description) {
      ui_print(output, "\00310***\017 Server description: %s", site_description);
   }

   if (muted) {
      ui_print(output, "\00310***\017 \00304This user is currently MUTEd. Rigctl is temporarily suspended.\017");
   }

   ui_print(output, "\00310***\017 Sessions:   %d", sessions);
   /* PARITY: rustyrig-www/js/webui.chat.js WHOIS Rooms. */
   const char *rooms = dict_get(d, "talk.rooms", NULL);

   if (rooms) {
      ui_print(output, "\00310***\017 Rooms:      %s", *rooms ? rooms : s_none);
   }

   if (connected > 0) {
      char buf[64];
      struct tm local_tm;

      if (localtime_r(&connected, &local_tm) && strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &local_tm)) {
         ui_print(output, "\00310***\017 Connected:  %s", buf);
      }
   }

   if (last_heard > 0) {
      char buf[64];
      struct tm local_tm;

      if (localtime_r(&last_heard, &local_tm) && strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &local_tm)) {
         ui_print(output, "\00310***\017 Last heard: %s", buf);
      }
   }

   if (dict_get(d, "talk.usage.total-bytes", NULL)) {
      /* PARITY: rustyrig-www/js/webui.chat.js WHOIS quota status. */
      ui_print(output, "\00310***\017 Quotas:     TX remaining %ss (%s); BW %s (warning only)", dict_get(d, "talk.usage.tx-remaining", "0"),
               dict_get_bool(d, "talk.usage.tx-enforced", false) ? "enforced" : "advisory", dict_get(d, "talk.usage.bandwidth-status", "unlimited"));
      ui_print(output, "\00310***\017 Usage:      %s bytes; BW remaining %s bytes; TX %ss; session time %ss", dict_get(d, "talk.usage.total-bytes", "0"),
               dict_get(d, "talk.usage.bandwidth-remaining", "unlimited"), dict_get(d, "talk.usage.tx-seconds", "0"),
               dict_get(d, "talk.usage.session-seconds", "0"));
      ui_print(output, "\00310***\017 Frames:     TX text %s / binary %s; RX text %s / binary %s", dict_get(d, "talk.usage.tx-text-frames", "0"),
               dict_get(d, "talk.usage.tx-binary-frames", "0"), dict_get(d, "talk.usage.rx-text-frames", "0"), dict_get(d, "talk.usage.rx-binary-frames", "0"));
   }
   ui_print(output, "\00310***\017 Client:     %s", ua);
   ui_print(output, "\00310***\017 \002End of WHOIS %s\017", username);

   dict_free(d);
}

/*
 * Initialize the events we care about receiving
 */
// Handlers for generic ws.msg.* events which have no dedicated listener yet;
// registering them keeps the event system from firing NOMATCH for expected
// traffic. The real handling happens in the in-process message handlers.
static void rrclient_handle_ping(const char *event, const char *data, rrconn_t *cptr, void *user) {
   Log(LOG_CRAZY, "ws.ping", "Server ping: %s", (data ? data : "<NULL>"));
}

static void rrclient_handle_logging_in(const char *event, const char *data, rrconn_t *cptr, void *user) {
   Log(LOG_CRAZY, "ws.auth", "Logging in (%zu bytes)", data ? strlen(data) : 0);
}

static void rrclient_handle_media_capab(const char *event, const char *data, rrconn_t *cptr, void *user) {
   Log(LOG_CRAZY, "ws.media", "Media capabilities: %s", (data ? data : "<NULL>"));
}

/* media_sync_audio() emits this notification for the native audio layer. It intentionally carries no JSON payload; registering a listener keeps it out of the
 * generic NOMATCH path, which expects JSON websocket messages. */
static void rrclient_handle_media_changed(const char *event, const char *data, rrconn_t *cptr, void *user) {
   const rr_frontend_ops_t *ops = frontend_ops();

   if (ops && ops->codec_set_active) {
      // Resolve both directions from the selected room/VFO, including NULL
      // (NONE). The last announced channel may belong to another rig.
      ops->codec_set_active(false, rrclient_media_current_codec(false));
      ops->codec_set_active(true, rrclient_media_current_codec(true));
   }
}

static void rrclient_handle_media(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }

   dict *d = json2dict(data);

   if (!d) {
      Log(LOG_DEBUG, "ws.media", "Unparseable media message");

      return;
   }

   gint64 media_begin_us = g_get_monotonic_time();
   rrclient_direct_message(cptr, d);
   gint64 direct_us = g_get_monotonic_time() - media_begin_us;
   const char *cmd = dict_get(d, "media.cmd", NULL);
   gint64 media_dispatch_us = g_get_monotonic_time();

   if (cmd && strcasecmp(cmd, "capab") == 0) {
      const char *codecs = dict_get(d, "media.codecs", NULL);
      Log(LOG_DEBUG, "ws.media", "Server media capabilities: %s", (codecs ? codecs : "<none>"));
   } else if (cmd && strcasecmp(cmd, "isupport") == 0) {
      const char *codecs = dict_get(d, "media.codecs", NULL);
      const char *preferred = dict_get(d, "media.preferred", NULL);
      Log(LOG_INFO, "ws.media", "Negotiated codec: %s (server supports: %s)", (preferred ? preferred : "<none>"), (codecs ? codecs : "<none>"));
   } else if (cmd && strcasecmp(cmd, "available") == 0) {
      // Server is telling us about a subscribable media channel. There is
      // one channel per (subsystem, direction, vfo, rig) - e.g. RX audio
      // for VFO A and B are separate channels on multi-VFO RX rigs.
      const char *uuid = dict_get(d, "media.chan-uuid", NULL);
      uint32_t subsys = dict_get_ulong(d, "media.subsys", 0);
      uint32_t dir = dict_get_ulong(d, "media.dir", RR_BINFRAME_DIR_NA);
      uint32_t vfo = dict_get_ulong(d, "media.vfo", RR_BINFRAME_VFO_NA);
      uint32_t rig = dict_get_ulong(d, "media.rig", RR_BINFRAME_RIG_NA);
      const char *descr = dict_get(d, "media.descr", NULL);

      if (!uuid || !*uuid) {
         Log(LOG_WARN, "ws.media", "Ignoring media.available without channel UUID (subsys 0x%02X, dir %u, VFO %u)", subsys, dir, vfo);
         dict_free(d);

         return;
      }
      // Hand the parsed dict straight to the media layer (no JSON
      // round-trip); it stores the channel and auto-subscribes as needed.

      rrclient_media_available(d, cptr);
      char description[512];
      rrclient_media_description(uuid, description, sizeof(description));
      Log(LOG_DEBUG, "ws.media", "Media channel available: %s", description);
   } else if (cmd && strcasecmp(cmd, "subscribed") == 0) {
      const char *uuid = dict_get(d, "media.chan-uuid", NULL);
      uint32_t stream = dict_get_ulong(d, "media.stream", 0);

      if (!uuid || !*uuid) {
         Log(LOG_WARN, "ws.media", "Ignoring media.subscribed without channel UUID (stream %u)", stream);
         dict_free(d);

         return;
      }

      rrclient_media_subscribed(d, cptr, false);
   } else if (cmd && strcasecmp(cmd, "unsubscribed") == 0) {
      rrclient_media_subscribed(d, cptr, true);
   } else if (cmd && strcasecmp(cmd, "profile") == 0) {
      Log(LOG_INFO, "webcam", "Video profile: %s", dict_get(d, "media.profile", "source"));
   } else if (cmd && strcasecmp(cmd, "chan-remove") == 0) {
      const char *uuid = dict_get(d, "media.chan-uuid", NULL);

      rrclient_media_chan_removed(d);
   } else {
      Log(LOG_DEBUG, "ws.media", "Unhandled media cmd:|%s|", (cmd ? cmd : "<NONE>"));
   }
   gint64 media_elapsed_us = g_get_monotonic_time() - media_begin_us;

   if (media_elapsed_us >= 20000) {
      Log(LOG_WARN, "profile.ws.media", "Slow media handler cmd=%s total=%lldus direct=%lldus operation=%lldus", cmd ? cmd : "(none)",
          (long long)media_elapsed_us, (long long)direct_us, (long long)(g_get_monotonic_time() - media_dispatch_us));
   }
   dict_free(d);
}

static void rrclient_server_selected(const char *event, const char *data, rrconn_t *cptr, void *user) {
   dict *profile = dict_new();

   if (profile) {
      dict_add(profile, "profile", data ? data : "");
      event_emit_dict("client.admin.profile", NULL, profile);
      dict_free(profile);
   }

   if (!rrclient_present_context()) {
      return;
   }
   userlist_sort();
   rrclient_update_connection_ui(ws_connected);
   tui_refresh_sb_online();
   vfo_update_ui();

   if (frontend_ops()) {
      if (frontend_ops()->userlist_redraw) {
         frontend_ops()->userlist_redraw();
      }
      rrclient_notify_ptt_online(cptr && cptr->is_ws && ws_connected == 1);
   }
}

static void rrclient_handle_domain_identity(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)unused;

   if (!data || !connection || !connection->authenticated) {
      return;
   }
   dict *identity = json2dict(data);

   if (!identity) {
      return;
   }
   const char *domain = dict_get(identity, "domain.name", "");
   const char *station = dict_get(identity, "domain.station", "");

   if (rrclient_connection_expected_node_matches(connection, station, domain)) {
      const char *uuid = dict_get(identity, "domain.server", "");
      rrclient_connection_set_identity(connection, domain, uuid);
      rrclient_connection_learn_expected_node(connection, station, domain, uuid);
      rrclient_connection_pin_verified_identity(connection, station, domain, uuid);
   }
   dict_free(identity);
}

/* GTK navigation is a command to the core, not a GTK-thread core call. */
static void rrclient_ui_chat_link_join(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rrclient_ui_chat_link_t)) {
      return;
   }
   const rrclient_ui_chat_link_t *request = message->payload;

   if (!memchr(request->room, '\0', sizeof(request->room)) || !memchr(request->server, '\0', sizeof(request->server)) || request->room[0] != '#') {
      return;
   }

   if (!request->server[0] || rrclient_connection_select(request->server)) {
      char command[] = "/join";
      char *args[] = {command, (char *)request->room};
      cmd_join(2, args);
   }
}

/* Emergency-stop requests cross into core as copied JSON. Never send transport commands from the GTK thread. */
static void rrclient_estop_send(void *arg);
static void rrclient_estop_core(const char *event, const char *payload, rrconn_t *ignored, void *unused) {
   (void)event;
   (void)ignored;
   (void)unused;
   dict *d = payload ? json2dict(payload) : NULL;

   if (!d) {
      return;
   }
   const char *profile = dict_get(d, "profile", "");
   rrconn_t *conn = rrclient_connection_find(profile);
   bool sent = false;

   if (conn && conn->authenticated && conn->is_ws) {
      rrclient_connection_dispatch(conn, rrclient_estop_send, d);
      sent = dict_get_bool(d, "sent", false);
   }
   char *response = g_strdup_printf("%s|%s", profile, sent ? "sent" : "offline");
   event_emit("client.estop.send-status", NULL, response);
   g_free(response);
   dict_free(d);
}

static void rrclient_estop_send(void *arg) {
   dict *d = arg;

   if (!rrclient_connection_context()) {
      return;
   }
   dict *message = dict_new();
   dict_add(message, "msg.type", "talk");
   dict_add(message, "talk.cmd", "admin");
   dict_add(message, "talk.action", dict_get(d, "action", ""));
   dict_add(message, "talk.target", dict_get(d, "room", ""));
   bool sent = ws_send_dict(NULL, rrclient_connection_context(), message, WEBSOCKET_OP_TEXT);
   dict_add(d, "sent", sent ? "true" : "false");
   dict_free(message);
}

static void locator_collect(void *arg) {
   rrclient_locator_snapshot_t *snap = arg;
   const char *room = rrclient_media_active_room();
   char active = vfo_state_get_active();

   if (!room || !*room || !rrclient_media_vfo_uuid(room, active)) {
      return;
   }
   const char *profile = rrclient_selected_server();
   (void)profile;
   snap->vfo = active;
   g_strlcpy(snap->room, room, sizeof(snap->room));
   char vfo[2] = {active, 0};
   snap->frequency = vfo_state_get_long(vfo, "cat.state.freq", 0);
   snap->width = vfo_state_get_long(vfo, "cat.state.width", 0);
   g_strlcpy(snap->mode, vfo_state_get(vfo, "cat.state.mode", ""), sizeof(snap->mode));
   const char *grid = vfo_state_get(vfo, "cat.state.gridsquare", NULL);

   if (!grid || !*grid) {
      grid = vfo_state_get(vfo, "cat.state.grid", "");
   }
   g_strlcpy(snap->grid, grid ? grid : "", sizeof(snap->grid));
   const char *watts = vfo_state_get(vfo, "cat.state.tx-power-watts", NULL);
   snap->watts = watts ? g_ascii_strtod(watts, NULL) : 0;

   for (const struct rr_user *u = global_userlist; u; u = u->next) {
      if (u->is_ptt && u->ptt_vfo == active && !strcasecmp(u->ptt_room, room)) {
         snap->transmitting = true;
         g_strlcpy(snap->holder, u->name, sizeof(snap->holder));
         break;
      }
   }

   snap->online = true;
}

static void locator_snapshot_core(const char *event, const char *previous, rrconn_t *ignored, void *unused) {
   (void)event;
   (void)ignored;
   (void)unused;
   rrclient_locator_snapshot_t snap = {0};
   const char *preferred = rrclient_selected_server();

   for (unsigned pass = 0; pass < 3 && !snap.online; pass++) {
      for (unsigned i = 0;; i++) {
         const char *profile = pass == 0 ? preferred : pass == 1 ? previous : rrclient_connection_iter(i);

         if (!profile || !*profile) {
            break;
         }
         rrconn_t *conn = rrclient_connection_find(profile);

         if (conn && conn->authenticated && conn->is_ws && rrclient_connection_state(profile) == 1) {
            rrclient_locator_snapshot_t candidate = {0};
            rrclient_connection_dispatch(conn, locator_collect, &candidate);

            if (candidate.online) {
               snap = candidate;
               g_strlcpy(snap.profile, profile, sizeof(snap.profile));
               break;
            }
         }

         if (pass != 2) {
            break;
         }
      }
   }

   // Append only copied source inventory; readers on GTK must never access live RX routes.
   g_strlcpy(snap.recording_user, login_user ? login_user : "", sizeof(snap.recording_user));
   struct rrclient_rx_stream streams[32] = {0};
   size_t count = audio_rx_streams(streams, G_N_ELEMENTS(streams));
   size_t used = 0;

   for (size_t i = 0; i < MIN(count, G_N_ELEMENTS(streams)); i++) {
      if (streams[i].output == 'M') {
         continue;
      }
      int written = g_snprintf(snap.recording_sources + used, sizeof(snap.recording_sources) - used, "%s%s|%s|%s|%c", used ? ";" : "", streams[i].server,
                               streams[i].room, streams[i].id, streams[i].output);

      if (written < 0 || (size_t)written >= sizeof(snap.recording_sources) - used) {
         break;
      }
      used += (size_t)written;
   }

   event_emit_binary(RRCLIENT_LOCATOR_SNAPSHOT_EVENT, NULL, &snap, sizeof(snap));
}

/* Collect a VFO without changing active rig, media selection or chat tabs. */
static const dict *panel_vfo_observation(const char *uuid, const char *name) {
   const dict *d = rrclient_object_property(uuid, name);
   return d && dict_get_bool((dict *)d, "property.known", false) &&
          dict_get_bool((dict *)d, "property.available", false) ? d : NULL;
}
static bool panel_vfo_collect(rrclient_vfo_panel_state_t *out, const char *room, char letter) {
   if (!room || !*room || strlen(room) >= sizeof(out->target.room) || letter < 'A' || letter > 'Z' ||
       !rrclient_room_is_joined(room) || rrclient_room_offline(room)) return false;
   uint32_t frequency = 0;
   const char *sdr_mode = NULL;
   out->sdr = rrclient_media_sdr_vfo(room, NULL, 0, &frequency, NULL, &sdr_mode);
   if (out->sdr && letter != 'A') return false;
   const char *uuid = out->sdr ? NULL : rrclient_media_vfo_uuid(room, letter);
   if (!out->sdr && (!uuid || strlen(uuid) != 36)) return false;
   if (uuid) {
      const dict *descriptor = rrclient_object_descriptor(uuid);
      if (!descriptor || strcmp(dict_get((dict *)descriptor, "object.type", ""), "vfo") ||
          !dict_get_bool((dict *)descriptor, "object.enabled", true)) return false;
      g_strlcpy(out->target.uuid, uuid, sizeof(out->target.uuid));
   }
   g_strlcpy(out->target.room, room, sizeof(out->target.room));
   out->target.vfo = letter;
   out->tx_control = !out->sdr && rrclient_room_tx_control(room);
   uint32_t mask = rrclient_room_rx_tuning_mask(room);
   out->tunable = (out->sdr && rrclient_room_rx_tunable(room)) || ((out->tx_control || rrclient_room_rx_tunable(room)) &&
                   (!mask || (mask & (UINT32_C(1) << (letter - 'A')))));
   out->width = out->power = -1;
   if (out->sdr) {
      out->frequency = frequency;
      g_strlcpy(out->mode, sdr_mode ? sdr_mode : "", sizeof(out->mode));
   } else {
      const dict *freq = panel_vfo_observation(uuid, "frequency");
      const dict *mode = panel_vfo_observation(uuid, "mode");
      const dict *width = panel_vfo_observation(uuid, "width");
      out->frequency = freq ? dict_get_ullong((dict *)freq, "property.value", 0) : 0;
      out->width = width ? dict_get_int((dict *)width, "property.value", -1) : -1;
      g_strlcpy(out->mode, mode ? dict_get((dict *)mode, "property.value", "") : "", sizeof(out->mode));
      if (!strcasecmp(room, rrclient_media_active_room())) {
         char vfo[] = {letter, 0};
         out->power = vfo_state_get_long(vfo, "cat.state.tx-power-percent", -1);
      }
      for (const struct rr_user *u = global_userlist; u; u = u->next) {
         if (u->is_ptt && ws_room_same_rig(room, u->ptt_room)) {
            out->transmitting = true;
            break;
         }
      }
   }
   out->active = rrclient_context_is_selected() &&
                 !strcasecmp(room, rrclient_media_active_room()) && letter == rrclient_room_active_vfo(room);
   return true;
}
typedef struct {
   const char *profile;
   GArray *rows;
} panel_vfo_collect_context_t;
static void panel_vfo_collect_server(void *arg) {
   panel_vfo_collect_context_t *ctx = arg;
   for (unsigned i = 0; ctx->rows->len < RRCLIENT_VFO_PANEL_TARGET_MAX; i++) {
      const char *room = rrclient_room_iter(i);
      if (!room) break;
      if (!strcmp(room, "&local-sdr")) continue;
      uint32_t mask = rrclient_room_vfo_mask(room);
      if (!mask && rrclient_media_sdr_vfo(room, NULL, 0, NULL, NULL, NULL)) mask = 1;
      if (!mask) continue;
      for (unsigned bit = 0; bit < 26 && ctx->rows->len < RRCLIENT_VFO_PANEL_TARGET_MAX; bit++) {
         if (!(mask & (UINT32_C(1) << bit))) continue;
         rrclient_vfo_panel_state_t row = {0};
         if (!panel_vfo_collect(&row, room, 'A' + bit)) continue;
         g_strlcpy(row.target.profile, ctx->profile, sizeof(row.target.profile));
         g_array_append_val(ctx->rows, row);
      }
   }
}
static void panel_vfo_snapshot_core(const char *event, const char *data, rrconn_t *ignored, void *unused) {
   (void)event; (void)data; (void)ignored; (void)unused;
   GArray *rows = g_array_new(FALSE, FALSE, sizeof(rrclient_vfo_panel_state_t));
   for (unsigned i = 0; i < 26; i++) {
      rr_local_bridge_ui_state_t state = {0};
      char vfo = 'A' + i;
      if (!rrclient_local_bridge_ui_state_vfo(vfo, &state) || !state.connected) continue;
      rrclient_vfo_panel_state_t row = {.local = true, .sdr = true, .tunable = true, .frequency = state.frequency_hz, .power = -1, .width = -1};
      g_strlcpy(row.target.room, "&local-sdr", sizeof(row.target.room));
      row.target.vfo = vfo;
      row.active = !strcasecmp(rrclient_media_active_room(), "&local-sdr") && vfo == rrclient_room_active_vfo("&local-sdr");
      g_strlcpy(row.mode, state.mode, sizeof(row.mode));
      g_array_append_val(rows, row);
   }
   for (unsigned i = 0; rows->len < RRCLIENT_VFO_PANEL_TARGET_MAX; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) break;
      if (strlen(profile) >= sizeof(((rrclient_vfo_panel_target_t *)0)->profile)) continue;
      rrconn_t *conn = rrclient_connection_find(profile);
      if (!conn || !conn->is_ws || !conn->authenticated || rrclient_connection_state(profile) != 1) continue;
      panel_vfo_collect_context_t ctx = {.profile = profile, .rows = rows};
      rrclient_connection_dispatch(conn, panel_vfo_collect_server, &ctx);
   }
   /* A zero-row snapshot is still delivered, to disable offline controls. */
   if (!rows->len) {
      rrclient_vfo_panel_state_t empty = {0};
      g_array_append_val(rows, empty);
   }
   event_emit_binary(RRCLIENT_VFO_PANELS_SNAPSHOT, NULL, rows->data, rows->len * sizeof(rrclient_vfo_panel_state_t));
   g_array_unref(rows);
}
typedef struct {
   rrclient_vfo_panel_control_t request;
   bool sent;
} panel_vfo_command_context_t;
static void panel_vfo_command_server(void *arg) {
   panel_vfo_command_context_t *ctx = arg;
   const rrclient_vfo_panel_control_t *r = &ctx->request;
   const rrclient_vfo_panel_target_t *t = &r->target;
   rrclient_vfo_panel_state_t state = {0};
   if (!panel_vfo_collect(&state, t->room, t->vfo) || strcmp(state.target.uuid, t->uuid) || state.transmitting) return;
   rrconn_t *conn = rrclient_connection_context();
   char vfo[] = {t->vfo, 0};
   if (state.sdr) {
      if (!state.tunable) return;
      if (r->action == RR_VFO_PANEL_FREQUENCY && r->number <= UINT32_MAX)
         ctx->sent = rrclient_media_sdr_tune(t->room, (uint32_t)r->number, NULL);
      else if (r->action == RR_VFO_PANEL_MODE)
         ctx->sent = rrclient_media_sdr_tune(t->room, (uint32_t)state.frequency, r->value);
      return;
   }
   if (r->action == RR_VFO_PANEL_POWER && state.tx_control && r->number >= 1 && r->number <= 100) {
      dict *d = dict_new();
      if (d) {
         dict_add(d, "msg.type", "cat");
         dict_add(d, "cat.cmd", "power");
         dict_add(d, "cat.room", t->room);
         dict_add(d, "cat.vfo", vfo);
         dict_add_int(d, "cat.power", (int)r->number);
         dict_add(d, "cat.power-unit", "percent");
         ctx->sent = ws_send_dict(NULL, conn, d, WEBSOCKET_OP_TEXT);
         dict_free(d);
      }
   } else if (state.tunable) {
      if (r->action == RR_VFO_PANEL_FREQUENCY && r->number && r->number <= LONG_MAX)
         ctx->sent = ws_send_freq_cmd_in_room(conn, vfo, (long)r->number, t->room);
      else if (r->action == RR_VFO_PANEL_MODE && r->value[0])
         ctx->sent = ws_send_mode_cmd_in_room(conn, vfo, r->value, t->room);
      else if (r->action == RR_VFO_PANEL_WIDTH && r->value[0])
         ctx->sent = ws_send_width_cmd_in_room(conn, vfo, r->value, t->room);
   }
}
static void panel_vfo_control_core(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message->payload || message->length != sizeof(rrclient_vfo_panel_control_t)) return;
   panel_vfo_command_context_t ctx = {0};
   memcpy(&ctx.request, message->payload, sizeof(ctx.request));
   rrclient_vfo_panel_control_t *r = &ctx.request;
   rrclient_vfo_panel_target_t *t = &r->target;
   if (!memchr(t->profile, 0, sizeof(t->profile)) || !memchr(t->room, 0, sizeof(t->room)) ||
       !memchr(t->uuid, 0, sizeof(t->uuid)) || !memchr(r->value, 0, sizeof(r->value)) || t->vfo < 'A' || t->vfo > 'Z') return;
   if (!t->profile[0] && !strcmp(t->room, "&local-sdr") && !t->uuid[0]) {
      rr_local_bridge_ui_state_t local = {0};
      if (rrclient_local_bridge_ui_state_vfo(t->vfo, &local) && local.connected) {
         if (r->action == RR_VFO_PANEL_FREQUENCY && r->number)
            ctx.sent = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_FREQUENCY, t->vfo, r->number, NULL);
         else if (r->action == RR_VFO_PANEL_MODE && r->value[0])
            ctx.sent = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_MODE, t->vfo, 0, r->value);
      }
   } else if (t->profile[0]) {
      rrconn_t *conn = rrclient_connection_find(t->profile);
      if (conn && conn->is_ws && conn->authenticated && rrclient_connection_state(t->profile) == 1)
         rrclient_connection_dispatch(conn, panel_vfo_command_server, &ctx);
   }
   if (!ctx.sent)
      Log(LOG_WARN, "vfo.panel", "Control refused or unavailable for %s / %s VFO %c", t->profile, t->room, t->vfo);
}

void rrclient_register_events(void) {
   event_on_domain_token(RRCLIENT_VFO_PANELS_REQUEST, panel_vfo_snapshot_core, NULL, "core");
   event_on_message_domain_token(RRCLIENT_VFO_PANEL_CONTROL, panel_vfo_control_core, NULL, "core");
   event_on_domain_token(RRCLIENT_LOCATOR_REQUEST_EVENT, locator_snapshot_core, NULL, "core");
   event_on_domain_token("client.estop.send-request", rrclient_estop_core, NULL, "core");
   rr_event_token_t link_token = event_on_message_domain_token(RRCLIENT_UI_CHAT_LINK_EVENT, rrclient_ui_chat_link_join, NULL, "core");

   if (!link_token) {
      Log(LOG_WARN, "core.event", "Unable to subscribe to GTK room-link navigation");
   }
   event_on("client.server.selected", rrclient_server_selected, NULL);
   event_on("client.server.status.close", ui_server_status_close, NULL);
   rrclient_objects_register_events();
   rrclient_files_register();
   audio_recording_events_init();
   rrclient_direct_register_events();
   rrclient_dcc_register_events();
   rrclient_media_register_events();
   rrclient_wsjtx_init();

   // XXX: We need to sort this according to profiling results
   event_on("NOMATCH", rrclient_handle_nomatch, NULL);
   event_on("alert", rrclient_handle_alert, NULL);
   event_on("ws.msg.domain", rrclient_handle_domain_identity, NULL);
   event_on("auth.error", rrclient_handle_autherr, NULL);
   rrclient_irc_register_events();
   event_on("authorized", rrclient_handle_connection, NULL);
   event_on("cat.cmd", rrclient_handle_catcmd, NULL);
   event_on("chat.replay", rrclient_handle_chat_replay, NULL);
   event_on("connected", rrclient_handle_connection, NULL);
   event_on("connecting", rrclient_handle_connection, NULL);
   event_on("disconnected", rrclient_handle_connection, NULL);
   event_on("irc.disconnected", rrclient_handle_connection, NULL);
   event_on("error", rrclient_handle_connection, NULL);
   event_on("http.error", rrclient_handle_connection, NULL);
   event_on("protocol.backpressure", rrclient_backpressure, NULL);
   event_on("join", rrclient_handle_join, NULL);
   event_on("log", rrclient_handle_log, NULL);
   event_on("logging-in", rrclient_handle_logging_in, NULL);
   event_on("media.capab", rrclient_handle_media_capab, NULL);
   event_on("client.media.changed", rrclient_handle_media_changed, NULL);
   event_on("callsign.line", rrclient_handle_callsign, NULL);
   event_on("privmsg", rrclient_handle_talk_msg, NULL);
   event_on("part", rrclient_handle_part, NULL);
   event_on("room.state", rrclient_handle_room_state, NULL);
   event_on("room.list", rrclient_handle_room_list, NULL);
   event_on("room.vfo", rrclient_handle_room_vfo, NULL);
   event_on("room.vfo-list", rrclient_handle_room_vfo_list, NULL);
   event_on("room.topic", rrclient_handle_room_topic, NULL);
   event_on("room.deleted", rrclient_handle_room_deleted, NULL);
   event_on("quit", rrclient_handle_quit, NULL);
   event_on("talk.msg", rrclient_handle_talk_msg, NULL);
   event_on("talk.typing", rrclient_typing_event, NULL);
   event_on("disconnected", rrclient_typing_event, NULL);
   event_on("userinfo", rrclient_handle_userinfo, NULL);
   event_on("whois", rrclient_handle_whois, NULL);
   event_on("ws.msg.auth", rrclient_handle_auth, NULL);
   event_on("client.objects.changed", rrclient_handle_object_observation, NULL);
   event_on("ws.msg.cat", rrclient_handle_cat, NULL);
   event_on("ws.msg.hello", rrclient_handle_hello, NULL);
   event_on("ws.msg.media", rrclient_handle_media, NULL);

   // this is where notices in the client come from
   event_on("notice.msg", rrclient_handle_notice, NULL);
   event_on("supervise.result", rrclient_supervision_result, NULL);
   event_on("admin.result", rrclient_handle_admin_result, NULL);
   event_on("ws.msg.sdr", rrclient_handle_sdr_result, NULL);
   event_on_domain_token("client.admin.command-request", rrclient_handle_admin_command_request, NULL, "core");
   event_on_domain_token("client.admin.profile-request", rrclient_admin_profile_request, NULL, "core");
   event_on_domain_token("client.admin.select-profile", rrclient_admin_select_profile, NULL, "core");
   event_on_domain_token("client.server.cycle-request", rrclient_server_cycle_request, NULL, "core");
   event_on_domain_token("client.admin.sites-request", rrclient_admin_sites_request, NULL, "core");
   event_on("ws.msg.ping", rrclient_handle_ping, NULL);
   event_on("ws.msg.ptt.tot-expired", rrclient_handle_ptt_tot, NULL);
   event_on("ws.msg.talk", rrclient_handle_talk, NULL);
   event_on("ws.talk.msg", rrclient_handle_talk_msg, NULL);
}
