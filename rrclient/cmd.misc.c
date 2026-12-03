#include <rrclient/config.layers.h>
//
// rrclient/cmd.misc.c: unsorted commands
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <rrclient/database.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <fnmatch.h>
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <fcntl.h>
#include <ctype.h>
#include <time.h>
#include <termios.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <librustyaxe/core.h>
#include <librustyaxe/maidenhead.h>
#include <librustyaxe/event-bus.h>
#include <librustyui/tui.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/connman.h>
#include <rrclient/audio.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/cmd.h>
#include <rrclient/frontend.h>
#include <rrclient/ui.h>

extern bool dying;
extern time_t now;
extern bool syslog_clear(void);
extern const char *server_name; // remove this (connman.c)

extern const char *config_file;
extern dict *cfg;
extern dict *default_cfg;
extern defconfig_t defcfg[];
void rrclient_print_callsign_line(const char *line);

static const char *cmd_set_type_name(defconfig_type_t type) {
   switch (type) {
      case DEFCONFIG_BOOL: {
         return "bool";
      }
      case DEFCONFIG_INT: {
         return "int";
      }
      case DEFCONFIG_UINT: {
         return "uint";
      }
      case DEFCONFIG_FLOAT: {
         return "float";
      }
      case DEFCONFIG_PATH: {
         return "path";
      }
      case DEFCONFIG_PASSWORD: {
         return "password";
      }
      case DEFCONFIG_ENUM: {
         return "enum";
      }
      case DEFCONFIG_STRING:
      default: {
         return "string";
      }
   }
}

static bool cmd_set_matches(const char *pattern, const char *key) {
   if (!pattern || !*pattern) {
      return true;
   }

   return (strchr(pattern, '*') || strchr(pattern, '?'))
      ? fnmatch(pattern, key, 0) == 0 : strcmp(pattern, key) == 0;
}

static bool cmd_set_has_key(char **keys, size_t count, const char *key) {
   for (size_t i = 0 ; i < count ; i++) {
      if (strcmp(keys[i], key) == 0) {
         return true;
      }
   }

   return false;
}

static int cmd_set_key_cmp(const void *a, const void *b) {
   const char *const *ka = a;
   const char *const *kb = b;

   return strcmp(*ka, *kb);
}

static void cmd_set_print_key(const char *key) {
   const defconfig_t *def = cfg_defconfig_find(key);
   const char *value = cfg ? dict_get(cfg, key, NULL) : NULL;

   if (!value && default_cfg) {
      value = dict_get(default_cfg, key, NULL);
   }

   if (!value) {
      value = "(unset)";
   }

   ui_print(ui_active_window_name(), "%s%s = %s \00314[%s%s]\017", def ? "" : "* ", key, value, def ? cmd_set_type_name(def->type) : "custom", def && def->help
      ? "; " : "", def && def->help ? def->help : "");
}

static bool cmd_set_list(const char *pattern) {
   char **keys = NULL;
   size_t count = 0;
   size_t capacity = 0;
   const char *key = NULL;
   char *value = NULL;
   int rank = 0;

   /* cfg contains user-defined keys, including keys with no defconfig entry. */
   while (cfg && (rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (!cmd_set_matches(pattern, key) || cmd_set_has_key(keys, count, key)) {
         continue;
      }

      if (count == capacity) {
         size_t next = capacity ? capacity * 2 : 64;
         char **grown = realloc(keys, next * sizeof(*keys));

         if (!grown) {
            free(keys);

            return false;
         }
         keys = grown;
         capacity = next;
      }
      keys[count++] = (char *)key;
   }

   /* Include effective defaults not copied into cfg by the loader. */
   for (size_t i = 0 ; defcfg[i].key ; i++) {
      const char *defkey = defcfg[i].key;
      const char *defvalue = default_cfg ? dict_get(default_cfg, defkey, NULL) : NULL;

      if (!defvalue || !cmd_set_matches(pattern, defkey) || cmd_set_has_key(keys, count, defkey)) {
         continue;
      }

      if (count == capacity) {
         size_t next = capacity ? capacity * 2 : 64;
         char **grown = realloc(keys, next * sizeof(*keys));

         if (!grown) {
            free(keys);

            return false;
         }
         keys = grown;
         capacity = next;
      }
      keys[count++] = (char *)defkey;
   }

   if (count > 1) {
      qsort(keys, count, sizeof(*keys), cmd_set_key_cmp);
   }

   for (size_t i = 0 ; i < count ; i++) {
      cmd_set_print_key(keys[i]);
   }

   if (!count && pattern && *pattern && !strchr(pattern, '*') && !strchr(pattern, '?') && cfg_defconfig_find(pattern)) {
      /* A known key may intentionally have no value (for example an optional site setting).  /set key should still explain that key and show it as unset rather
       * than reporting it as unknown. */
      cmd_set_print_key(pattern);
      count = 1;
   }

   if (!count) {
      ui_print(ui_active_window_name(), "\00308No configuration keys match '%s'\017", (pattern && *pattern) ? pattern : "*");
   }
   free(keys);

   return true;
}

bool cmd_set(int argc, char **args) {
   if (argc < 2 || !args[1] || !*args[1]) {
      return cmd_set_list(NULL) ? false : true;
   }

   if (argc < 3 || !args[2]) {
      return cmd_set_list(args[1]) ? false : true;
   }
   char value[512] = "";

   for (int i = 2 ; i < argc ; i++) {
      if (i > 2) {
         strlcat(value, " ", sizeof(value));
      }
      strlcat(value, args[i] ? args[i] : "", sizeof(value));
   }

   const defconfig_t *def = cfg_defconfig_find(args[1]);

   if (!def) {
      ui_print(ui_active_window_name(), "\00304Unknown configuration key: %s\017", args[1]);

      return false;
   }

   if (!cfg_set_value(args[1], value)) {
      ui_print(ui_active_window_name(), "\00304Invalid value for %s\017", args[1]);

      return false;
   }
   ui_print(ui_active_window_name(), "\00303Set %s = %s\017", args[1], cfg_get(args[1]));

   return false;
}

/* Both the server and the local client use one canonical lookup config.
 * Do not feed the helper an unrelated rrclient.cfg or rrserver.cfg: it
 * contains sections that the standalone helper cannot parse. */
static const char *lookup_config_path(void) {
   const char *shared="/etc/rustyrig/callsign-lookup.cfg";
   if(access(shared,R_OK)==0)return shared;
   /* Developer builds run straight from the source tree. */
   const char *source="config/callsign-lookup.cfg";
   return access(source,R_OK)==0?source:NULL;
}

/* Run the local callsign helper without invoking a shell.  Callsign and grid input is user supplied, so constructing a command string for popen() would turn an
 * otherwise harmless lookup into command injection. */
static bool run_local_lookup(const char *program, const char *config, const char *query, bool grid, bool no_cache) {
   if (!program || !*program || !config || !*config || !query || !*query) {
      return false;
   }

   int output_pipe[2];

   if (pipe(output_pipe) != 0) {
      return false;
   }

   pid_t child = fork();

   if (child < 0) {
      close(output_pipe[0]);
      close(output_pipe[1]);

      return false;
   }

   if (child == 0) {
      close(output_pipe[0]);

      if (dup2(output_pipe[1], STDOUT_FILENO) < 0 || dup2(output_pipe[1], STDERR_FILENO) < 0) {
         _exit(126);
      }
      close(output_pipe[1]);
      // Keep the configured absolute/relative path behavior, while also
      // preserving the old popen() behavior for a bare helper name by using
      // PATH lookup when no directory component was configured.
      bool has_dir = strchr(program, '/') != NULL;

      if (grid) {
         if (has_dir) {
            execl(program, program, "-q", "-f", config, "-g", query, (char *)NULL);
         } else {
            execlp(program, program, "-q", "-f", config, "-g", query, (char *)NULL);
         }
      } else {
         if (has_dir) {
            if (no_cache) {
               execl(program, program, "-q", "-f", config, "-n", query, (char *)NULL);
            } else {
               execl(program, program, "-q", "-f", config, query, (char *)NULL);
            }
         } else {
            if (no_cache) {
               execlp(program, program, "-q", "-f", config, "-n", query, (char *)NULL);
            } else {
               execlp(program, program, "-q", "-f", config, query, (char *)NULL);
            }
         }
      }
      dprintf(STDERR_FILENO, "callsign lookup exec failed for %s: %s\n", program, strerror(errno));
      _exit(127);
   }

   close(output_pipe[1]);
   FILE *output = fdopen(output_pipe[0], "r");

   if (!output) {
      close(output_pipe[0]);
      (void)waitpid(child, NULL, 0);

      return false;
   }

   char line[1024];
   while (fgets(line, sizeof(line), output)) {
      line[strcspn(line, "\r\n")] = '\0';

      if (*line && strncmp(line, "+NOTICE ", 8) != 0 &&
         strncmp(line, "+OK ", 4) != 0 &&
         strncmp(line, "+PROTO ", 7) != 0 &&
         strncmp(line, "+GOODBYE", 8) != 0 && strcmp(line, "+EOR") != 0 && line[0] != '[' && line[0] != '<' && strncmp(line, "==", 2) != 0) {
         rrclient_print_callsign_line(line);
      }
   }
   fclose(output);
   int status=0;
   bool success=waitpid(child,&status,0)>=0 &&
      WIFEXITED(status) && WEXITSTATUS(status)==0;
   dict *completed=dict_new();
   if(completed) {
      dict_add_bool(completed,"done",true);
      dict_add_bool(completed,"success",success);
      event_emit_dict("client.lookup.line",NULL,completed);
      dict_free(completed);
   }
   return success;
}

bool cmd_qrz(int argc, char **args) {
   bool no_cache = argc == 3 && args[2] && strcasecmp(args[2], "nocache") == 0;

   if ((argc != 2 && !no_cache) || (argc == 3 && !no_cache) || !args[1] || !args[1][0]) {
      ui_print(ui_active_window_name(), "Usage: /qrz CALLSIGN [NOCACHE]");

      return true;
   }

   for (const unsigned char *p = (const unsigned char *)args[1] ; *p ; p++) {
      if (!isalnum(*p) && *p != '-' && *p != '/' && *p != '.') {
         ui_print(ui_active_window_name(), "Invalid callsign: %s", args[1]);

         return true;
      }
   }

   char *program = cfg_get_path("callsign-lookup:path");
   const char *qrz_user = cfg_get("callsign-lookup:qrz-username");
   const char *qrz_pass = cfg_get("callsign-lookup:qrz-password");

   if (!qrz_user || !*qrz_user || !qrz_pass || !*qrz_pass) {
      if (!rrclient_connection_context()) {
         ui_print(ui_active_window_name(), "Callsign lookup is not configured locally and the server is disconnected");
         free(program);

         return true;
      }
      dict *request = dict_new();
      dict_add(request, "msg.type", "talk");
      dict_add(request, "talk.cmd", "qrz");
      char request_data[256];
      snprintf(request_data, sizeof(request_data), "%s%s", args[1], no_cache ? " NOCACHE" : "");
      dict_add(request, "talk.data", request_data);
      ws_send_dict(NULL, rrclient_connection_context(), request, WEBSOCKET_OP_TEXT);
      dict_free(request);
      ui_print(ui_active_window_name(), "Asking the server to look up %s", args[1]);
      free(program);

      return false;
   }

   const char *lookup_config=lookup_config_path();
   if (!program || !*program || !lookup_config) {
      ui_print(ui_active_window_name(), "Callsign lookup is not configured locally");
      free(program);

      return true;
   }

   bool lookup_ok = run_local_lookup(program, lookup_config, args[1], false, no_cache);
   free(program);

   if (!lookup_ok) {
      ui_print(ui_active_window_name(), "Callsign lookup failed for %s", args[1]);

      return true;
   }

   return false;
}

bool cmd_grid(int argc, char **args) {
   if (argc != 2 || !args[1] || !args[1][0]) {
      ui_print(ui_active_window_name(), "Usage: /grid GRID|LAT,LON");

      return true;
   }

   for (const unsigned char *p = (const unsigned char *)args[1] ; *p ; p++) {
      if (!isalnum(*p) && *p != '-' && *p != '.' && *p != ',' && *p != '+' && *p != ' ') {
         ui_print(ui_active_window_name(), "Invalid grid or coordinates: %s", args[1]);

         return true;
      }
   }

   /* Coordinate/grid conversion is a librustyaxe utility, not a QRZ
    * request. It must work offline even with no helper installed. */
   rr_location_t location;
   bool coordinates=strchr(args[1],',')!=NULL;
   if(rr_location_resolve(coordinates?args[1]:NULL,
      coordinates?NULL:args[1],&location)) {
      if(coordinates)
         ui_print(ui_active_window_name(),
            "Grid square: %s (%.6f, %.6f)",
            location.locator,location.latitude,location.longitude);
      else
         ui_print(ui_active_window_name(),
            "Grid %s: approximate center %.6f, %.6f",
            args[1],location.latitude,location.longitude);
      return false;
   }
   if(coordinates) {
      ui_print(ui_active_window_name(),"Invalid latitude,longitude: %s",args[1]);
      return true;
   }

   char *program = cfg_get_path("callsign-lookup:path");

   const char *lookup_config=lookup_config_path();
   if (!program || !*program || !lookup_config) {
      if (!rrclient_connection_context()) {
         ui_print(ui_active_window_name(), "Callsign lookup is not configured locally and the server is disconnected");
         free(program);

         return true;
      }
      dict *request = dict_new();
      dict_add(request, "msg.type", "talk");
      dict_add(request, "talk.cmd", "grid");
      dict_add(request, "talk.data", args[1]);
      ws_send_dict(NULL, rrclient_connection_context(), request, WEBSOCKET_OP_TEXT);
      dict_free(request);
      ui_print(ui_active_window_name(), "Asking the server for grid information for %s", args[1]);
      free(program);

      return false;
   }

   bool lookup_ok = run_local_lookup(program, lookup_config, args[1], true, false);
   free(program);

   if (!lookup_ok) {
      ui_print(ui_active_window_name(), "Grid lookup failed for %s", args[1]);

      return true;
   }

   return false;
}

void rrclient_print_callsign_line(const char *line) {
   if (!line || !*line) {
      return;
   }

   /* One toolkit-independent event per rendered line. This is shared by
    * server and local helper replies, so scripts do not scrape chat text
    * or depend on where lookup credentials are configured. */
   dict *result=dict_new();
   if(result) {
      dict_add(result,"text",line);
      if(!strncmp(line,"200 OK ",7) || !strncmp(line,"404 NOT FOUND ",14)) {
         const char *call=!strncmp(line,"200 OK ",7)?line+7:line+14;
         size_t length=strcspn(call," \t\r\n");
         if(length && length<=32) {
            char name[33];
            memcpy(name,call,length);name[length]=0;
            dict_add(result,"callsign",name);
         }
         dict_add(result,"status",!strncmp(line,"200 OK ",7)?"ok":"not-found");
      } else {
         const char *colon=strchr(line,':');
         if(colon && colon>line && colon-line<64) {
            char name[64];
            memcpy(name,line,(size_t)(colon-line));
            name[colon-line]=0;
            char *lower=g_ascii_strdown(name,-1);
            if(lower) {
               dict_add(result,"field",lower);
               char *trimmed=g_strdup(colon+1);
               if(trimmed) {
                  dict_add(result,"value",g_strstrip(trimmed));
                  g_free(trimmed);
               }
               g_free(lower);
            }
         }
      }
      event_emit_dict("client.lookup.line",NULL,result);
      dict_free(result);
   }

   /* The helper emits a compact, line-oriented response. Keep the protocol header recognizable, and align the field labels without parsing or discarding any
    * returned data. */
   if (strncmp(line, "200 OK ", 7) == 0) {
      ui_print(ui_active_window_name(), "\00309%s\017", line);

      return;
   }

   const char *colon = strchr(line, ':');

   if (colon && colon != line) {
      int label_len = (int)(colon - line);
      ui_print(ui_active_window_name(), "  \00311%.*s:\017%s", label_len, line, colon + 1);

      return;
   }

   ui_print(ui_active_window_name(), "%s", line);
}

bool cmd_clear(int argc, char **args) {
   if (ui_mode == UI_MODE_TUI) {
      tui_clear_scrollback(tui_active_window());
   } else if (frontend_ops()) {
      frontend_ops()->chat_clear();
   }

   return false;
}

bool cmd_clearlog(int argc, char **args) {
   if (frontend_ops()) {
      frontend_ops()->syslog_clear();
   }

   return false;
}

bool cmd_disconnect(int argc, char **args) {
   const char *name = argc > 1 && args ? args[1] : NULL;

   if (!name || !*name) {
      if (!ui_status_active()) {
         ui_print(ui_active_window_name(), "Use /disconnect in status, or /disconnect <server-name>");

         return true;
      }
      name = rrclient_selected_server();
   }

   if (!name || disconnect_server(name)) {
      ui_print(NULL, "Unknown or unselected server: %s", name ? name : "(none)");

      return true;
   }

   return false;
}

bool cmd_save(int argc, char **args) {
   bool confirmed = false;

   for (int i = 1 ; i < argc ; i++) {
      if (args[i] && (!strcasecmp(args[i], "-y") || !strcasecmp(args[i], "yes") || !strcasecmp(args[i], "y"))) {
         confirmed = true;
      }
   }

   if (!confirmed) {
      if (frontend_ops() && frontend_ops()->confirm_dialog && frontend_ops()->confirm_dialog("Save client configuration overrides to client.db?")) {
         confirmed = true;
      } else if (ui_mode == UI_MODE_TUI) {
         ui_print(ui_active_window_name(), "Save current configuration to client.db? Run /save yes to confirm.");
      }
   }

   if (!confirmed) {
      return false;
   }

   if (!rrclient_config_save()) {
      ui_print(ui_active_window_name(), "Unable to save client configuration to client.db");

      return false;
   }
   ui_print(ui_active_window_name(), "Configuration saved to client.db");

   return false;
}

bool cmd_quit(int argc, char **args) {
   char reason[IRC_MSGLEN - 8] = "";

   for (int i = 1 ; args && i < argc && args[i] ; i++) {
      if (*reason) {
         strlcat(reason, " ", sizeof(reason));
      }
      strlcat(reason, args[i], sizeof(reason));
   }

   /* The parser preserves the whole tail. Only its first word is a force flag. */
   char *message = reason;
   size_t token = strcspn(message, " \t");
   bool confirmed = (token == 1 && !strncasecmp(message, "y", token)) ||
      (token == 3 && !strncasecmp(message, "yes", token)) ||
      (token == 2 && !strncasecmp(message, "-y", token)) || (token == 4 && !strncasecmp(message, "-yes", token));

   if (confirmed) {
      message += token;
      while (*message == ' ' || *message == '\t') {
         message++;
      }
   }

   if ((!confirmed || (ui_mode == UI_MODE_GTK && rrclient_config_is_dirty())) && !ui_confirm_quit()) {
      return false;
   }
   const char *quitmsg = *message ? message : "no reason given";
   ui_print(ui_active_window_name(), "\00311Seeya soon, have a great day!\017");

   rrclient_quit_servers(quitmsg);
   // Set the dying flag so main loop with cleanly exit
   dying = true;

   return false;
}

bool cmd_rxroute(int argc, char **args) {
   if (argc == 2 && args[1] && !strcasecmp(args[1], "show")) {
      event_emit("client.audio.routing.show", NULL, NULL);

      return false;
   }
   const char *server = rrclient_selected_server();
   const char *room = rrclient_active_room();

   if (!server || !room || argc != 2 || !args[1] || strlen(args[1]) != 1 || !audio_set_room_route(server, room, toupper((unsigned char)args[1][0]))) {
      ui_print(ui_active_window_name(), "Usage: /rxroute L|R|S|M in a room");

      return true;
   }
   ui_print(ui_active_window_name(), "RX output for %s: %c", room, audio_room_route(server, room));

   return false;
}

bool cmd_rxvol(int argc, char **args) {
   if (argc < 2 || !args[1]) {
      ui_print(ui_active_window_name(), "* Usage: /rxvol <0-100>");

      return true;
   }

   int val = atoi(args[1]);

   if (val < 0) {
      val = 0;
   }

   if (val > 100) {
      val = 100;
   }
   audio_set_rx_volume(val);

   if (ui_mode == UI_MODE_TUI) {
      // do stuff
   } else if (frontend_ops()) {
      frontend_ops()->rx_volume(val);
      ui_print(ui_active_window_name(), "* Set rx-vol to %d", val);
   }

   return false;
}

bool cmd_server(int argc, char **args) {
   // With no argument, show the server picker rather than silently
   // reconnecting to the current profile.
   if (argc < 2 || !args || !args[1] || args[1][0] == '\0') {
      show_server_chooser();

      return true;
   }

   const char *server = NULL, *proxy = NULL;

   for (int i = 1 ; i < argc ; i++) {
      if (!strcmp(args[i], "-proxy")) {
         if (proxy || i + 1 >= argc || !args[i + 1] || !*args[i + 1]) {
            ui_print(NULL, "Usage: /server [-proxy socks5h://host[:port]] <name|URL>");

            return true;
         }
         proxy = args[++i];
      } else if (!server && args[i][0] != '-') {
         server = args[i];
      } else {
         ui_print(NULL, "Usage: /server [-proxy socks5h://host[:port]] <name|URL>");

         return true;
      }
   }

   if (!server) {
      ui_print(NULL, "Usage: /server [-proxy socks5h://host[:port]] <name|URL>");

      return true;
   }

   if (!proxy) {
      return connect_server(server);
   }
   bool is_url = strstr(server, "://") != NULL;

   return rrclient_connect_url_proxy(is_url ? NULL : server, is_url ? server : get_server_property(server, "server.url"), proxy);
}

// Native local metadata, never a connection request to a public receiver.
bool cmd_receivers(int argc, char **args) {
   if (argc == 3 && (!strcasecmp(args[1], "connect") || !strcasecmp(args[1], "add"))) {
      return !rrclient_receiver_connect(args[2], !strcasecmp(args[1], "add"));
   }

   if (argc == 2 && !strcasecmp(args[1], "refresh")) {
      receiver_directory_refresh();
   } else if (argc == 3 && !strcasecmp(args[1], "import")) {
      receiver_directory_import(args[2]);
   } else if (argc != 1) {
      ui_print(ui_active_window_name(), "Usage: /receivers [refresh | import <JSON file> | connect <URL> | add <URL>]");

      return true;
   }
   const rr_frontend_ops_t *ops = frontend_ops();

   if ((ops && !strcmp(ops->name, "gtk")) || tui_is_enabled) {
      event_emit("client.receiver-directory.show", NULL, NULL);
   } else {
      ui_print(ui_active_window_name(), "%s", receiver_directory_status());

      for (size_t i = 0 ; i < receiver_directory_count() ; i++) {
         const receiver_directory_entry_t *r = receiver_directory_receiver(i);

         if (receiver_directory_entry_accessible(r)) {
            ui_print(ui_active_window_name(), "%s | %s | %s | API=%d | %s", r->name, r->location, r->url, r->ext_api, r->contact);
         }
      }
   }

   return false;
}
