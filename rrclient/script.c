/* Client-owned RustyScript integration: GTK/frontend APIs and lifecycle.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <rrscript/host.h>
#include <rrclient/script.gui.h>
#include <rrclient/database.h>
#include <rrclient/hotkeys.h>
#include <rrclient/channel.presets.h>
#include <rrclient/cmd.h>
#include <rrclient/audio.h>
#include <rrclient/audio.blocks.h>
#include <rrclient/audio.route.model.h>
#include <rrclient/audio.graph.h>
#include <rrclient/soundboard.h>
#include <rrclient/logic.model.h>
#include <rrclient/sercom.h>
#include <rrclient/vrig.audio.h>
#include <rrclient/rig.group.h>
#include <rrclient/local.modem.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/rrclient.h>
#include <rrclient/ui.h>
#include <rrclient/ui.layout.h>
#include <rustyrig/audio-device-uri.h>
#include <rrclient/connman.h>
#include <librustyaxe/event-bus.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/frontend.h>
#include <librustyscript/runtime.h>
#include <librustyaxe/core.h>
#include <librustyaxe/maidenhead.h>
#include <glib.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <stdio.h>

static rrs_value_t *native_sdr_favorite(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc != 2 || rrs_value_type(argv[0]) != RRS_INT || rrs_value_type(argv[1]) != RRS_STRING || rrs_value_int(argv[0]) <= 0 ||
       rrs_value_int(argv[0]) > 30000000) {
      rrs_vm_raise(vm, "sdr.connect_favorite(frequency_hz, mode): expected 1..30000000 Hz");
      return NULL;
   }
   char *mode = g_ascii_strup(rrs_value_string(argv[1]), -1);
   const char *modes[] = {"AM", "SAM", "USB", "LSB", "CW", "CWR", "FM", "NFM", "IQ"};
   bool valid = false;
   for (unsigned i = 0; i < G_N_ELEMENTS(modes); i++) {
      if (!strcmp(mode, modes[i])) {
         valid = true;
         break;
      }
   }
   if (!valid) {
      g_free(mode);
      rrs_vm_raise(vm, "Unsupported SDR mode");
      return NULL;
   }
   char *url = rrclient_receiver_connect_favorite(rrs_value_int(argv[0]), mode);
   g_free(mode);
   rrs_value_t *result = url ? rrs_string(url) : rrs_null();
   g_free(url);
   return result;
}

/* Command parsing is deliberately separate from SDR lifecycle operations. */
static rrs_value_t *native_sdr_args(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "sdr.parse(args)");
      return NULL;
   }
   gchar **words = g_strsplit_set(rrs_value_string(argv[0]), " \t", -1);
   const char *parts[4] = {0};
   unsigned count = 0;
   for (unsigned i = 0; words[i]; i++) {
      if (*words[i]) {
         if (count == 4) {
            break;
         }
         parts[count++] = words[i];
      }
   }
   rrs_value_t *out = rrs_dictionary();
   const char *op = count ? parts[0] : "help";
   const char *target = count > 1 ? parts[1] : "";
   const char *mode = count > 2 ? parts[2] : "USB";
   const char *freq = target;
   if (g_ascii_isdigit(*op)) {
      freq = op;
      mode = count > 1 ? parts[1] : "USB";
      op = "open";
      if (count > 2) {
         op = "help";
      }
   } else if (!g_ascii_strcasecmp(op, "open")) {
      if (count < 2 || count > 3) {
         op = "help";
      }
   } else if ((!g_ascii_strcasecmp(op, "close") && count != 2) || (g_ascii_strcasecmp(op, "close") && count > 1)) {
      op = "help";
   }
   char *end = NULL;
   guint64 hz = g_ascii_strtoull(freq, &end, 10);
   if (!*freq || !end || *end || hz > 30000000) {
      hz = 0;
   }
   char *lower = g_ascii_strdown(op, -1);
   rrs_value_t *v = rrs_string(lower);
   rrs_dict_put(out, "action", v);
   rrs_value_free(v);
   v = rrs_integer(hz);
   rrs_dict_put(out, "hz", v);
   rrs_value_free(v);
   v = rrs_string(mode);
   rrs_dict_put(out, "mode", v);
   rrs_value_free(v);
   v = rrs_string(target);
   rrs_dict_put(out, "target", v);
   rrs_value_free(v);
   g_free(lower);
   g_strfreev(words);
   return out;
}
static rrs_value_t *native_sdr_manage(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   if (argc != (op == 2 ? 1 : 0) || (op == 2 && rrs_value_type(argv[0]) != RRS_STRING)) {
      rrs_vm_raise(vm, "sdr.favorites(), sdr.list(), sdr.disconnect(url_or_room)");
      return NULL;
   }
   if (!g_main_context_is_owner(rrclient_core_context())) {
      rrs_vm_raise(vm, "SDR management requires the core execution context");
      return NULL;
   }
   if (op == 2) {
      return rrs_boolean(rrclient_receiver_disconnect_target(rrs_value_string(argv[0])));
   }
   GString *out = g_string_new("");
   for (size_t i = 0; i < receiver_directory_count(); i++) {
      const receiver_directory_entry_t *r = receiver_directory_receiver(i);
      if (!r || (op == 0 ? !r->favorite : !rrclient_receiver_is_connected(r->url))) {
         continue;
      }
      g_string_append_printf(out, "%s — %s%s\n", r->url, r->name ? r->name : "", op == 0 && !receiver_directory_entry_accessible(r) ? " [unavailable]" : "");
   }
   rrs_value_t *result = rrs_string(out->str);
   g_string_free(out, TRUE);
   return result;
}

static rrs_value_t *native_sdr_print(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "chat.print(text)");
      return NULL;
   }
   ui_print(ui_active_window_name(), "%s", rrs_value_string(argv[0]));
   return rrs_null();
}

/* Generic script bindings, reusable by IRC and station automation. */
static rrs_value_t *native_script_settings(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   bool write = GPOINTER_TO_INT(user) != 0;
   if (argc != (write ? 2 : 1) || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "setting.get(key) / setting.set(key,value)");
      return NULL;
   }
   const char *name = rrs_value_string(argv[0]);
   if (!*name || strlen(name) > 160) {
      rrs_vm_raise(vm, "Invalid setting key");
      return NULL;
   }
   /* Stable across client restarts and script reloads; not generation-scoped. */
   char *key = g_strconcat("script.", name, NULL);
   if (!write) {
      char *value = rrclient_database_setting_get(key);
      rrs_value_t *ret = value ? rrs_string(value) : rrs_null();
      g_free(value);
      g_free(key);
      return ret;
   }
   char num[G_ASCII_DTOSTR_BUF_SIZE], *value = NULL;
   switch (rrs_value_type(argv[1])) {
      case RRS_STRING:
         value = g_strdup(rrs_value_string(argv[1]));
         break;
      case RRS_INT:
         value = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)rrs_value_int(argv[1]));
         break;
      case RRS_FLOAT:
         g_ascii_dtostr(num, sizeof(num), rrs_value_float(argv[1]));
         value = g_strdup(num);
         break;
      case RRS_BOOL:
         value = g_strdup(rrs_value_bool(argv[1]) ? "true" : "false");
         break;
      default:
         rrs_vm_raise(vm, "Unsupported setting value");
         g_free(key);
         return NULL;
   }
   bool ok = rrclient_database_setting_set(key, value);
   g_free(value);
   g_free(key);
   return rrs_boolean(ok);
}
/* Destination names are #room@profile for either IRC or RustyRig WS.
 * Legacy profile|room is accepted for existing scripts. */
static gboolean script_chat_destination(const char *address, char **profile, char **room) {
   *profile = NULL;
   *room = NULL;
   if (!address || !*address || strlen(address) > 256) {
      return FALSE;
   }
   const char *sep = strrchr(address, '@');
   if (sep && (address[0] == '#' || address[0] == '&')) {
      if (sep == address + 1 || !sep[1]) {
         return FALSE;
      }
      *room = g_strndup(address, (gsize)(sep - address));
      *profile = g_strdup(sep + 1);
   } else {
      const char *bar = strchr(address, '|');
      if (!bar || bar == address || !bar[1] || strchr(bar + 1, '|')) {
         return FALSE;
      }
      *profile = g_strndup(address, (gsize)(bar - address));
      *room = g_strdup(bar + 1);
   }
   if (!*profile || !*room || strpbrk(*profile, " \t\r\n|@") || strpbrk(*room, " \t\r\n,|")) {
      g_free(*profile);
      g_free(*room);
      *profile = NULL;
      *room = NULL;
      return FALSE;
   }
   return TRUE;
}
static rrs_value_t *native_script_chat(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   bool cancel = GPOINTER_TO_INT(user) != 0;
   if ((cancel && argc != 1) || (!cancel && (argc < 2 || argc > 4))) {
      rrs_vm_raise(vm, "chat.send(room@profile | rooms[],text[,tag[,interval_ms]]) / chat.cancel(tag)");
      return NULL;
   }
   if (cancel) {
      if (rrs_value_type(argv[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "chat.cancel requires a string tag");
         return NULL;
      }
   } else if ((rrs_value_type(argv[0]) != RRS_STRING && rrs_value_type(argv[0]) != RRS_ARRAY) || rrs_value_type(argv[1]) != RRS_STRING ||
              (argc >= 3 && rrs_value_type(argv[2]) != RRS_STRING)) {
      rrs_vm_raise(vm, "chat.send requires string/array destinations and text");
      return NULL;
   }
   char owner[32];
   if (!rrscript_host_vm_owner(vm, owner)) {
      rrs_vm_raise(vm, "Script unavailable");
      return NULL;
   }
   const char *tag = cancel ? rrs_value_string(argv[0]) : argc >= 3 ? rrs_value_string(argv[2]) : "message";
   if (!*tag || strlen(tag) > 40) {
      rrs_vm_raise(vm, "Invalid send tag");
      return NULL;
   }
   char *full_tag = g_strdup_printf("%s:%s", owner, tag);
   if (cancel) {
      rrclient_script_chat_cancel(full_tag);
      g_free(full_tag);
      return rrs_boolean(true);
   }
   guint interval_ms = 1000;
   if (argc == 4) {
      if (rrs_value_type(argv[3]) != RRS_INT && rrs_value_type(argv[3]) != RRS_FLOAT) {
         rrs_vm_raise(vm, "Chat interval must be numeric milliseconds");
         g_free(full_tag);
         return NULL;
      }
      double ms = rrs_value_type(argv[3]) == RRS_INT ? (double)rrs_value_int(argv[3]) : rrs_value_float(argv[3]);
      if (!isfinite(ms) || (ms != 0 && ms < 100) || ms > 10000) {
         rrs_vm_raise(vm, "Chat interval must be zero (caller-paced) or 100..10000 ms");
         g_free(full_tag);
         return NULL;
      }
      interval_ms = (guint)ms;
   }
   size_t count = rrs_value_type(argv[0]) == RRS_ARRAY ? rrs_array_length(argv[0]) : 1;
   if (!count || count > 32) {
      rrs_vm_raise(vm, "Chat destination array must have 1..32 rooms");
      g_free(full_tag);
      return NULL;
   }
   gboolean all = TRUE;
   for (size_t i = 0; i < count; i++) {
      const rrs_value_t *dest = rrs_value_type(argv[0]) == RRS_ARRAY ? rrs_array_get(argv[0], i) : argv[0];
      if (rrs_value_type(dest) != RRS_STRING) {
         rrs_vm_raise(vm, "All chat destinations must be strings");
         all = FALSE;
         break;
      }
      char *profile = NULL, *room = NULL;
      if (!script_chat_destination(rrs_value_string(dest), &profile, &room)) {
         rrs_vm_raise(vm, "Expected #room@profile or profile|room");
         all = FALSE;
         break;
      }
      bool ok = rrclient_script_chat_send(profile, room, rrs_value_string(argv[1]), full_tag, interval_ms);
      g_free(profile);
      g_free(room);
      if (!ok) {
         all = FALSE;
      }
   }
   g_free(full_tag);
   return rrs_boolean(all);
}

/* Scripts only see immutable IDs and properties; no GTK pointers escape.
 * These operations use the same GTK floating panel manager as drag/drop. */
static bool script_frontend_context(rrs_vm_t *vm) {
   if (!g_main_context_is_owner(g_main_context_default())) {
      rrs_vm_raise(vm, "Window operations require the GTK main thread");
      return false;
   }
   return true;
}
static rrs_value_t *native_window_find(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   (void)user;
   if ((argc != 1 && argc != 2) || rrs_value_type(argv[0]) != RRS_STRING || (argc == 2 && rrs_value_type(argv[1]) != RRS_STRING)) {
      rrs_vm_raise(vm, "window.find(pattern[, location]) expects strings");
      return NULL;
   }
   if (!script_frontend_context(vm)) {
      return NULL;
   }
   const rr_frontend_ops_t *ops = frontend_ops();
   if (!ops || !ops->panel_find) {
      rrs_vm_raise(vm, "Panel search requires GTK frontend");
      return NULL;
   }
   char *id = NULL, *title = NULL, *where = NULL;
   const char *location = argc == 2 ? rrs_value_string(argv[1]) : "*";
   bool found = ops->panel_find(rrs_value_string(argv[0]), location, &id, &title, &where);
   if (!found) {
      g_free(id);
      g_free(title);
      g_free(where);
      return rrs_null();
   }
   rrs_value_t *out = rrs_dictionary();
   rrs_value_t *value = rrs_string(id);
   bool ok = out && value && rrs_dict_put(out, "id", value);
   rrs_value_free(value);
   value = rrs_string(title ? title : "");
   ok = ok && value && rrs_dict_put(out, "title", value);
   rrs_value_free(value);
   value = rrs_string(where ? where : "M");
   ok = ok && value && rrs_dict_put(out, "location", value);
   rrs_value_free(value);
   g_free(id);
   g_free(title);
   g_free(where);
   if (!ok) {
      rrs_value_free(out);
      rrs_vm_raise(vm, "Out of memory");
      return NULL;
   }
   return out;
}
static rrs_value_t *native_window_move(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   (void)user;
   if ((argc != 2 && argc != 4) || rrs_value_type(argv[0]) != RRS_STRING || rrs_value_type(argv[1]) != RRS_STRING ||
       (argc == 4 && (rrs_value_type(argv[2]) != RRS_INT || rrs_value_type(argv[3]) != RRS_INT))) {
      rrs_vm_raise(vm, "window.move(id, location[, x, y]) expects strings and optional coordinates");
      return NULL;
   }
   if (!script_frontend_context(vm)) {
      return NULL;
   }
   const rr_frontend_ops_t *ops = frontend_ops();
   if (!ops || !ops->panel_move) {
      rrs_vm_raise(vm, "Panel movement requires GTK frontend");
      return NULL;
   }
   int64_t x = argc == 4 ? rrs_value_int(argv[2]) : -1;
   int64_t y = argc == 4 ? rrs_value_int(argv[3]) : -1;
   if (x > 8192 || y > 8192 || (argc == 4 && (x < 0 || y < 0))) {
      rrs_vm_raise(vm, "Panel coordinates must be 0..8192");
      return NULL;
   }
   if (!ops->panel_move(rrs_value_string(argv[0]), rrs_value_string(argv[1]), (int)x, (int)y)) {
      rrs_vm_raise(vm, "Panel not found, invalid dock, or no active chat dock");
      return NULL;
   }
   return rrs_boolean(true);
}
static rrs_value_t *native_window_percent(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   if (argc != 2 || rrs_value_type(argv[0]) != RRS_STRING || rrs_value_type(argv[1]) != RRS_INT) {
      rrs_vm_raise(vm, "window.zoom/opacity(id, percent) requires ID and integer");
      return NULL;
   }
   if (!script_frontend_context(vm)) {
      return NULL;
   }
   const rr_frontend_ops_t *ops = frontend_ops();
   if (!ops) {
      rrs_vm_raise(vm, "Panel controls require GTK frontend");
      return NULL;
   }
   int64_t value = rrs_value_int(argv[1]);
   if (value < 0 || value > 200) {
      rrs_vm_raise(vm, "Invalid percentage");
      return NULL;
   }
   bool zoom = GPOINTER_TO_INT(user) != 0;
   bool success = zoom ? (ops->panel_zoom && ops->panel_zoom(rrs_value_string(argv[0]), (int)value))
                       : (ops->panel_opacity && ops->panel_opacity(rrs_value_string(argv[0]), (int)value));
   if (!success) {
      rrs_vm_raise(vm, "Panel not found or percentage out of range");
      return NULL;
   }
   return rrs_boolean(true);
}
/* Widget APIs are asynchronous, value-only requests to GTK. The core VM never
 * dereferences a GtkWidget or waits for GTK while processing a script. */
static GHashTable *script_gui_values;
static rr_event_token_t script_gui_value_token;
static rr_event_token_t script_gui_command_token;
typedef struct {
   char kind[24], text[256];
} script_gui_cached_t;
static bool script_gui_owner(char owner[32], rrs_vm_t *vm) {
   return rrscript_host_vm_owner(vm, owner);
}
static char *script_gui_key(const char *owner, const char *id) {
   return g_strdup_printf("%s:%s", owner, id);
}
static bool script_gui_identifier(const char *id) {
   if (!id || !*id || strlen(id) > 63) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-' && *p != '.') {
         return false;
      }
   }
   return true;
}
static void script_gui_save(const char *owner, const char *id, const char *kind, const char *value) {
   if (!script_gui_values) {
      script_gui_values = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   char *key = script_gui_key(owner, id);
   script_gui_cached_t *entry = g_new0(script_gui_cached_t, 1);
   g_strlcpy(entry->kind, kind ? kind : "", sizeof(entry->kind));
   g_strlcpy(entry->text, value ? value : "", sizeof(entry->text));
   g_hash_table_replace(script_gui_values, key, entry);
}
static void script_gui_core_command(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_script_gui_command_t)) {
      return;
   }
   rr_script_gui_command_t cmd;
   memcpy(&cmd, message->payload, sizeof(cmd));
   if (cmd.version != RR_SCRIPT_GUI_PROTOCOL_VERSION || !memchr(cmd.owner, 0, sizeof(cmd.owner)) || !memchr(cmd.id, 0, sizeof(cmd.id))) {
      return;
   }
   if (cmd.action == RR_GUI_RELEASE) {
      rrclient_script_chat_cancel_owner(cmd.owner);
      rr_hotkey_unregister_owner(cmd.owner);
   }
   if (cmd.action == RR_GUI_ADD) {
      /* Cache creation defaults even before GTK's first change event. */
      const char *initial = cmd.value;
      if (!strcmp(cmd.kind, "label") || !strcmp(cmd.kind, "button") ||
          !strcmp(cmd.kind, "frame")) {
         initial = cmd.text;
      }
      script_gui_save(cmd.owner, cmd.id, cmd.kind, initial);
      return;
   }
   if (!script_gui_values) {
      return;
   }
   if (cmd.action == RR_GUI_DESTROY) {
      char *key = script_gui_key(cmd.owner, cmd.id);
      g_hash_table_remove(script_gui_values, key);
      g_free(key);
   } else if (cmd.action == RR_GUI_RELEASE) {
      char *prefix = g_strdup_printf("%s:", cmd.owner);
      GHashTableIter iter;
      gpointer key, value;
      g_hash_table_iter_init(&iter, script_gui_values);
      while (g_hash_table_iter_next(&iter, &key, &value)) {
         if (g_str_has_prefix(key, prefix)) {
            g_hash_table_iter_remove(&iter);
         }
      }
      g_free(prefix);
   }
}
static void script_gui_changed(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_script_gui_change_t)) {
      return;
   }
   rr_script_gui_change_t change;
   memcpy(&change, message->payload, sizeof(change));
   if (change.version != RR_SCRIPT_GUI_PROTOCOL_VERSION || !memchr(change.owner, 0, sizeof(change.owner)) || !memchr(change.id, 0, sizeof(change.id)) ||
       !memchr(change.kind, 0, sizeof(change.kind)) || !memchr(change.value, 0, sizeof(change.value))) {
      return;
   }
   script_gui_save(change.owner, change.id, change.kind, change.value);
}
/* Script-owned geometry commands stay on the GTK event domain.
 * This avoids assuming GTK ownership from RustyScript's core thread. */
static rrs_value_t *script_gui_geometry(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int action = GPOINTER_TO_INT(user);
   int wanted = action == RR_GUI_SHRINKWRAP ? 1 : action == RR_GUI_PLACE ? 4 : action == RR_GUI_SIZE ? 3 : 2;
   if (argc != wanted || rrs_value_type(argv[0]) != RRS_STRING || !script_gui_identifier(rrs_value_string(argv[0]))) {
      rrs_vm_raise(vm, "Panel geometry expects a valid script-local panel ID and arguments");
      return NULL;
   }
   rr_script_gui_command_t command = {.version = RR_SCRIPT_GUI_PROTOCOL_VERSION, .action = (uint32_t)action};
   if (!script_gui_owner(command.owner, vm)) {
      rrs_vm_raise(vm, "Script has no active UI owner");
      return NULL;
   }
   g_strlcpy(command.id, rrs_value_string(argv[0]), sizeof(command.id));
   if (action == RR_GUI_ROOT) {
      if (rrs_value_type(argv[1]) != RRS_STRING || strcmp(rrs_value_string(argv[1]), "patchbay")) {
         rrs_vm_raise(vm, "ui.root(id, \"patchbay\"): unsupported workspace");
         return NULL;
      }
      g_strlcpy(command.value, "patchbay", sizeof(command.value));
   } else if (action == RR_GUI_PLACE) {
      if (rrs_value_type(argv[1]) != RRS_STRING || rrs_value_type(argv[2]) != RRS_INT || rrs_value_type(argv[3]) != RRS_INT || rrs_value_int(argv[2]) < 0 ||
          rrs_value_int(argv[2]) > 8192 || rrs_value_int(argv[3]) < 0 || rrs_value_int(argv[3]) > 8192) {
         rrs_vm_raise(vm, "ui.place(id,location,x,y): location M/N/E/S/W, coordinates 0..8192");
         return NULL;
      }
      g_strlcpy(command.parent, rrs_value_string(argv[1]), sizeof(command.parent));
      g_snprintf(command.value, sizeof(command.value), "%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT, (gint64)rrs_value_int(argv[2]),
                 (gint64)rrs_value_int(argv[3]));
   } else if (action != RR_GUI_SHRINKWRAP) {
      for (int i = 1; i < argc; i++) {
         if (rrs_value_type(argv[i]) != RRS_INT) {
            rrs_vm_raise(vm, "Panel geometry dimensions and percentages must be integers");
            return NULL;
         }
      }
      int64_t a = rrs_value_int(argv[1]);
      int64_t b = action == RR_GUI_SIZE ? rrs_value_int(argv[2]) : 0;
      if ((action == RR_GUI_SIZE && (a < 60 || a > 4096 || b < 60 || b > 4096)) || (action == RR_GUI_ZOOM && (a < 10 || a > 200)) ||
          (action == RR_GUI_OPACITY && (a < 30 || a > 100))) {
         rrs_vm_raise(vm, "Panel size or percentage outside supported range");
         return NULL;
      }
      g_snprintf(command.value, sizeof(command.value), "%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT, (gint64)a, (gint64)b);
   }
   rr_event_message_t message = {.name = RR_SCRIPT_GUI_COMMAND, .payload = &command, .length = sizeof(command)};
   event_emit_message(&message);
   return rrs_boolean(true);
}
static rrs_value_t *script_gui_native(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int action = GPOINTER_TO_INT(user);
   /* Two-argument dialog creates a container; adding a message creates
    * the portable standard message/confirmation dialog instead. */
   if (action == RR_GUI_DIALOG && argc >= 3) {
      action = RR_GUI_MESSAGE;
   }
   int wanted = (action == RR_GUI_PANEL || action == RR_GUI_DIALOG || action == RR_GUI_UTILITY) ? 2
                : (action == RR_GUI_MESSAGE || action == RR_GUI_TAB)                            ? 3
                : action == RR_GUI_ADD                                                          ? 4
                : (action == RR_GUI_SET || action == RR_GUI_BIND || action == RR_GUI_BACKGROUND || action == RR_GUI_FONT || action == RR_GUI_TEXT_STYLE ||
                   action == RR_GUI_WRAP)
                   ? 2
                   : 1;
   if (argc != wanted && !(action == RR_GUI_ADD && argc == 5) && !(action == RR_GUI_MESSAGE && argc == 4)) {
      rrs_vm_raise(
         vm,
         "GUI arguments: panel/dialog(id,title), message(id,title,text[,ok|yesno]), add(parent,type,id,label[,value]), set(id,value), show/hide/destroy(id)");
      return NULL;
   }
   for (int i = 0; i < argc; i++) {
      if (rrs_value_type(argv[i]) != RRS_STRING &&
          rrs_value_type(argv[i]) != RRS_WIDGET &&
          !((action == RR_GUI_SET || action == RR_GUI_WRAP) && i == 1 && (action == RR_GUI_SET || rrs_value_type(argv[i]) == RRS_BOOL))) {
         rrs_vm_raise(vm, "GUI arguments must be strings (set also accepts numbers and booleans)");
         return NULL;
      }
   }
   if (action == RR_GUI_FONT) {
      const char *font = rrs_value_string(argv[1]);
      if (!font || !*font || strlen(font) > 160 || !g_utf8_validate(font, -1, NULL)) {
         rrs_vm_raise(vm, "ui.font(id,font) requires a valid Pango font name up to 160 bytes");
         return NULL;
      }
   }
   if (action == RR_GUI_TEXT_STYLE) {
      const char *style = rrs_value_string(argv[1]);
      if (!style || strlen(style) > 3 || strspn(style, "BIU") != strlen(style)) {
         rrs_vm_raise(vm, "ui.text_style(id,flags) accepts B, I, U or empty text");
         return NULL;
      }
   }
   if (action == RR_GUI_WRAP && rrs_value_type(argv[1]) == RRS_STRING && strcmp(rrs_value_string(argv[1]), "true") &&
       strcmp(rrs_value_string(argv[1]), "false") && strcmp(rrs_value_string(argv[1]), "1") && strcmp(rrs_value_string(argv[1]), "0")) {
      rrs_vm_raise(vm, "ui.wrap(id,on) accepts boolean true/false or 1/0");
      return NULL;
   }
   if (action == RR_GUI_BACKGROUND) {
      const char *color = rrs_value_string(argv[1]);
      if (strlen(color) != 7 || color[0] != '#' || strspn(color + 1, "0123456789abcdefABCDEF") != 6) {
         rrs_vm_raise(vm, "ui.background(id, color) requires #RRGGBB");
         return NULL;
      }
   }
   if (action == RR_GUI_BIND && strcmp(rrs_value_string(argv[1]), "ui.patchbay.wire-sag")) {
      rrs_vm_raise(vm, "ui.bind currently supports ui.patchbay.wire-sag only");
      return NULL;
   }
   const rr_frontend_ops_t *frontend = frontend_ops();
   if (!frontend || !frontend->script_gui_available || !frontend->script_gui_available()) {
      rrs_vm_raise(vm, "Current frontend does not implement script controls");
      return NULL;
   }
   rr_script_gui_command_t command = {.version = RR_SCRIPT_GUI_PROTOCOL_VERSION, .action = (uint32_t)action};
   if (!script_gui_owner(command.owner, vm)) {
      rrs_vm_raise(vm, "Script has no active UI owner");
      return NULL;
   }
   const char *id = action == RR_GUI_EDIT ? "editor" : rrs_value_string(argv[action == RR_GUI_ADD ? 2 : action == RR_GUI_TAB ? 1 : 0]);
   if (!script_gui_identifier(id) || ((action == RR_GUI_ADD || action == RR_GUI_TAB) && !script_gui_identifier(rrs_value_string(argv[0])))) {
      rrs_vm_raise(vm, "GUI IDs must be 1..63 ASCII alphanumeric, underscore, dash, or period");
      return NULL;
   }
   g_strlcpy(command.id, id, sizeof(command.id));
   if (action == RR_GUI_EDIT) {
      const char *path = rrs_value_string(argv[0]);
      if (!*path || strlen(path) >= sizeof(command.value)) {
         rrs_vm_raise(vm, "ui.edit path must fit within 255 bytes");
         return NULL;
      }
      g_strlcpy(command.value, path, sizeof(command.value));
   } else if (action == RR_GUI_PANEL || action == RR_GUI_DIALOG || action == RR_GUI_UTILITY) {
      g_strlcpy(command.text, rrs_value_string(argv[1]), sizeof(command.text));
   } else if (action == RR_GUI_TAB) {
      g_strlcpy(command.parent, rrs_value_string(argv[0]), sizeof(command.parent));
      g_strlcpy(command.text, rrs_value_string(argv[2]), sizeof(command.text));
   } else if (action == RR_GUI_MESSAGE) {
      const char *buttons = argc == 4 ? rrs_value_string(argv[3]) : "ok";
      bool yesno = !g_ascii_strcasecmp(buttons, "yesno") || !g_ascii_strcasecmp(buttons, "yes/no");
      if (!yesno && g_ascii_strcasecmp(buttons, "ok")) {
         rrs_vm_raise(vm, "ui.message buttons must be 'ok' or 'yesno'");
         return NULL;
      }
      if (strlen(rrs_value_string(argv[1])) >= sizeof(command.text) || strlen(rrs_value_string(argv[2])) >= sizeof(command.value)) {
         rrs_vm_raise(vm, "ui.message title or message too long");
         return NULL;
      }
      g_strlcpy(command.text, rrs_value_string(argv[1]), sizeof(command.text));
      g_strlcpy(command.value, rrs_value_string(argv[2]), sizeof(command.value));
      g_strlcpy(command.kind, yesno ? "yesno" : "ok", sizeof(command.kind));
   } else if (action == RR_GUI_ADD) {
      g_strlcpy(command.parent, rrs_value_string(argv[0]), sizeof(command.parent));
      g_strlcpy(command.kind, rrs_value_string(argv[1]), sizeof(command.kind));
      g_strlcpy(command.text, rrs_value_string(argv[3]), sizeof(command.text));
      if (argc == 5) {
         g_strlcpy(command.value, rrs_value_string(argv[4]), sizeof(command.value));
      }
      if (!g_strcmp0(command.kind, "check") || !g_strcmp0(command.kind, "switch") || !g_strcmp0(command.kind, "entry") ||
          !g_strcmp0(command.kind, "password") || !g_strcmp0(command.kind, "multiline") || !g_strcmp0(command.kind, "readonly") ||
          !g_strcmp0(command.kind, "color") || !g_strcmp0(command.kind, "font-picker") || !g_strcmp0(command.kind, "voltmeter") ||
          !g_strcmp0(command.kind, "slider") || !g_strcmp0(command.kind, "spin") || !g_strcmp0(command.kind, "knob") || !g_strcmp0(command.kind, "combo")) {
         if (!strcmp(command.kind, "combo")) {
            char *comma = strchr(command.value, ',');
            char *choice = comma ? g_strndup(command.value, comma - command.value) : g_strdup(command.value);
            script_gui_save(command.owner, command.id, command.kind, choice);
            g_free(choice);
         } else {
            script_gui_save(command.owner, command.id, command.kind, command.value);
         }
      }
   } else if (action == RR_GUI_BIND || action == RR_GUI_BACKGROUND || action == RR_GUI_FONT || action == RR_GUI_TEXT_STYLE || action == RR_GUI_WRAP) {
      if (action == RR_GUI_WRAP && rrs_value_type(argv[1]) == RRS_BOOL) {
         g_strlcpy(command.value, rrs_value_bool(argv[1]) ? "true" : "false", sizeof(command.value));
      } else {
         g_strlcpy(command.value, rrs_value_string(argv[1]), sizeof(command.value));
      }
   } else if (action == RR_GUI_SET) {
      switch (rrs_value_type(argv[1])) {
         case RRS_STRING:
            g_strlcpy(command.value, rrs_value_string(argv[1]), sizeof(command.value));
            break;
         case RRS_BOOL:
            g_strlcpy(command.value, rrs_value_bool(argv[1]) ? "true" : "false", sizeof(command.value));
            break;
         case RRS_INT:
            g_snprintf(command.value, sizeof(command.value), "%" G_GINT64_FORMAT, (gint64)rrs_value_int(argv[1]));
            break;
         case RRS_FLOAT:
            g_ascii_dtostr(command.value, sizeof(command.value), rrs_value_float(argv[1]));
            break;
         default:
            rrs_vm_raise(vm, "Unsupported control value type");
            return NULL;
      }
      char *key = script_gui_key(command.owner, command.id);
      script_gui_cached_t *previous = script_gui_values ? g_hash_table_lookup(script_gui_values, key) : NULL;
      if (previous) {
         script_gui_save(command.owner, command.id, previous->kind, command.value);
      }
      g_free(key);
   }
   rr_event_message_t message = {.name = RR_SCRIPT_GUI_COMMAND, .payload = &command, .length = sizeof(command)};
   event_emit_message(&message);
   return rrs_string(command.id);
}
/* A typed widget handle is a VM-local identity, not a GtkWidget pointer.
 * Every operation still passes through the owner-scoped GUI command bus. */
static rrs_value_t *script_widget_create(rrs_vm_t *vm, int argc,
                                         const rrs_value_t *const argv[], void *user) {
   const int kind = GPOINTER_TO_INT(user);
   const char *type = kind == 1 ? "column" : kind == 2 ? "row" :
                      kind == 3 ? "button" : kind == 4 ? "entry" : NULL;
   const rrs_value_t *args[5] = {0};
   rrs_value_t *owned[2] = {NULL, NULL};
   int count = 0, action = RR_GUI_ADD;
   if (kind == 0) {
      /* ui.widget.create(parent,type,id,label[,value]) */
      if (argc != 4 && argc != 5) {
         rrs_vm_raise(vm, "ui.widget.create(parent,type,id,label[,value])");
         return NULL;
      }
      for (int i = 0; i < argc; i++) args[i] = argv[i];
      count = argc;
   } else if (kind >= 5 && kind <= 7) {
      /* Native script-owned top-level window/panel types. */
      if (argc != 2) {
         rrs_vm_raise(vm, "ui.window/panel/utility.create(id,title)");
         return NULL;
      }
      args[0] = argv[0];
      args[1] = argv[1];
      count = 2;
      action = kind == 6 ? RR_GUI_PANEL :
               kind == 7 ? RR_GUI_UTILITY : RR_GUI_DIALOG;
   } else {
      if (argc != (kind == 4 ? 4 : kind == 3 ? 3 : 2)) {
         rrs_vm_raise(vm, "ui.column/row/button/entry.create(parent,id[,label[,value]])");
         return NULL;
      }
      args[0] = argv[0];
      owned[0] = rrs_string(type);
      args[1] = owned[0];
      args[2] = argv[1];
      if (kind == 1 || kind == 2) {
         owned[1] = rrs_string("");
         args[3] = owned[1];
         count = 4;
      } else {
         args[3] = argv[2];
         if (kind == 4) args[4] = argv[3];
         count = kind == 4 ? 5 : 4;
      }
   }
   rrs_value_t *created = script_gui_native(vm, count, args, GINT_TO_POINTER(action));
   for (int i = 0; i < 2; i++) rrs_value_free(owned[i]);
   if (!created) return NULL;
   const char *id = rrs_value_string(created);
   rrs_value_t *handle = id ? rrs_widget(id) : NULL;
   rrs_value_free(created);
   return handle;
}
static rrs_value_t *script_widget_get(rrs_vm_t *vm, int argc,
                                      const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc != 1 || (rrs_value_type(argv[0]) != RRS_STRING &&
       rrs_value_type(argv[0]) != RRS_WIDGET) ||
       !script_gui_identifier(rrs_value_string(argv[0]))) {
      rrs_vm_raise(vm, "ui.widget.get(id)");
      return NULL;
   }
   return rrs_widget(rrs_value_string(argv[0]));
}
static rrs_value_t *script_gui_pack(rrs_vm_t *vm, int argc,
                                    const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if ((argc != 2 && argc != 3) || !rrs_value_string(argv[0]) ||
       !rrs_value_string(argv[1]) ||
       (argc == 3 && rrs_value_type(argv[2]) != RRS_DICT) ||
       !script_gui_identifier(rrs_value_string(argv[0])) ||
       !script_gui_identifier(rrs_value_string(argv[1]))) {
      rrs_vm_raise(vm, "ui.pack(parent,child[,dict{expand,fill,align,padding,...}])");
      return NULL;
   }
   rr_script_gui_command_t command = {.version = RR_SCRIPT_GUI_PROTOCOL_VERSION,
                                      .action = RR_GUI_PACK};
   if (!script_gui_owner(command.owner, vm)) {
      rrs_vm_raise(vm, "Widget has no active GUI owner");
      return NULL;
   }
   g_strlcpy(command.parent, rrs_value_string(argv[0]), sizeof(command.parent));
   g_strlcpy(command.id, rrs_value_string(argv[1]), sizeof(command.id));
   GString *encoded = g_string_new("");
   const char *keys[] = {"expand","fill","hexpand","vexpand","fit_width","fit_height","padding",
       "align","min_width","min_height","position","side"};
   for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
      const rrs_value_t *v = argc == 3 ? rrs_value_field(argv[2], keys[i]) : NULL;
      if (!v) continue;
      char value[40] = "";
      switch (rrs_value_type(v)) {
         case RRS_BOOL:
            g_strlcpy(value, rrs_value_bool(v) ? "true" : "false", sizeof(value));
            break;
         case RRS_INT:
            g_snprintf(value, sizeof(value), "%" G_GINT64_FORMAT, (gint64)rrs_value_int(v));
            break;
         case RRS_STRING:
            g_strlcpy(value, rrs_value_string(v), sizeof(value));
            break;
         default:
            rrs_vm_raise(vm, "Invalid packing property type");
            g_string_free(encoded, TRUE);
            return NULL;
      }
      if (strchr(value, ';') || strchr(value, '=') ||
          strchr(value, 10) || strchr(value, 13) || strlen(value) >= 35) {
         rrs_vm_raise(vm, "Invalid packing property");
         g_string_free(encoded, TRUE);
         return NULL;
      }
      if (encoded->len) g_string_append_c(encoded, ';');
      g_string_append_printf(encoded, "%s=%s", keys[i], value);
   }
   if (encoded->len >= sizeof(command.value)) {
      g_string_free(encoded, TRUE);
      rrs_vm_raise(vm, "Too many packing options");
      return NULL;
   }
   g_strlcpy(command.value, encoded->str, sizeof(command.value));
   g_string_free(encoded, TRUE);
   rr_event_message_t message = {.name = RR_SCRIPT_GUI_COMMAND, .payload = &command,
                                 .length = sizeof(command)};
   event_emit_message(&message);
   return rrs_boolean(true);
}

static rrs_value_t *script_gui_value(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   (void)user;
   if (argc != 1 || (rrs_value_type(argv[0]) != RRS_STRING &&
       rrs_value_type(argv[0]) != RRS_WIDGET) ||
       !script_gui_identifier(rrs_value_string(argv[0]))) {
      rrs_vm_raise(vm, "control.val(id) expects a widget ID");
      return NULL;
   }
   char owner[32];
   if (!script_gui_owner(owner, vm)) {
      rrs_vm_raise(vm, "Script has no active UI owner");
      return NULL;
   }
   char *key = script_gui_key(owner, rrs_value_string(argv[0]));
   script_gui_cached_t *entry = script_gui_values ? g_hash_table_lookup(script_gui_values, key) : NULL;
   rrs_value_t *value = NULL;
   if (entry) {
      if (!strcmp(entry->kind, "check") || !strcmp(entry->kind, "switch")) {
         value = rrs_boolean(!strcmp(entry->text, "true") || !strcmp(entry->text, "1"));
      } else if (!strcmp(entry->kind, "slider") || !strcmp(entry->kind, "spin")) {
         value = rrs_floating(g_ascii_strtod(entry->text, NULL));
      } else if (!strcmp(entry->kind, "voltmeter")) {
         char *end = NULL;
         double reading = g_ascii_strtod(entry->text, &end);
         value = (end != entry->text && end && !*end && isfinite(reading)) ? rrs_floating(reading) : rrs_null();
      } else {
         value = rrs_string(entry->text);
      }
   }
   g_free(key);
   return value ? value : rrs_null();
}
static bool register_gui_api(rrs_vm_t *vm) {
   /* ui.* is toolkit-neutral; gui.* is retained as a descriptive alias. */
   return rrs_vm_register_native(vm, "ui.edit", script_gui_native, GINT_TO_POINTER(RR_GUI_EDIT)) &&
          rrs_vm_register_native(vm, "ui.panel", script_gui_native, GINT_TO_POINTER(RR_GUI_PANEL)) &&
          rrs_vm_register_native(vm, "ui.utility", script_gui_native, GINT_TO_POINTER(RR_GUI_UTILITY)) &&
          rrs_vm_register_native(vm, "ui.dialog", script_gui_native, GINT_TO_POINTER(RR_GUI_DIALOG)) &&
          rrs_vm_register_native(vm, "ui.message", script_gui_native, GINT_TO_POINTER(RR_GUI_MESSAGE)) &&
          rrs_vm_register_native(vm, "ui.add", script_gui_native, GINT_TO_POINTER(RR_GUI_ADD)) &&
          rrs_vm_register_native(vm, "ui.pack", script_gui_pack, NULL) &&
          rrs_vm_register_native(vm, "ui.widget.get", script_widget_get, NULL) &&
          rrs_vm_register_native(vm, "ui.widget.create", script_widget_create, GINT_TO_POINTER(0)) &&
          rrs_vm_register_native(vm, "ui.column.create", script_widget_create, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "ui.row.create", script_widget_create, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "ui.button.create", script_widget_create, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "ui.entry.create", script_widget_create, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "ui.window.create", script_widget_create, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "ui.panel.create", script_widget_create, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "ui.utility.create", script_widget_create, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "ui.show", script_gui_native, GINT_TO_POINTER(RR_GUI_SHOW)) &&
          rrs_vm_register_native(vm, "ui.hide", script_gui_native, GINT_TO_POINTER(RR_GUI_HIDE)) &&
          rrs_vm_register_native(vm, "ui.destroy", script_gui_native, GINT_TO_POINTER(RR_GUI_DESTROY)) &&
          rrs_vm_register_native(vm, "ui.set", script_gui_native, GINT_TO_POINTER(RR_GUI_SET)) &&
          rrs_vm_register_native(vm, "ui.bind", script_gui_native, GINT_TO_POINTER(RR_GUI_BIND)) &&
          rrs_vm_register_native(vm, "ui.background", script_gui_native, GINT_TO_POINTER(RR_GUI_BACKGROUND)) &&
          rrs_vm_register_native(vm, "ui.font", script_gui_native, GINT_TO_POINTER(RR_GUI_FONT)) &&
          rrs_vm_register_native(vm, "ui.text_style", script_gui_native, GINT_TO_POINTER(RR_GUI_TEXT_STYLE)) &&
          rrs_vm_register_native(vm, "ui.wrap", script_gui_native, GINT_TO_POINTER(RR_GUI_WRAP)) &&
          rrs_vm_register_native(vm, "ui.root", script_gui_geometry, GINT_TO_POINTER(RR_GUI_ROOT)) &&
          rrs_vm_register_native(vm, "ui.shrinkwrap", script_gui_geometry, GINT_TO_POINTER(RR_GUI_SHRINKWRAP)) &&
          rrs_vm_register_native(vm, "ui.size", script_gui_geometry, GINT_TO_POINTER(RR_GUI_SIZE)) &&
          rrs_vm_register_native(vm, "ui.place", script_gui_geometry, GINT_TO_POINTER(RR_GUI_PLACE)) &&
          rrs_vm_register_native(vm, "ui.zoom", script_gui_geometry, GINT_TO_POINTER(RR_GUI_ZOOM)) &&
          rrs_vm_register_native(vm, "ui.opacity", script_gui_geometry, GINT_TO_POINTER(RR_GUI_OPACITY)) &&
          rrs_vm_register_native(vm, "ui.val", script_gui_value, NULL) &&
          rrs_vm_register_native(vm, "gui.panel", script_gui_native, GINT_TO_POINTER(RR_GUI_PANEL)) &&
          rrs_vm_register_native(vm, "gui.dialog", script_gui_native, GINT_TO_POINTER(RR_GUI_DIALOG)) &&
          rrs_vm_register_native(vm, "gui.message", script_gui_native, GINT_TO_POINTER(RR_GUI_MESSAGE)) &&
          rrs_vm_register_native(vm, "gui.add", script_gui_native, GINT_TO_POINTER(RR_GUI_ADD)) &&
          rrs_vm_register_native(vm, "gui.show", script_gui_native, GINT_TO_POINTER(RR_GUI_SHOW)) &&
          rrs_vm_register_native(vm, "gui.hide", script_gui_native, GINT_TO_POINTER(RR_GUI_HIDE)) &&
          rrs_vm_register_native(vm, "gui.destroy", script_gui_native, GINT_TO_POINTER(RR_GUI_DESTROY)) &&
          rrs_vm_register_native(vm, "control.set", script_gui_native, GINT_TO_POINTER(RR_GUI_SET)) &&
          rrs_vm_register_native(vm, "control.val", script_gui_value, NULL);
}

/* A typed, backend-neutral scripting entry point for routing blocks.
 * Only the native I/Q oscillator kind is implemented so far. All mutations
 * are delivered asynchronously to the core domain; scripts never touch GTK
 * widgets or audio engine internals. */
static bool native_routing_slot(const char *id, unsigned *slot) {
   unsigned value = 0;
   char extra = 0;
   if (!id || sscanf(id, "osc.%u%c", &value, &extra) != 1 || value < 1 || value > RR_AUDIO_OSC_MAX) {
      return false;
   }
   *slot = value;
   return true;
}
static bool native_routing_number(const rrs_value_t *value, double *out) {
   if (rrs_value_type(value) == RRS_INT) {
      *out = (double)rrs_value_int(value);
   } else if (rrs_value_type(value) == RRS_FLOAT) {
      *out = rrs_value_float(value);
   } else {
      return false;
   }
   return isfinite(*out);
}
static bool native_routing_wave(const char *name, unsigned *wave) {
   static const char *names[] = {"sine", "square", "triangle", "saw"};
   for (unsigned i = 0; i < G_N_ELEMENTS(names); i++) {
      if (!strcmp(name, names[i])) {
         *wave = i;
         return true;
      }
   }
   if (!strcmp(name, "sawtooth")) {
      *wave = 3;
      return true;
   }
   return false;
}
static rrs_value_t *native_routing_block(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *userdata) {
   int op = GPOINTER_TO_INT(userdata);
   rr_audio_osc_request_t req = {0};
   if ((op == 4 || op == 5) && argc == 2 && rrs_value_type(args[0]) == RRS_STRING && rrs_value_type(args[1]) == RRS_STRING) {
      const char *src = rrs_value_string(args[0]), *dst = rrs_value_string(args[1]);
      unsigned v = 0, m = 0;
      int a = 0, b = 0;
      bool pcm_rx = sscanf(dst, "vrig%u.pcm_rx%n", &v, &a) == 1 && a && !dst[a];
      if (!pcm_rx) {
         a = 0;
      }
      bool pcm_tx = !pcm_rx && sscanf(dst, "vrig%u.pcm_tx%n", &v, &a) == 1 && a && !dst[a];
      if ((pcm_rx || pcm_tx) && v < RR_SERCOM_VRIG_MAX && strlen(src) < 64) {
         rr_vrig_rx_route_t route = {.slot = v, .connect = op == 4, .tx = pcm_tx};
         g_strlcpy(route.source, src, sizeof(route.source));
         rr_vrig_rx_request(&route);
         return rrs_boolean(true);
      }
      a = 0;
      bool tx = sscanf(src, "vrig%u.serial_tx%n", &v, &a) == 1 && a && !src[a] && sscanf(dst, "modem%u.serial_rx%n", &m, &b) == 1 && b && !dst[b];
      a = b = 0;
      bool rx = !tx && sscanf(src, "modem%u.serial_tx%n", &m, &a) == 1 && a && !src[a] && sscanf(dst, "vrig%u.serial_rx%n", &v, &b) == 1 && b && !dst[b];
      if (tx || rx) {
         if (v >= RR_SERCOM_VRIG_MAX || !m || m > RR_LOCAL_MODEM_MAX) {
            rrs_vm_raise(vm, "Invalid virtual rig or modem slot");
            return NULL;
         }
         rr_sercom_serial_wire_t wire = {.vrig = v, .modem = op == 4 ? m : 0, .to_modem = tx};
         event_emit_message(&(rr_event_message_t){.name = RR_SERCOM_SERIAL_WIRE_REQUEST, .payload = &wire, .length = sizeof(wire)});
         return rrs_boolean(true);
      }
   }
   if ((op == 4 || op == 5) && argc == 2 && rrs_value_type(args[0]) == RRS_STRING && rrs_value_type(args[1]) == RRS_STRING &&
       g_str_has_prefix(rrs_value_string(args[0]), "control.")) {
      /* Control output to oscillator property input. */
      unsigned slot = 0;
      char property[24] = {0}, tail = 0;
      if (sscanf(rrs_value_string(args[1]), "osc.%u.%23[a-z]%c", &slot, property, &tail) != 2 || slot < 1 || slot > RR_AUDIO_OSC_MAX ||
          (strcmp(property, "frequency") && strcmp(property, "level") && strcmp(property, "waveform")) || strlen(rrs_value_string(args[0])) >= 64) {
         rrs_vm_raise(vm, "routing.connect(control.NAME, osc.N.frequency|level|waveform)");
         return NULL;
      }
      rr_audio_osc_control_request_t ctl = {.action = op == 4 ? 'B' : 'U', .slot = slot};
      g_strlcpy(ctl.source, rrs_value_string(args[0]), sizeof(ctl.source));
      g_strlcpy(ctl.property, property, sizeof(ctl.property));
      audio_request_oscillator_control(&ctl);
      return rrs_boolean(true);
   } else if (op == 4 || op == 5) {
      /* routing.connect/disconnect("osc.N.I"|"osc.N.Q", destination). */
      unsigned slot = 0;
      char pin = 0, tail = 0;
      if (argc != 2 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING ||
          sscanf(rrs_value_string(args[0]), "osc.%u.%c%c", &slot, &pin, &tail) != 2 || slot < 1 || slot > RR_AUDIO_OSC_MAX || (pin != 'I' && pin != 'Q') ||
          !*rrs_value_string(args[1]) || strlen(rrs_value_string(args[1])) >= sizeof(req.target)) {
         rrs_vm_raise(vm, "routing.connect/disconnect(osc.N.I|Q, destination)");
         return NULL;
      }
      req.action = op == 4 ? 'C' : 'U';
      req.slot = slot;
      req.port = pin == 'Q';
      g_strlcpy(req.target, rrs_value_string(args[1]), sizeof(req.target));
   } else if (op == 6) {
      /* routing.control.set("control.NAME", numeric_value) */
      double number = 0;
      if (argc != 2 || rrs_value_type(args[0]) != RRS_STRING || !native_routing_number(args[1], &number) ||
          !g_str_has_prefix(rrs_value_string(args[0]), "control.") || strlen(rrs_value_string(args[0])) >= 64) {
         rrs_vm_raise(vm, "routing.control.set(control.NAME, number)");
         return NULL;
      }
      rr_audio_osc_control_request_t ctl = {.action = 'V', .value = number};
      g_strlcpy(ctl.source, rrs_value_string(args[0]), sizeof(ctl.source));
      audio_request_oscillator_control(&ctl);
      return rrs_boolean(true);
   } else if (op == 1) {
      /* routing.block.create("oscillator", slot, Hz, dBFS, waveform) */
      double slot = 0, hz = 0, db = 0;
      unsigned wave = 0;
      if (argc != 5 || rrs_value_type(args[0]) != RRS_STRING || strcmp(rrs_value_string(args[0]), "oscillator") || !native_routing_number(args[1], &slot) ||
          !native_routing_number(args[2], &hz) || !native_routing_number(args[3], &db) || rrs_value_type(args[4]) != RRS_STRING ||
          !native_routing_wave(rrs_value_string(args[4]), &wave) || slot < 1 || slot > RR_AUDIO_OSC_MAX || slot != floor(slot)) {
         rrs_vm_raise(vm, "routing.block.create(oscillator, slot 1..8, Hz, dBFS, sine|square|triangle|saw)");
         return NULL;
      }
      req = (rr_audio_osc_request_t){
         .action = 'A', .slot = (unsigned)slot, .config = {.active = true, .frequency_hz = hz, .level_db = db, .waveform = wave, .route = 'M'}};
   } else if (op == 2) {
      /* routing.block.set("osc.1", "frequency"|"level"|"waveform", value) */
      unsigned slot = 0, wave = 0;
      double number = 0;
      if (argc != 3 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING ||
          !native_routing_slot(rrs_value_string(args[0]), &slot)) {
         rrs_vm_raise(vm, "routing.block.set(osc.N, property, value)");
         return NULL;
      }
      const char *property = rrs_value_string(args[1]);
      if (!strcmp(property, "waveform") && rrs_value_type(args[2]) == RRS_STRING) {
         if (!native_routing_wave(rrs_value_string(args[2]), &wave)) {
            rrs_vm_raise(vm, "Unknown oscillator waveform");
            return NULL;
         }
         number = wave;
      } else if ((strcmp(property, "frequency") && strcmp(property, "level") && strcmp(property, "waveform")) || !native_routing_number(args[2], &number)) {
         rrs_vm_raise(vm, "Supported oscillator properties: frequency, level, waveform");
         return NULL;
      }
      req.action = 'P';
      req.slot = slot;
      req.number = number;
      g_strlcpy(req.property, property, sizeof(req.property));
   } else {
      /* routing.block.remove("osc.1") */
      unsigned slot = 0;
      if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING || !native_routing_slot(rrs_value_string(args[0]), &slot)) {
         rrs_vm_raise(vm, "routing.block.remove(osc.N)");
         return NULL;
      }
      req.action = 'D';
      req.slot = slot;
   }
   audio_request_oscillator(&req);
   return rrs_boolean(true); /* submitted, not a synchronous processing ack */
}

/* One shared utility core for GUI/TUI/scripts. Mutations are submitted to
 * the core event domain; success means submitted, not synchronously applied.
 * Macro playback should await the route.changed event before dependent reads. */
static bool native_utility_slot(const char *id, unsigned *slot) {
   int consumed = 0;
   unsigned number = 0;
   if (!id || sscanf(id, "proc.utility.%u%n", &number, &consumed) != 1 || !consumed || id[consumed] || number < 1 || number > RR_AUDIO_UTILITY_MAX) {
      return false;
   }
   *slot = number;
   return true;
}
static void native_utility_dict_put(rrs_value_t *dict, const char *key, rrs_value_t *value) {
   if (value) {
      rrs_dict_put(dict, key, value);
      rrs_value_free(value);
   }
}
static rrs_value_t *native_utility_state(unsigned slot) {
   rr_audio_utility_info_t info;
   if (!rr_audio_utility_get(slot, &info)) {
      return rrs_null();
   }
   rrs_value_t *dict = rrs_dictionary();
   if (!dict) {
      return NULL;
   }
   char id[64], kind[2] = {info.kind, 0}, route[2] = {info.route, 0};
   g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
   native_utility_dict_put(dict, "id", rrs_string(id));
   native_utility_dict_put(dict, "kind", rrs_string(kind));
   native_utility_dict_put(dict, "route", rrs_string(route));
   route[0] = info.route_b;
   native_utility_dict_put(dict, "route_b", rrs_string(route));
   native_utility_dict_put(dict, "rate_hz", rrs_integer(info.rate_hz));
   native_utility_dict_put(dict, "rate_auto", rrs_boolean(info.rate_auto));
   native_utility_dict_put(dict, "muted_pcm", rrs_boolean(info.muted_pcm));
   native_utility_dict_put(dict, "threshold", rrs_floating(info.threshold));
   native_utility_dict_put(dict, "value", rrs_floating(info.value));
   native_utility_dict_put(dict, "reduction_db", rrs_floating(info.reduction_db));
   native_utility_dict_put(dict, "notch_hold_ms", rrs_floating(info.notch_hold_ms));
   native_utility_dict_put(dict, "notch_cw_enabled", rrs_boolean(info.notch_cw_enabled));
   native_utility_dict_put(dict, "notch_carrier_enabled", rrs_boolean(info.notch_carrier_enabled));
   native_utility_dict_put(dict, "notch_cw_detect_ms", rrs_floating(info.notch_cw_detect_ms));
   native_utility_dict_put(dict, "notch_carrier_detect_ms", rrs_floating(info.notch_carrier_detect_ms));
   native_utility_dict_put(dict, "notch_cw_tail_ms", rrs_floating(info.notch_cw_tail_ms));
   native_utility_dict_put(dict, "notch_carrier_tail_ms", rrs_floating(info.notch_carrier_tail_ms));
   native_utility_dict_put(dict, "notch_max_cw", rrs_integer(info.notch_max_cw));
   native_utility_dict_put(dict, "notch_max_carriers", rrs_integer(info.notch_max_carriers));
   native_utility_dict_put(dict, "notch_count", rrs_integer(info.notch_count));
   native_utility_dict_put(dict, "notch_hz", rrs_floating(info.notch_hz));
   native_utility_dict_put(dict, "notch_width_hz", rrs_floating(info.notch_width_hz));
   native_utility_dict_put(dict, "notch_active", rrs_boolean(info.notch_active));
   native_utility_dict_put(dict, "control", rrs_string(info.control));
   native_utility_dict_put(dict, "source_a", rrs_string(info.source_a));
   native_utility_dict_put(dict, "source_b", rrs_string(info.source_b));
   native_utility_dict_put(dict, "selected_source", rrs_string(info.selected_source));
   native_utility_dict_put(dict, "manual_source", rrs_string(info.manual_source));
   native_utility_dict_put(dict, "auto", rrs_boolean(info.auto_follow));
   native_utility_dict_put(dict, "mixer_running", rrs_boolean(info.mixer_running));
   native_utility_dict_put(dict, "cos", rrs_boolean(info.speech_detected));
   native_utility_dict_put(dict, "score", rrs_floating(info.score));
   return dict;
}

/* Export actual core state as replayable, ordered RustyScript statements.
 * Escape source names rather than interpolating untrusted device labels. */
static void native_utility_append_wire(GString *script, const char *id, unsigned pin, const char *source) {
   if (!source || !*source) {
      return;
   }
   char *escaped = g_strescape(source, NULL);
   g_string_append_printf(script, "routing.utility.wire(\"%s\", %u, \"%s\", true);\n", id, pin, escaped);
   g_free(escaped);
}
static rrs_value_t *native_utility_export(void) {
   GString *script = g_string_new("// RustyRig utility patchbay snapshot. Run after audio initialization.\n"
                                  "// Operations share the GTK/TUI core event queue and execute in order.\n");
   if (!script) {
      return NULL;
   }
   const struct {
      char kind;
      const char *name;
   } names[] = {{'G', "gate"},  {'S', "squelch"},    {'L', "limiter"},      {'V', "speech"},    {'N', "noise"},    {'C', "comfort"},       {'W', "switch"},
                {'D', "split"}, {'M', "mono-mixer"}, {'T', "stereo-mixer"}, {'R', "resampler"}, {'E', "listener"}, {'P', "multi-selector"}, {'F', "autonotch"}};
   for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
      rr_audio_utility_info_t info;
      if (!rr_audio_utility_get(slot, &info)) {
         continue;
      }
      const char *kind = NULL;
      for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
         if (names[i].kind == info.kind) {
            kind = names[i].name;
            break;
         }
      }
      if (!kind) {
         continue;
      }
      char id[64];
      g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
      unsigned rate = info.kind == 'R' && info.rate_auto ? 0 : info.rate_hz;
      g_string_append_printf(script, "routing.utility.create(\"%s\", %u, %u);\n", kind, slot, rate);
      /* Runtime accepts explicit properties after creation. */
      if (info.kind == 'G' || info.kind == 'S' || info.kind == 'V') {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"threshold\", %.7g);\n", id, (double)info.threshold);
      }
      if (info.kind == 'G' || info.kind == 'S') {
         g_string_append_printf(script,
                                "routing.utility.set(\"%s\", \"offset\", %.7g);\n"
                                "routing.utility.set(\"%s\", \"adaptive\", %u);\n"
                                "routing.utility.set(\"%s\", \"comfort\", %u);\n",
                                id, (double)info.offset, id, info.adaptive ? 1u : 0u, id, info.comfort ? 1u : 0u);
      }
      if (info.kind == 'F') {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"reduction_db\", %.7g);\n", id, (double)info.reduction_db);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_cw_enabled\", %u);\n", id, info.notch_cw_enabled ? 1u : 0u);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_carrier_enabled\", %u);\n", id, info.notch_carrier_enabled ? 1u : 0u);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_cw_detect_ms\", %.7g);\n", id, (double)info.notch_cw_detect_ms);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_carrier_detect_ms\", %.7g);\n", id, (double)info.notch_carrier_detect_ms);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_cw_tail_ms\", %.7g);\n", id, (double)info.notch_cw_tail_ms);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_carrier_tail_ms\", %.7g);\n", id, (double)info.notch_carrier_tail_ms);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_max_cw\", %u);\n", id, info.notch_max_cw);
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"notch_max_carriers\", %u);\n", id, info.notch_max_carriers);
      }
      if (info.kind == 'L') {
         g_string_append_printf(script,
                                "routing.utility.set(\"%s\", \"ceiling\", %.7g);\n"
                                "routing.utility.set(\"%s\", \"mode\", %u);\n",
                                id, (double)info.threshold, id, info.limiter_mode);
      }
      if (info.kind == 'N' || info.kind == 'C') {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"level\", %.7g);\n", id, (double)info.value);
      }
      if (info.kind == 'W' || info.kind == 'D') {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"select\", %.7g);\n", id, (double)info.value);
      }
      if (info.kind == 'M' || info.kind == 'T' || info.kind == 'R' || info.kind == 'E' || info.kind == 'P') {
         for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
            char source[64] = "";
            unsigned mask = 0;
            if (!rr_audio_utility_mix_input(slot, j, source, sizeof(source), &mask) || !mask) {
               continue;
            }
            if (mask & 1u) {
               native_utility_append_wire(script, id, RR_UTILITY_IN_A, source);
            }
            if (mask & 2u) {
               native_utility_append_wire(script, id, RR_UTILITY_IN_B, source);
            }
         }
      } else {
         native_utility_append_wire(script, id, RR_UTILITY_IN_A, info.source_a);
         native_utility_append_wire(script, id, RR_UTILITY_IN_B, info.source_b);
      }
      native_utility_append_wire(script, id, info.kind == 'V' ? RR_UTILITY_THRESHOLD : RR_UTILITY_CONTROL, info.control);
      if (info.kind == 'E' || info.kind == 'P') {
         for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
            char source[64] = "";
            unsigned mask = 0;
            if (!rr_audio_utility_mix_input(slot, j, source, sizeof(source), &mask) || !mask) {
               continue;
            }
            char *escaped = g_strescape(source, NULL);
            g_string_append_printf(script, "routing.utility.set(\"%s\", \"checked\", \"%s:%u\");\n", id, escaped,
                                   rr_audio_utility_listener_checked(slot, j) ? 1u : 0u);
            g_free(escaped);
         }
         if (info.kind == 'E') {
            g_string_append_printf(script, "routing.utility.set(\"%s\", \"auto\", %s);\n", id, info.auto_follow ? "true" : "false");
         }
      }
      char route = info.route;
      if (strchr("LRSM", route)) {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"route\", \"%c\");\n", id, route);
      }
      if (info.kind == 'T' || info.kind == 'D' || info.kind == 'E') {
         route = info.route_b;
         if (strchr("LRSM", route)) {
            g_string_append_printf(script, "routing.utility.set(\"%s\", \"route_b\", \"%c\");\n", id, route);
         }
      }
      if (info.muted_pcm) {
         g_string_append_printf(script, "routing.utility.set(\"%s\", \"muted_pcm\", true);\n", id);
      }
   }
   rrs_value_t *result = rrs_string(script->str);
   g_string_free(script, TRUE);
   return result;
}

/* No second remote editor transport: scripts and GTK use the same core
 * administrative command event and server-side owner/superadmin checks.
 * These operations return QUEUED, not proof of remote application. */
static rrs_value_t *native_server_audio(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *userdata) {
   unsigned op = GPOINTER_TO_UINT(userdata);
   if (op == 3) {
      if (argc != 0) {
         rrs_vm_raise(vm, "routing.server.audio.default()");
         return NULL;
      }
      return rrs_string(rr_audio_route_default());
   }
   if ((op == 1 && argc != 1) || (op == 2 && argc != 3) || argc < 1 || rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, op == 1 ? "routing.server.audio.refresh(profile)" : "routing.server.audio.save(profile, revision, snapshot)");
      return NULL;
   }
   const char *profile = rrs_value_string(args[0]);
   if (!profile || !*profile || strlen(profile) >= 128) {
      rrs_vm_raise(vm, "Expected a configured server profile name");
      return NULL;
   }
   char revision[32] = "";
   const char *snapshot = "";
   if (op == 2) {
      if (rrs_value_type(args[1]) != RRS_INT || rrs_value_int(args[1]) < 0 || rrs_value_type(args[2]) != RRS_STRING) {
         rrs_vm_raise(vm, "Revision must be a nonnegative integer; snapshot must be text");
         return NULL;
      }
      snapshot = rrs_value_string(args[2]);
      rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
      char problem[256] = {0};
      const bool valid = rr_audio_route_document_parse(snapshot, document, problem, sizeof(problem));
      g_free(document);
      if (!valid) {
         rrs_vm_raise(vm, problem[0] ? problem : "Invalid v6 server audio routing snapshot");
         return NULL;
      }
      g_snprintf(revision, sizeof(revision), "%" G_GINT64_FORMAT, (gint64)rrs_value_int(args[1]));
   }
   dict *request = dict_new();
   if (!request) {
      return NULL;
   }
   char *id = g_uuid_string_random();
   if (!id) {
      dict_free(request);
      return NULL;
   }
   dict_add(request, "profile", profile);
   dict_add(request, "client.request.id", id);
   dict_add(request, "command", op == 1 ? "audio-routing-get" : "audio-routing-put");
   dict_add(request, "tail", snapshot);
   dict_add(request, "target", revision);
   event_emit_dict("client.admin.command-request", NULL, request);
   dict_free(request);
   g_free(id);
   return rrs_boolean(true);
}

/* The isolated page layout VM describes widgets only. Navigation and
 * action handling belong to the calling RustyScript. */
static rrs_value_t *native_wizard_pages(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "ui.wizard.pages(server_or_client)");
      return NULL;
   }
   GPtrArray *names = rrclient_ui_wizard_pages(rrs_value_string(args[0]));
   rrs_value_t *pages = rrs_array();
   for (guint i = 0; i < names->len; i++) {
      const char *name = g_ptr_array_index(names, i);
      rrui_form_t *form = rrclient_ui_layout_load_backend(name, RRUI_GTK3, RRUI_PANEL, NULL, 0, NULL);
      if (!form) {
         continue;
      }
      rrui_field_t root;
      if (!rrui_form_field(form, 0, &root)) {
         rrui_form_free(form);
         continue;
      }
      rrs_value_t *page = rrs_dictionary(), *fields = rrs_array();
      native_utility_dict_put(page, "file", rrs_string(name));
      native_utility_dict_put(page, "id", rrs_string(root.widget->id));
      native_utility_dict_put(page, "title", rrs_string(root.widget->label));
      for (size_t j = 1; j < rrui_form_count(form); j++) {
         rrui_field_t field;
         if (!rrui_form_field(form, j, &field) || !field.visible) {
            continue;
         }
         const rrui_widget_t *w = field.widget;
         const char *kind = NULL;
         switch (w->kind) {
         case RRUI_LABEL: kind = "label"; break;
         case RRUI_ENTRY: kind = w->masked ? "password" : "entry"; break;
         case RRUI_CHECKBOX: kind = "check"; break;
         case RRUI_BUTTON: kind = "button"; break;
         case RRUI_ROW: kind = "row"; break;
         case RRUI_COLUMN: case RRUI_PANEL: kind = "column"; break;
         default: break;
         }
         if (!kind) {
            continue;
         }
         rrs_value_t *item = rrs_dictionary();
         native_utility_dict_put(item, "id", rrs_string(w->id));
         native_utility_dict_put(item, "parent", rrs_string(w->parent));
         native_utility_dict_put(item, "kind", rrs_string(kind));
         native_utility_dict_put(item, "label", rrs_string(w->label));
         native_utility_dict_put(item, "action", rrs_string(w->action));
         native_utility_dict_put(item, "value", rrs_string(w->kind == RRUI_CHECKBOX ? (field.checked ? "true" : "false") : field.value));
         rrs_array_append(fields, item);
         rrs_value_free(item);
      }
      native_utility_dict_put(page, "fields", fields);
      rrs_array_append(pages, page);
      rrs_value_free(page);
      rrui_form_free(form);
   }
   g_ptr_array_unref(names);
   return pages;
}

/* Discover executable page scripts without interpreting them as UI layouts. */
static rrs_value_t *native_wizard_entries(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "ui.wizard.entries(server_or_client)");
      return NULL;
   }
   GPtrArray *files = rrclient_ui_wizard_pages(rrs_value_string(args[0]));
   rrs_value_t *pages = rrs_array();
   for (guint i = 0; i < files->len; i++) {
      const char *file = g_ptr_array_index(files, i);
      const char *base = strrchr(file, '/');
      base = base ? base + 1 : file;
      const char *scope = strchr(base, '-');
      scope = scope ? strchr(scope + 1, '-') : NULL;
      if (!scope || !scope[1]) continue;
      char *title = g_strdup(scope + 1);
      char *suffix = strrchr(title, '.');
      if (suffix) *suffix = 0;
      for (char *p = title; *p; p++) if (*p == '-') *p = ' ';
      if (*title) title[0] = g_ascii_toupper(title[0]);
      rrs_value_t *item = rrs_dictionary();
      native_utility_dict_put(item, "file", rrs_string(file));
      native_utility_dict_put(item, "title", rrs_string(title));
      rrs_array_append(pages, item);
      rrs_value_free(item);
      g_free(title);
   }
   g_ptr_array_unref(files);
   return pages;
}

extern rrscript_host_t *rrclient_script_host;
static rrs_value_t *native_wizard_module(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 2 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_BOOL) {
      rrs_vm_raise(vm, "ui.wizard.module(cfgwizard/name.rrs,load_bool)");
      return NULL;
   }
   const char *name = rrs_value_string(args[0]);
   if (!g_str_has_prefix(name, "cfgwizard/") || strchr(name + 10, '/') ||
       strstr(name, "..") || !g_str_has_suffix(name, ".rrs")) {
      rrs_vm_raise(vm, "Expected a local cfgwizard/name.rrs");
      return NULL;
   }
   char *error = NULL;
   bool ok = rrs_value_bool(args[1])
      ? rrscript_host_load(rrclient_script_host, name, &error)
      : rrscript_host_unload(rrclient_script_host, name, &error);
   if (!ok) {
      Log(LOG_WARN, "cfgwizard", "%s %s failed: %s", rrs_value_bool(args[1]) ? "Load" : "Unload",
          name, error ? error : "unknown error");
   }
   g_free(error);
   return rrs_boolean(ok);
}
/* Generic synchronous lifecycle signal. Page scripts validate or update
 * shared state; the controller remains ignorant of each page's contents. */
static rrs_value_t *native_wizard_signal(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 2 || rrs_value_type(args[0]) != RRS_STRING ||
       rrs_value_type(args[1]) != RRS_STRING) {
      rrs_vm_raise(vm, "ui.wizard.signal(enter|leave|validate,page_file)");
      return NULL;
   }
   const char *action = rrs_value_string(args[0]);
   const char *page = rrs_value_string(args[1]);
   if ((strcmp(action, "enter") && strcmp(action, "leave") && strcmp(action, "validate")) ||
       !g_str_has_prefix(page, "cfgwizard/") || strchr(page + 10, '/') ||
       strlen(page) > 160) {
      rrs_vm_raise(vm, "Invalid wizard page lifecycle signal");
      return NULL;
   }
   return rrs_boolean(rrscript_host_wizard_signal(vm, page, action));
}

static rrs_value_t *native_wizard_attach(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)args;
   (void)unused;
   if (argc) {
      rrs_vm_raise(vm, "ui.wizard.attach()");
      return NULL;
   }
   if (!rrscript_host_wizard_attach(vm)) {
      rrs_vm_raise(vm, "Wizard page has no active controller; open the setup wizard to run this page");
      return NULL;
   }
   return rrs_boolean(true);
}

/* Bounded arrays are values in RustyScript. Expose safe inspection for
 * scripts that build arbitrary numbers of controls from catalog data. */
static rrs_value_t *native_wizard_array(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *user) {
   const bool at = GPOINTER_TO_INT(user) != 0;
   if (argc != (at ? 2 : 1) || rrs_value_type(args[0]) != RRS_ARRAY ||
       (at && rrs_value_type(args[1]) != RRS_INT)) {
      rrs_vm_raise(vm, "ui.wizard.count(array) / ui.wizard.at(array,index)");
      return NULL;
   }
   if (!at) {
      return rrs_integer(rrs_array_length(args[0]));
   }
   int64_t index = rrs_value_int(args[1]);
   const rrs_value_t *value = index >= 0 && (uint64_t)index < rrs_array_length(args[0])
      ? rrs_array_get(args[0], (size_t)index) : NULL;
   return value ? rrs_value_copy(value) : rrs_null();
}

/* Graph planning is pure. These operations do not send anything to a
 * server, claim hardware or modify an existing route. The script submits
 * the returned document with the normal revision-checked audio.save API. */
static bool script_card_name(const char *uri, char name[256]) {
   if (!uri || !*uri || !strcmp(uri, "none")) {
      name[0] = 0;
      return true;
   }
   if (!rr_audio_device_uri_normalize(uri, name, 256)) {
      return false;
   }
   if (!strcmp(name, "pulse:default")) {
      g_strlcpy(name, "default", 256);
   } else if (!strcmp(name, "none")) {
      name[0] = 0;
   }
   return true;
}
static rrs_value_t *native_config_audio(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *user) {
   const unsigned op = GPOINTER_TO_UINT(user);
   if (argc != (op == 0 ? 1 : op == 1 ? 6 : 4) ||
       rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "server.config.audio.cards(snapshot), add(snapshot,rx,tx,rate,rx_channels,tx_channels), wire(snapshot,uuid,rx,tx)");
      return NULL;
   }
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rrs_value_t *result = NULL;
   if (!rr_audio_route_document_parse(rrs_value_string(args[0]), doc, NULL, 0)) {
      goto done;
   }
   if (op == 0) {
      result = rrs_array();
      for (unsigned i = 0; i < doc->capture_count; i++) {
         const rr_audio_route_capture_node_t *card = &doc->captures[i];
         const rr_audio_route_sink_node_t *sink = card->sink_ref && card->sink_ref <= doc->sink_count
            ? &doc->sinks[card->sink_ref - 1] : NULL;
         rrs_value_t *row = rrs_dictionary();
         native_utility_dict_put(row, "capture", rrs_string(card->name));
         native_utility_dict_put(row, "playback", rrs_string(sink ? sink->name : ""));
         native_utility_dict_put(row, "capture_channels", rrs_integer(card->channels));
         native_utility_dict_put(row, "playback_channels", rrs_integer(sink ? sink->channels : 0));
         native_utility_dict_put(row, "virtual", rrs_boolean(card->virtual_slot != 0));
         rrs_array_append(result, row);
         rrs_value_free(row);
      }
      goto done;
   }
   const unsigned rx_arg = op == 1 ? 1 : 2, tx_arg = rx_arg + 1;
   char rx[256], tx[256];
   if (rrs_value_type(args[rx_arg]) != RRS_STRING || rrs_value_type(args[tx_arg]) != RRS_STRING ||
       !script_card_name(rrs_value_string(args[rx_arg]), rx) || !script_card_name(rrs_value_string(args[tx_arg]), tx) ||
       (!rx[0] && !tx[0])) {
      goto done;
   }
   int capture = -1, playback = -1;
   for (unsigned i = 0; i < doc->capture_count; i++) {
      if (*rx && !strcmp(doc->captures[i].name, rx)) {
         capture = (int)i;
      }
   }
   for (unsigned i = 0; i < doc->sink_count; i++) {
      if (*tx && !strcmp(doc->sinks[i].name, tx)) {
         playback = (int)i;
      }
   }
   if (op == 1) {
      if (rrs_value_type(args[3]) != RRS_INT || rrs_value_type(args[4]) != RRS_INT || rrs_value_type(args[5]) != RRS_INT) {
         goto done;
      }
      int64_t rate = rrs_value_int(args[3]), rc = rrs_value_int(args[4]), tc = rrs_value_int(args[5]);
      if ((rate != 44100 && rate != 48000) || (rc != 1 && rc != 2) ||
          (tc != 2 && tc != 4 && tc != 6 && tc != 8)) {
         goto done;
      }
      /* Existing endpoints are not silently repurposed. */
      if (capture >= 0 || playback >= 0) {
         goto done;
      }
      if (doc->capture_count >= RR_AUDIO_ROUTE_MAX_CAPTURES ||
          (*tx && doc->sink_count >= RR_AUDIO_ROUTE_MAX_SINKS)) {
         goto done;
      }
      if (*rx && *tx && (g_str_has_prefix(rx, "alsa:") != g_str_has_prefix(tx, "alsa:"))) {
         goto done;
      }
      unsigned index = doc->capture_count++;
      rr_audio_route_capture_node_t *card = &doc->captures[index];
      memset(card, 0, sizeof(*card));
      card->x = 30.;
      card->y = 1000. + 260. * index + 850. * doc->rig_count;
      if (*rx) {
         g_strlcpy(card->name, rx, sizeof(card->name));
         card->channels = (unsigned)rc;
         card->sample_rate_hz = (unsigned)rate;
      }
      if (*tx) {
         unsigned si = doc->sink_count++;
         rr_audio_route_sink_node_t *sink = &doc->sinks[si];
         memset(sink, 0, sizeof(*sink));
         g_strlcpy(sink->name, tx, sizeof(sink->name));
         sink->channels = (unsigned)tc;
         sink->sample_rate_hz = (unsigned)rate;
         sink->x = card->x;
         sink->y = card->y;
         card->sink_ref = si + 1;
      }
   } else {
      if (rrs_value_type(args[1]) != RRS_STRING ||
          (*rx && capture < 0) || (*tx && playback < 0)) {
         goto done;
      }
      const char *uuid = rrs_value_string(args[1]);
      bool found = false;
      for (unsigned i = 0; i < doc->rig_count; i++) {
         if (!g_ascii_strcasecmp(doc->rigs[i].uuid, uuid)) {
            found = true;
            break;
         }
      }
      if (!found) {
         goto done;
      }
      /* A wizard may add missing lanes, but must not replace custom
       * routing or add another physical device to an already wired lane. */
      bool rx_seen[2] = {false, false}, tx_seen[2] = {false, false};
      for (unsigned i = 0; capture >= 0 && i < doc->capture_edge_count; i++) {
         const rr_audio_route_capture_edge_t *e = &doc->capture_edges[i];
         if (g_ascii_strcasecmp(e->rig_uuid, uuid)) {
            continue;
         }
         if (e->capture_index != (unsigned)capture || e->source_channel != e->target_channel || e->target_channel >= 2) {
            goto done;
         }
         rx_seen[e->target_channel] = true;
      }
      for (unsigned i = 0; playback >= 0 && i < doc->sink_edge_count; i++) {
         const rr_audio_route_sink_edge_t *e = &doc->sink_edges[i];
         if (g_ascii_strcasecmp(e->rig_uuid, uuid)) {
            continue;
         }
         if (e->sink_index != (unsigned)playback || e->source_channel != e->sink_channel || e->source_channel >= 2) {
            goto done;
         }
         tx_seen[e->source_channel] = true;
      }
      for (unsigned ch = 0; capture >= 0 && ch < doc->captures[capture].channels; ch++) {
         if (rx_seen[ch]) {
            continue;
         }
         if (doc->capture_edge_count >= RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES) {
            goto done;
         }
         rr_audio_route_capture_edge_t *e = &doc->capture_edges[doc->capture_edge_count++];
         memset(e, 0, sizeof(*e));
         g_strlcpy(e->rig_uuid, uuid, sizeof(e->rig_uuid));
         e->capture_index = (unsigned)capture;
         e->source_channel = e->target_channel = ch;
         e->gain_percent = 100;
      }
      for (unsigned ch = 0; playback >= 0 && ch < 2; ch++) {
         if (tx_seen[ch]) {
            continue;
         }
         if (doc->sink_edge_count >= RR_AUDIO_ROUTE_MAX_SINK_EDGES) {
            goto done;
         }
         rr_audio_route_sink_edge_t *e = &doc->sink_edges[doc->sink_edge_count++];
         memset(e, 0, sizeof(*e));
         g_strlcpy(e->rig_uuid, uuid, sizeof(e->rig_uuid));
         e->sink_index = (unsigned)playback;
         e->source_channel = e->sink_channel = ch;
         e->gain_percent = 100;
      }
   }
   char *snapshot = rr_audio_route_document_format(doc);
   if (snapshot) {
      if (rr_audio_route_document_parse(snapshot, doc, NULL, 0)) {
         result = rrs_string(snapshot);
      }
      g_free(snapshot);
   }
done:
   g_free(doc);
   return result ? result : rrs_null();
}

/* All requests go through the established authenticated admin transport.
 * No generic remote configuration setter or privileged script VM. */
static rrs_value_t *native_server_config(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *user) {
   unsigned op = GPOINTER_TO_UINT(user);
   if (op == 0) {
      if (argc) {
         rrs_vm_raise(vm, "server.config.profile()");
         return NULL;
      }
      const char *profile = rrclient_selected_server();
      return rrs_string(profile ? profile : "");
   }
   const int required = op == 2 ? 2 : 1;
   if ((argc != required && argc != required + 1) || rrs_value_type(args[0]) != RRS_STRING ||
       (op == 2 && rrs_value_type(args[1]) != RRS_DICT) ||
       (argc == required + 1 && rrs_value_type(args[required]) != RRS_STRING)) {
      rrs_vm_raise(vm, "server.config.refresh(profile) / server.config.rig.save(profile, fields)");
      return NULL;
   }
   const char *profile = rrs_value_string(args[0]);
   const char *owner = argc == required + 1 ? rrs_value_string(args[required]) : "";
   if (!profile || !*profile || strlen(profile) >= 128 ||
       (owner && *owner && !g_uuid_string_is_valid(owner))) {
      return rrs_boolean(false);
   }
   char *payload = NULL;
   if (op == 2) {
      static const char *const keys[] = {
         "alias", "type", "device", "model", "baud", "tx_enabled", "vfos", "create",
         "name", "reconnect_interval", "state_interval", "hamlib_timeout",
         "rx_independent", "audio_per_vfo", "audio_backend", "audio_rate", "audio_mode"
      };
      GKeyFile *kf = g_key_file_new();
      for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
         const rrs_value_t *v = rrs_value_field(args[1], keys[i]);
         if (!v || rrs_value_type(v) == RRS_NULL) {
            continue;
         }
         if (rrs_value_type(v) == RRS_STRING) {
            g_key_file_set_string(kf, "backend", keys[i], rrs_value_string(v));
         } else if (rrs_value_type(v) == RRS_BOOL) {
            g_key_file_set_boolean(kf, "backend", keys[i], rrs_value_bool(v));
         } else if (rrs_value_type(v) == RRS_INT) {
            g_key_file_set_int64(kf, "backend", keys[i], rrs_value_int(v));
         } else {
            g_key_file_unref(kf);
            return rrs_boolean(false);
         }
      }
      payload = g_key_file_to_data(kf, NULL, NULL);
      g_key_file_unref(kf);
      if (!payload || strlen(payload) > 4096) {
         g_free(payload);
         return rrs_boolean(false);
      }
   }
   dict *request = dict_new();
   if (!request) {
      g_free(payload);
      return rrs_boolean(false);
   }
   char *id = g_uuid_string_random();
   dict_add(request, "profile", profile);
   dict_add(request, "client.request.id", id);
   dict_add(request, "command", op == 2 ? "rig-backend-stage" : "server-config-catalog-get");
   if (owner && *owner) {
      dict_add(request, "mesh.owner", owner);
   }
   dict_add(request, "tail", payload ? payload : "");
   dict_add(request, "target", "");
   event_emit_dict("client.admin.command-request", NULL, request);
   dict_free(request);
   g_free(payload);
   g_free(id);
   return rrs_boolean(true);
}

/* Narrow setup write transport: caller supplies original values for CAS.
 * No passwords, arbitrary config keys, paths or module code are accepted. */
static rrs_value_t *native_setup_put(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *user) {
   const unsigned op = GPOINTER_TO_UINT(user);
   if ((argc != 2 && argc != 3) || rrs_value_type(args[0]) != RRS_STRING ||
       rrs_value_type(args[1]) != RRS_DICT || (argc == 3 && rrs_value_type(args[2]) != RRS_STRING)) {
      rrs_vm_raise(vm, "server.config.setting.save(profile,fields[,owner]) / server.config.user.save(profile,fields[,owner]) / server.config.user.add(profile,fields[,owner])");
      return NULL;
   }
   const char *profile = rrs_value_string(args[0]);
   const char *owner = argc == 3 ? rrs_value_string(args[2]) : "";
   if (!profile || !*profile || strlen(profile) >= 128 ||
       (owner && *owner && !g_uuid_string_is_valid(owner))) {
      return rrs_boolean(false);
   }
   static const char *const setting_keys[] = {"key", "expected", "value"};
   static const char *const user_keys[] = {"name", "permissions", "enabled", "maxsessions",
       "expected_permissions", "expected_enabled", "expected_maxsessions"};
   const char *const *keys = op == 0 ? setting_keys : user_keys;
   size_t count = op == 0 ? G_N_ELEMENTS(setting_keys) : G_N_ELEMENTS(user_keys);
   dict *fields = dict_new();
   dict *request = dict_new();
   bool ok = fields && request;
   for (size_t i = 0; ok && i < count; i++) {
      const rrs_value_t *v = rrs_value_field(args[1], keys[i]);
      if (!v || rrs_value_type(v) == RRS_NULL) {
         continue;
      }
      if (rrs_value_type(v) != RRS_STRING || strlen(rrs_value_string(v)) > 4096) {
         ok = false;
         break;
      }
      dict_add(fields, keys[i], rrs_value_string(v));
   }
   char *json = ok ? dict2json(fields) : NULL;
   if (json) {
      char *id = g_uuid_string_random();
      dict_add(request, "profile", profile);
      dict_add(request, "client.request.id", id);
      if (owner && *owner) {
         dict_add(request, "mesh.owner", owner);
      }
      dict_add(request, "command", op == 0 ? "server-config-setting-put" :
         op == 1 ? "server-config-user-put" : "server-config-user-add");
      dict_add(request, "tail", json);
      dict_add(request, "target", "");
      event_emit_dict("client.admin.command-request", NULL, request);
      g_free(id);
   }
   ok = json != NULL;
   free(json);
   dict_free(fields);
   dict_free(request);
   return rrs_boolean(ok);
}

/* SrvRouting's rig-group name is a script identifier, NOT a remote rig
 * identity. Read-only and per server profile; editing these annotations
 * never grants PTT authority or changes the server graph. */
static rrs_value_t *script_rig_group_record(const rr_rig_group_info_t *info) {
   rrs_value_t *value=rrs_dictionary();
   if (!value) return NULL;
   native_utility_dict_put(value,"uuid",rrs_string(info->uuid));
   native_utility_dict_put(value,"name",rrs_string(info->name));
   native_utility_dict_put(value,"label",rrs_string(info->label));
   native_utility_dict_put(value,"description",rrs_string(info->description));
   return value;
}
static rrs_value_t *native_server_rig_group(rrs_vm_t *vm,int argc,
                   const rrs_value_t *const args[],void *userdata) {
   const unsigned op=GPOINTER_TO_UINT(userdata);
   if (argc != (op==1?1:2) || rrs_value_type(args[0])!=RRS_STRING ||
       (op==2 && rrs_value_type(args[1])!=RRS_STRING)) {
      rrs_vm_raise(vm,op==1 ? "routing.server.rig_group.list(profile)" :
                              "routing.server.rig_group.get(profile, name)");
      return NULL;
   }
   const char *profile=rrs_value_string(args[0]);
   if (!profile || !*profile || strlen(profile)>127) {
      rrs_vm_raise(vm,"Invalid server profile");
      return NULL;
   }
   GPtrArray *groups=rr_rig_group_list(profile);
   rrs_value_t *out=op==1?rrs_array():rrs_null();
   if (op==1) {
      for (guint i=0;i<groups->len;i++) {
         const rr_rig_group_info_t *info=g_ptr_array_index(groups,i);
         rrs_value_t *entry=script_rig_group_record(info);
         if (entry) {
            rrs_array_append(out,entry);
            rrs_value_free(entry);
         }
      }
   } else {
      const char *name=rrs_value_string(args[1]);
      for (guint i=0;i<groups->len;i++) {
         const rr_rig_group_info_t *info=g_ptr_array_index(groups,i);
         if (!strcmp(name,info->name)) {
            rrs_value_free(out);
            out=script_rig_group_record(info);
            break;
         }
      }
   }
   g_ptr_array_unref(groups);
   return out;
}

/* The numeric probe is a core routing object; the meter face remains
 * entirely script-owned (ui.add(...,"voltmeter",...) + ui.set()). */
static rrs_value_t *native_voltage_meter(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   unsigned op = GPOINTER_TO_UINT(user);
   if (op == 5) {
      if (argc) {
         rrs_vm_raise(vm, "routing.voltmeter.list()");
         return NULL;
      }
      rrs_value_t *list = rrs_array();
      if (!list) {
         return NULL;
      }
      for (unsigned i = 1; i <= RR_AUDIO_VOLT_METER_MAX; i++) {
         if (!audio_voltage_meter_info(i, NULL, NULL, NULL, NULL)) {
            continue;
         }
         rrs_value_t *v = rrs_integer(i);
         bool ok = v && rrs_array_append(list, v);
         rrs_value_free(v);
         if (!ok) {
            rrs_value_free(list);
            return NULL;
         }
      }
      return list;
   }
   if ((op == 2 && argc != 2) || (op != 2 && argc != 1) || rrs_value_type(argv[0]) != RRS_INT || rrs_value_int(argv[0]) < 1 ||
       rrs_value_int(argv[0]) > RR_AUDIO_VOLT_METER_MAX || (op == 2 && rrs_value_type(argv[1]) != RRS_STRING)) {
      rrs_vm_raise(vm, "routing.voltmeter: slot must be 1..16; bind(slot,source_id)");
      return NULL;
   }
   unsigned slot = (unsigned)rrs_value_int(argv[0]);
   if (op == 1) {
      return rrs_boolean(audio_voltage_meter_create(slot));
   }
   if (op == 2) {
      return rrs_boolean(audio_voltage_meter_bind(slot, rrs_value_string(argv[1])));
   }
   if (op == 3) {
      return rrs_boolean(audio_voltage_meter_remove(slot));
   }
   if (op == 4) {
      char source[64] = {0};
      bool connected = false, valid = false;
      double volts = 0.;
      if (!audio_voltage_meter_info(slot, source, &connected, &valid, &volts)) {
         return rrs_null();
      }
      rrs_value_t *result = rrs_dictionary();
      if (!result) {
         return NULL;
      }
#define METER_FIELD(name, expr)                                                                                                                                \
   do {                                                                                                                                                        \
      rrs_value_t *v = (expr);                                                                                                                                 \
      bool ok = v && rrs_dict_put(result, (name), v);                                                                                                          \
      rrs_value_free(v);                                                                                                                                       \
      if (!ok) {                                                                                                                                               \
         rrs_value_free(result);                                                                                                                               \
         return NULL;                                                                                                                                          \
      }                                                                                                                                                        \
   } while (0)
      METER_FIELD("id", rrs_string(source));
      METER_FIELD("slot", rrs_integer(slot));
      METER_FIELD("connected", rrs_boolean(connected));
      METER_FIELD("valid", rrs_boolean(valid));
      METER_FIELD("unit", rrs_string("V"));
      METER_FIELD("minimum", rrs_floating(0.));
      METER_FIELD("maximum", rrs_floating(10.));
      if (valid) {
         METER_FIELD("value", rrs_floating(volts));
      } else {
         METER_FIELD("value", rrs_null());
      }
#undef METER_FIELD
      return result;
   }
   rrs_vm_raise(vm, "Unknown voltage meter operation");
   return NULL;
}

static rrs_value_t *native_routing_utility(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *userdata) {
   unsigned op = GPOINTER_TO_UINT(userdata);
   if (op == 8) {
      if (argc != 0) {
         rrs_vm_raise(vm, "routing.utility.export()");
         return NULL;
      }
      return native_utility_export();
   }
   if (op == 11) {
      /* The client autoload uses this host-native operation instead of
       * relying on string parsing functions that RustyScript lacks. It
       * never steals another utility type or creates multiple listeners. */
      if (argc) {
         rrs_vm_raise(vm, "routing.utility.listener()");
         return NULL;
      }
      unsigned slot = 0;
      char *saved = rrclient_database_setting_get("listener-routing.slot");
      if (saved && *saved) {
         char tail = 0;
         unsigned candidate = 0;
         if (sscanf(saved, "%u%c", &candidate, &tail) == 1 && candidate >= 1 && candidate <= RR_AUDIO_UTILITY_MAX) {
            rr_audio_utility_info_t info = {0};
            if (rr_audio_utility_get(candidate, &info) && info.kind == 'E') {
               slot = candidate;
            }
         }
      }
      g_free(saved);
      if (!slot) {
         for (unsigned n = RR_AUDIO_UTILITY_MAX; n >= 1; n--) {
            rr_audio_utility_info_t info = {0};
            if (!rr_audio_utility_get(n, &info)) {
               slot = n;
               break;
            }
            if (n == 1) {
               break;
            }
         }
         if (!slot) {
            rrs_vm_raise(vm, "No free utility slot for stereo listener");
            return NULL;
         }
         rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .slot = slot, .kind = 'E', .value = 16000.f});
         char value[16];
         g_snprintf(value, sizeof(value), "%u", slot);
         rrclient_database_setting_set("listener-routing.slot", value);
      }
      char id[64];
      g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
      return rrs_string(id);
   }

   if (op == 7) {
      if (argc != 0) {
         rrs_vm_raise(vm, "routing.utility.list()");
         return NULL;
      }
      rrs_value_t *list = rrs_array();
      if (!list) {
         return NULL;
      }
      for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
         rr_audio_utility_info_t info;
         if (!rr_audio_utility_get(slot, &info)) {
            continue;
         }
         char id[64];
         g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
         rrs_value_t *value = rrs_string(id);
         bool ok = value && rrs_array_append(list, value);
         rrs_value_free(value);
         if (!ok) {
            rrs_value_free(list);
            return NULL;
         }
      }
      return list;
   }
   if (op == 1) {
      /* Fixed slots make macro replay idempotent after a clean start. */
      if (argc != 3 || rrs_value_type(args[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.utility.create(kind, slot, rate_hz)");
         return NULL;
      }
      const char *name = rrs_value_string(args[0]);
      const struct {
         const char *name;
         char kind;
      } types[] = {{"gate", 'G'},  {"squelch", 'S'},    {"limiter", 'L'},      {"speech", 'V'},    {"noise", 'N'},    {"comfort", 'C'},       {"switch", 'W'},
                   {"split", 'D'}, {"mono-mixer", 'M'}, {"stereo-mixer", 'T'}, {"resampler", 'R'}, {"listener", 'E'}, {"multi-selector", 'P'}, {"autonotch", 'F'}};
      char kind = 0;
      for (unsigned i = 0; i < G_N_ELEMENTS(types); i++) {
         if (!strcmp(name, types[i].name)) {
            kind = types[i].kind;
            break;
         }
      }
      double slot_number = 0, rate = 0;
      if (!kind || !native_routing_number(args[1], &slot_number) || !native_routing_number(args[2], &rate) || slot_number < 1 ||
          slot_number > RR_AUDIO_UTILITY_MAX || slot_number != floor(slot_number) || !(rate == 0 || rate == 16000 || rate == 44100 || rate == 48000)) {
         rrs_vm_raise(vm, "Invalid utility kind, slot or PCM rate");
         return NULL;
      }
      unsigned slot = (unsigned)slot_number;
      rr_audio_utility_info_t existing;
      if (rr_audio_utility_get(slot, &existing)) {
         /* Replay is safe if this exact block already exists. */
         if (existing.kind != kind || (rate && existing.rate_hz != (unsigned)rate) || (!rate && kind == 'R' && !existing.rate_auto)) {
            rrs_vm_raise(vm, "Slot already holds a different utility block");
            return NULL;
         }
      } else {
         rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .slot = slot, .kind = kind, .value = (float)rate});
      }
      char id[64];
      g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
      return rrs_string(id);
   }
   if (argc < 1 || rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "Expected a proc.utility.N block ID");
      return NULL;
   }
   unsigned slot = 0;
   if (!native_utility_slot(rrs_value_string(args[0]), &slot)) {
      rrs_vm_raise(vm, "Expected proc.utility.N with slot 1..16");
      return NULL;
   }
   if (op == 6) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.state(id)");
         return NULL;
      }
      return native_utility_state(slot);
   }
   if (op == 10) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.open(id)");
         return NULL;
      }
      rr_event_message_t message = {.name = "client.audio.utility.open", .payload = &slot, .length = sizeof(slot)};
      event_emit_message(&message);
      return rrs_boolean(true);
   }
   if (op == 5) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.ports(id)");
         return NULL;
      }
      rr_audio_utility_port_t ports[RR_AUDIO_UTILITY_PORT_MAX];
      size_t count = rr_audio_utility_describe(slot, ports, G_N_ELEMENTS(ports));
      rrs_value_t *list = rrs_array();
      if (!list) {
         return NULL;
      }
      for (size_t i = 0; i < count; i++) {
         const rr_audio_utility_port_t *p = &ports[i];
         rrs_value_t *item = rrs_dictionary();
         if (!item) {
            rrs_value_free(list);
            return NULL;
         }
         native_utility_dict_put(item, "id", rrs_integer(p->port_id));
         native_utility_dict_put(item, "label", rrs_string(p->name));
         native_utility_dict_put(item, "name", rrs_string(p->name));
         native_utility_dict_put(item, "type", rrs_string(p->signal == RR_UTILITY_PCM ? "pcm" : p->signal == RR_UTILITY_BOOLEAN ? "boolean" : "number"));
         native_utility_dict_put(item, "direction", rrs_string(p->output ? "out" : "in"));
         native_utility_dict_put(item, "multiplicity", rrs_integer(p->multiplicity));
         native_utility_dict_put(item, "unit", rrs_string(p->unit));
         native_utility_dict_put(item, "has_range", rrs_boolean(p->has_range));
         native_utility_dict_put(item, "min", rrs_floating(p->minimum));
         native_utility_dict_put(item, "max", rrs_floating(p->maximum));
         native_utility_dict_put(item, "valid", rrs_boolean(p->valid));
         native_utility_dict_put(item, "current", rrs_floating(p->current));
         native_utility_dict_put(item, "rate_hz", rrs_integer(p->rate_hz));
         bool ok = rrs_array_append(list, item);
         rrs_value_free(item);
         if (!ok) {
            rrs_value_free(list);
            return NULL;
         }
      }
      return list;
   }
   if (op == 9) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.inputs(id)");
         return NULL;
      }
      rr_audio_utility_info_t info = {0};
      if (!rr_audio_utility_get(slot, &info) || (info.kind != 'E' && info.kind != 'P' && info.kind != 'M' && info.kind != 'T' && info.kind != 'R')) {
         return rrs_array();
      }
      rrs_value_t *list = rrs_array();
      for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
         char source[64] = "";
         unsigned mask = 0;
         if (!rr_audio_utility_mix_input(slot, i, source, sizeof(source), &mask) || !mask) {
            continue;
         }
         rrs_value_t *row = rrs_dictionary();
         native_utility_dict_put(row, "id", rrs_string(source));
         native_utility_dict_put(row, "channels", rrs_integer(mask));
         native_utility_dict_put(row, "checked", rrs_boolean(rr_audio_utility_listener_checked(slot, i)));
         rrs_array_append(list, row);
         rrs_value_free(row);
      }
      return list;
   }
   if (op == 4) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.remove(id)");
         return NULL;
      }
      rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'D', .slot = slot});
      return rrs_boolean(true);
   }
   if (op == 2) {
      if (argc != 3 || rrs_value_type(args[1]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.utility.set(id, property, value)");
         return NULL;
      }
      const char *property = rrs_value_string(args[1]);
      rr_audio_utility_request_t request = {.slot = slot};
      if (!strcmp(property, "auto")) {
         if (rrs_value_type(args[2]) != RRS_BOOL) {
            rrs_vm_raise(vm, "auto requires Boolean");
            return NULL;
         }
         request.action = 'F';
         request.value = rrs_value_bool(args[2]) ? 1.f : 0.f;
      } else if (!strcmp(property, "solo") || !strcmp(property, "checked")) {
         if (rrs_value_type(args[2]) != RRS_STRING || strlen(rrs_value_string(args[2])) >= 80) {
            rrs_vm_raise(vm, "solo/checked require a source ID");
            return NULL;
         }
         const char *src = rrs_value_string(args[2]);
         request.action = !strcmp(property, "solo") ? 'Z' : 'K';
         request.value = 1.f;
         if (request.action == 'K') {
            const char *colon = strrchr(src, ':');
            if (!colon || colon == src || (strcmp(colon, ":0") && strcmp(colon, ":1")) || (size_t)(colon - src) >= sizeof(request.source)) {
               rrs_vm_raise(vm, "checked expects source-id:0 or source-id:1");
               return NULL;
            }
            request.value = colon[1] == '1' ? 1.f : 0.f;
            g_strlcpy(request.source, src, (gsize)(colon - src) + 1);
         } else {
            g_strlcpy(request.source, src, sizeof(request.source));
         }
      } else if (!strcmp(property, "route") || !strcmp(property, "route_b")) {
         if (rrs_value_type(args[2]) != RRS_STRING || strlen(rrs_value_string(args[2])) != 1 || !strchr("LRSM", rrs_value_string(args[2])[0])) {
            rrs_vm_raise(vm, "Route must be L, R, S or M");
            return NULL;
         }
         request.action = !strcmp(property, "route_b") ? 'Q' : 'O';
         request.route = rrs_value_string(args[2])[0];
      } else if (!strcmp(property, "muted_pcm")) {
         if (rrs_value_type(args[2]) != RRS_BOOL) {
            rrs_vm_raise(vm, "muted_pcm requires boolean");
            return NULL;
         }
         request.action = 'U';
         request.value = rrs_value_bool(args[2]) ? 1.f : 0.f;
      } else {
         double number = 0;
         const bool notch_toggle = !strcmp(property, "notch_cw_enabled") ||
                                   !strcmp(property, "notch_carrier_enabled");
         if (notch_toggle && rrs_value_type(args[2]) == RRS_BOOL)
            number = rrs_value_bool(args[2]) ? 1. : 0.;
         else if (!native_routing_number(args[2], &number)) {
            rrs_vm_raise(vm, "Utility property requires a number (or Boolean for AutoNotch toggles)");
            return NULL;
         }
         if (strcmp(property, "threshold") && strcmp(property, "offset") && strcmp(property, "level") && strcmp(property, "ceiling") &&
              strcmp(property, "mode") && strcmp(property, "adaptive") && strcmp(property, "comfort") && strcmp(property, "select") &&
              strcmp(property, "reduction_db") && strcmp(property, "notch_hold_ms") &&
              strcmp(property, "notch_cw_enabled") && strcmp(property, "notch_carrier_enabled") &&
              strcmp(property, "notch_cw_detect_ms") && strcmp(property, "notch_carrier_detect_ms") &&
              strcmp(property, "notch_cw_tail_ms") && strcmp(property, "notch_carrier_tail_ms") &&
              strcmp(property, "notch_max_cw") && strcmp(property, "notch_max_carriers")) {
            rrs_vm_raise(vm, "Unsupported utility property");
            return NULL;
         }
         request.action = 'P';
         request.value = (float)number;
         g_strlcpy(request.property, property, sizeof(request.property));
      }
      rr_audio_utility_request(&request);
      return rrs_boolean(true);
   }
   if (op == 3) {
      double port = 0;
      if (argc != 4 || !native_routing_number(args[1], &port) ||
          port < 1 || port > RR_UTILITY_VALUE || port != floor(port) ||
          rrs_value_type(args[2]) != RRS_STRING || rrs_value_type(args[3]) != RRS_BOOL) {
         rrs_vm_raise(vm, "routing.utility.wire(id, port_id, source, connected)");
         return NULL;
      }
      unsigned socket = (unsigned)port;
      if (socket != RR_UTILITY_IN_A && socket != RR_UTILITY_IN_B &&
          socket != RR_UTILITY_CONTROL && socket != RR_UTILITY_THRESHOLD) {
         rrs_vm_raise(vm, "Not a utility input socket");
         return NULL;
      }
      const char *source = rrs_value_string(args[2]);
      bool connect = rrs_value_bool(args[3]);
      if (strlen(source) >= 64 || (connect && !source[0])) {
         rrs_vm_raise(vm, "Invalid utility source");
         return NULL;
      }
      rr_audio_utility_info_t info = {0};
      if (rr_audio_utility_get(slot, &info) && !(rr_audio_utility_port_mask(info.kind) & socket)) {
         rrs_vm_raise(vm, "This block does not expose that socket");
         return NULL;
      }
      rr_audio_utility_request_t request = {.action = 'W', .slot = slot, .port_id = socket, .value = connect ? 1.f : 0.f};
      g_strlcpy(request.source, source, sizeof(request.source));
      rr_audio_utility_request(&request);
      return rrs_boolean(true);
   }
   if (op == 12) {
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.utility.properties(id)");
         return NULL;
      }
      rr_audio_utility_property_t props[64];
      size_t count = rr_audio_utility_properties(slot, props, G_N_ELEMENTS(props));
      rrs_value_t *list = rrs_array();
      if (!list) {
         return NULL;
      }
      for (size_t i = 0; i < count; i++) {
         const rr_audio_utility_property_t *p = &props[i];
         rrs_value_t *item = rrs_dictionary();
         if (!item) {
            rrs_value_free(list);
            return NULL;
         }
         native_utility_dict_put(item, "id", rrs_string(p->name));
         native_utility_dict_put(item, "label", rrs_string(p->label));
         native_utility_dict_put(item, "unit", rrs_string(p->unit));
         native_utility_dict_put(item, "value", p->boolean ? rrs_boolean(p->value != 0.) : rrs_floating(p->value));
         native_utility_dict_put(item, "min", rrs_floating(p->minimum));
         native_utility_dict_put(item, "max", rrs_floating(p->maximum));
         native_utility_dict_put(item, "step", rrs_floating(p->step));
         native_utility_dict_put(item, "writable", rrs_boolean(p->writable));
         native_utility_dict_put(item, "type", rrs_string(p->boolean ? "boolean" : "number"));
         bool ok = rrs_array_append(list, item);
         rrs_value_free(item);
         if (!ok) {
            rrs_value_free(list);
            return NULL;
         }
      }
      return list;
   }
   rrs_vm_raise(vm, "Unsupported routing.utility operation");
   return NULL;
}

/* Run lookup commands on the next core-loop iteration. This prevents a
 * synchronous local helper from re-entering the same RustyScript VM while
 * a button's ui.click handler is still executing. */
typedef struct {
   char query[129];
   bool grid;
} script_lookup_request_t;
static gboolean script_lookup_idle(gpointer data) {
   script_lookup_request_t *request = data;
   char *args[] = {(char *)(request->grid ? "/grid" : "/call"), request->query, NULL};
   if (request->grid) {
      cmd_grid(2, args);
   } else {
      cmd_qrz(2, args);
   }
   return G_SOURCE_REMOVE;
}
static rrs_value_t *native_callsign_lookup(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   bool grid = GPOINTER_TO_INT(user) != 0;
   if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, grid ? "callsign.grid(locator_or_coordinates)" : "callsign.lookup(callsign)");
      return NULL;
   }
   const char *value = rrs_value_string(argv[0]);
   if (!value || !*value || strlen(value) > 128 || !g_utf8_validate(value, -1, NULL) || strpbrk(value, "\r\n") ||
       (!grid && !g_regex_match_simple("^[A-Za-z0-9./-]{1,32}$", value, 0, 0))) {
      return rrs_boolean(false);
   }
   script_lookup_request_t *request = g_new0(script_lookup_request_t, 1);
   if (!request) {
      return rrs_boolean(false);
   }
   request->grid = grid;
   g_strlcpy(request->query, value, sizeof(request->query));
   GSource *source = g_idle_source_new();
   if (!source) {
      g_free(request);
      return rrs_boolean(false);
   }
   g_source_set_priority(source, G_PRIORITY_DEFAULT_IDLE);
   g_source_set_callback(source, script_lookup_idle, request, g_free);
   guint attached = g_source_attach(source, rrclient_core_context());
   g_source_unref(source);
   return rrs_boolean(attached != 0);
}
/* Portable Maidenhead/WGS-84 great-circle path API for client scripts.
 * Empty A uses the configured station position; both inputs may be grids
 * or "latitude,longitude". The shared resolver validates both. */
static rrs_value_t *native_geo_path(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc != 2 || rrs_value_type(argv[0]) != RRS_STRING || rrs_value_type(argv[1]) != RRS_STRING) {
      rrs_vm_raise(vm, "geo.path(from_grid_or_coordinates, to_grid_or_coordinates)");
      return NULL;
   }
   const char *a = rrs_value_string(argv[0]);
   const char *z = rrs_value_string(argv[1]);
   if (!a || !z || strlen(a) > 128 || strlen(z) > 128) {
      return rrs_null();
   }
   rr_location_t from = {0}, to = {0};
   bool a_ok = *a ? rr_location_resolve(a, a, &from) : rr_location_resolve(cfg_get("site:coordinates"), cfg_get("site:gridsquare"), &from);
   if (!a_ok || !rr_location_resolve(z, z, &to)) {
      return rrs_null();
   }
   double distance = calculateDistance(from.latitude, from.longitude, to.latitude, to.longitude);
   double azimuth = calculateBearing(from.latitude, from.longitude, to.latitude, to.longitude);
   double reverse = calculateBearing(to.latitude, to.longitude, from.latitude, from.longitude);
   if (!isfinite(distance) || !isfinite(azimuth) || !isfinite(reverse)) {
      return rrs_null();
   }
   rrs_value_t *out = rrs_dictionary();
   if (!out) {
      return NULL;
   }
   char temp[100];
   snprintf(temp, sizeof(temp), "%.1f km / %.1f mi", distance, distance * 0.6213711922);
   rrs_value_t *v = rrs_string(temp);
   rrs_dict_put(out, "distance", v);
   rrs_value_free(v);
   snprintf(temp, sizeof(temp), "%.1f", azimuth);
   v = rrs_string(temp);
   rrs_dict_put(out, "azimuth", v);
   rrs_value_free(v);
   snprintf(temp, sizeof(temp), "%.1f", reverse);
   v = rrs_string(temp);
   rrs_dict_put(out, "reverse", v);
   rrs_value_free(v);
   v = rrs_string(from.locator);
   rrs_dict_put(out, "from_grid", v);
   rrs_value_free(v);
   v = rrs_string(to.locator);
   rrs_dict_put(out, "to_grid", v);
   rrs_value_free(v);
   v = rrs_boolean(from.approximate || to.approximate);
   rrs_dict_put(out, "approximate", v);
   rrs_value_free(v);
   return out;
}

static rrs_value_t *native_client_command(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "command.run(/command arguments)");
      return NULL;
   }
   const char *line = rrs_value_string(args[0]);
   if (line[0] != '/' || !line[1] || strlen(line) > 4096 || strpbrk(line, "\r\n")) {
      rrs_vm_raise(vm, "Expected one slash command");
      return NULL;
   }
   /* Use the normal command parser and its privilege/offline checks. */
   return rrs_boolean(!parse_chat_input_real(line));
}
static rrs_value_t *native_vrig_audio(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 2 || rrs_value_type(args[0]) != RRS_INT || rrs_value_type(args[1]) != RRS_BOOL || rrs_value_int(args[0]) < 0 ||
       rrs_value_int(args[0]) >= RR_SERCOM_VRIG_MAX) {
      rrs_vm_raise(vm, "routing.vrig.audio(slot, enabled)");
      return NULL;
   }
   rr_vrig_audio_request_t req = {.slot = (unsigned)rrs_value_int(args[0]), .enabled = rrs_value_bool(args[1])};
   rr_vrig_audio_request(&req);
   return rrs_boolean(true);
}
/* Saved canvas marks belong to the frontend and share GTK's native
 * annotation persistence, UUIDs, undo stack, and hit targets. */
static rrs_value_t *native_routing_annotation(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *userdata) {
   unsigned op = GPOINTER_TO_UINT(userdata);
   if (op == 7) {
      if (argc != 1 || rrs_value_type(argv[0]) != RRS_BOOL) {
         rrs_vm_raise(vm, "routing.annotation.editor_active(boolean)");
         return NULL;
      }
      const rr_frontend_ops_t *frontend = frontend_ops();
      return rrs_boolean(frontend && frontend->annotation_editor_active && frontend->annotation_editor_active(rrs_value_bool(argv[0])));
   }
   if (!script_frontend_context(vm)) {
      return NULL;
   }
   const rr_frontend_ops_t *ops = frontend_ops();
   if (!ops || !ops->annotation_list || !ops->annotation_get || !ops->annotation_create || !ops->annotation_update || !ops->annotation_move ||
       !ops->annotation_remove) {
      rrs_vm_raise(vm, "Saved canvas annotations require GTK frontend");
      return NULL;
   }
   if (op == 1) {
      if (argc) {
         rrs_vm_raise(vm, "routing.annotation.list()");
         return NULL;
      }
      char *joined = ops->annotation_list();
      rrs_value_t *list = rrs_array();
      if (!list) {
         g_free(joined);
         return NULL;
      }
      gchar **parts = g_strsplit(joined ? joined : "", "\n", -1);
      for (unsigned i = 0; parts[i]; i++) {
         if (!*parts[i]) {
            continue;
         }
         rrs_value_t *v = rrs_string(parts[i]);
         bool ok = v && rrs_array_append(list, v);
         rrs_value_free(v);
         if (!ok) {
            g_strfreev(parts);
            g_free(joined);
            rrs_value_free(list);
            return NULL;
         }
      }
      g_strfreev(parts);
      g_free(joined);
      return list;
   }
   if (op == 2 || op == 6) {
      if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
         rrs_vm_raise(vm, op == 2 ? "routing.annotation.get(uuid)" : "routing.annotation.remove(uuid)");
         return NULL;
      }
      const char *uuid = rrs_value_string(argv[0]);
      if (op == 6) {
         return rrs_boolean(ops->annotation_remove(uuid));
      }
      char *text = NULL, *font = NULL;
      double x = 0., y = 0., wrap = 0.;
      bool underline = false;
      bool found = ops->annotation_get(uuid, &text, &font, &x, &y, &wrap, &underline);
      if (!found) {
         g_free(text);
         g_free(font);
         return rrs_null();
      }
      rrs_value_t *result = rrs_dictionary();
      if (!result) {
         g_free(text);
         g_free(font);
         return NULL;
      }
#define ANN_FIELD(name, expr)                                                                                                                                  \
   do {                                                                                                                                                        \
      rrs_value_t *v = (expr);                                                                                                                                 \
      bool ok = v && rrs_dict_put(result, (name), v);                                                                                                          \
      rrs_value_free(v);                                                                                                                                       \
      if (!ok) {                                                                                                                                               \
         g_free(text);                                                                                                                                         \
         g_free(font);                                                                                                                                         \
         rrs_value_free(result);                                                                                                                               \
         return NULL;                                                                                                                                          \
      }                                                                                                                                                        \
   } while (0)
      ANN_FIELD("uuid", rrs_string(uuid));
      ANN_FIELD("text", rrs_string(text ? text : ""));
      ANN_FIELD("font", rrs_string(font ? font : ""));
      ANN_FIELD("x", rrs_floating(x));
      ANN_FIELD("y", rrs_floating(y));
      ANN_FIELD("wrap", rrs_floating(wrap));
      ANN_FIELD("underline", rrs_boolean(underline));
#undef ANN_FIELD
      g_free(text);
      g_free(font);
      return result;
   }
   if (op == 3) {
      double x = 0., y = 0.;
      if (argc != 3 || rrs_value_type(argv[0]) != RRS_STRING || !native_routing_number(argv[1], &x) || !native_routing_number(argv[2], &y)) {
         rrs_vm_raise(vm, "routing.annotation.create(text,x,y)");
         return NULL;
      }
      char *uuid = ops->annotation_create(rrs_value_string(argv[0]), x, y);
      rrs_value_t *result = uuid ? rrs_string(uuid) : rrs_null();
      g_free(uuid);
      return result;
   }
   if (op == 4) {
      double wrap = 0.;
      if (argc != 5 || rrs_value_type(argv[0]) != RRS_STRING || rrs_value_type(argv[1]) != RRS_STRING || rrs_value_type(argv[2]) != RRS_STRING ||
          !native_routing_number(argv[3], &wrap) || rrs_value_type(argv[4]) != RRS_BOOL) {
         rrs_vm_raise(vm, "routing.annotation.update(uuid,text,font,wrap,underline)");
         return NULL;
      }
      return rrs_boolean(
         ops->annotation_update(rrs_value_string(argv[0]), rrs_value_string(argv[1]), rrs_value_string(argv[2]), wrap, rrs_value_bool(argv[4])));
   }
   if (op == 5) {
      double x = 0., y = 0.;
      if (argc != 3 || rrs_value_type(argv[0]) != RRS_STRING || !native_routing_number(argv[1], &x) || !native_routing_number(argv[2], &y)) {
         rrs_vm_raise(vm, "routing.annotation.move(uuid,x,y)");
         return NULL;
      }
      return rrs_boolean(ops->annotation_move(rrs_value_string(argv[0]), x, y));
   }
   rrs_vm_raise(vm, "Unsupported annotation API operation");
   return NULL;
}

/* Script operations share the exact Boolean graph edited by GTK and TUI.
 * These functions do not create a second script-owned graph. */
static rrs_value_t *native_routing_logic(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *userdata) {
   unsigned op = GPOINTER_TO_UINT(userdata);
   rr_logic_model_init();
   if (!rr_logic_model) {
      rrs_vm_raise(vm, "Routing graph is unavailable");
      return NULL;
   }
   if (op == 1) {
      /* routing.logic.create("AND"|"OR"|...|"TRUE"|"FALSE") -> block id */
      if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.logic.create(kind)");
         return NULL;
      }
      const char *kind = rrs_value_string(args[0]);
      gate_view_t *b = NULL;
      if (!strcmp(kind, "TRUE") || !strcmp(kind, "FALSE")) {
         b = rr_logic_add(RR_GATE_AND, 0, true, !strcmp(kind, "TRUE"));
      } else {
         rr_gate_kind_t gate;
         if (!rr_gate_kind_parse(kind, &gate)) {
            rrs_vm_raise(vm, "Unknown logic gate kind");
            return NULL;
         }
         b = rr_logic_add(gate, gate == RR_GATE_NOT ? 1 : 2, false, false);
      }
      if (!b) {
         rrs_vm_raise(vm, "Unable to add logic block");
         return NULL;
      }
      return rrs_string(b->id);
   }
   if (op == 2 || op == 3) {
      /* routing.logic.connect(from, to, input_pin_number) */
      if (argc != 3 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING || rrs_value_type(args[2]) != RRS_INT ||
          rrs_value_int(args[2]) < 0 || rrs_value_int(args[2]) >= 32) {
         rrs_vm_raise(vm, "routing.logic.connect/disconnect(from, to, input 0..31)");
         return NULL;
      }
      const char *from = rrs_value_string(args[0]);
      const char *to = rrs_value_string(args[1]);
      unsigned pin = (unsigned)rrs_value_int(args[2]);
      if (op == 2) {
         return rrs_boolean(rr_logic_connect(from, to, pin, TRUE));
      }
      for (unsigned i = 0; i < rr_logic_wire_count; i++) {
         if (!strcmp(rr_logic_wires[i].from, from) && !strcmp(rr_logic_wires[i].to, to) && rr_logic_wires[i].pin == pin) {
            return rrs_boolean(rr_logic_disconnect_index(i));
         }
      }
      return rrs_boolean(false);
   }
   if (op == 8 || op == 9) {
      if (argc != 0) {
         rrs_vm_raise(vm, "routing.logic.blocks/wires takes no arguments");
         return NULL;
      }
      rrs_value_t *list = rrs_array();
      if (!list) {
         return NULL;
      }
      unsigned count = op == 8 ? rr_logic_block_count : rr_logic_wire_count;
      for (unsigned i = 0; i < count; i++) {
         rrs_value_t *item = rrs_dictionary();
         if (!item) {
            rrs_value_free(list);
            return NULL;
         }
         if (op == 8) {
            const gate_view_t *b = &rr_logic_blocks[i];
            rrs_value_t *v = rrs_string(b->id);
            rrs_dict_put(item, "id", v);
            rrs_value_free(v);
            const char *kind = b->note       ? "NOTE"
                               : b->sign     ? "SIGN"
                               : b->timer    ? "TIMER"
                               : b->constant ? (b->level ? "TRUE" : "FALSE")
                                             : rr_gate_kind_name(b->kind);
            v = rrs_string(kind);
            rrs_dict_put(item, "kind", v);
            rrs_value_free(v);
            v = rrs_floating(b->x);
            rrs_dict_put(item, "x", v);
            rrs_value_free(v);
            v = rrs_floating(b->y);
            rrs_dict_put(item, "y", v);
            rrs_value_free(v);
         } else {
            const wire_view_t *w = &rr_logic_wires[i];
            rrs_value_t *v = rrs_string(w->from);
            rrs_dict_put(item, "from", v);
            rrs_value_free(v);
            v = rrs_string(w->to);
            rrs_dict_put(item, "to", v);
            rrs_value_free(v);
            char name[16];
            if (rr_control_graph_port_name(false, w->pin, name, sizeof(name))) {
               v = rrs_string(name);
               rrs_dict_put(item, "input", v);
               rrs_value_free(v);
            }
         }
         bool ok = rrs_array_append(list, item);
         rrs_value_free(item);
         if (!ok) {
            rrs_value_free(list);
            return NULL;
         }
      }
      return list;
   }
   if (op == 10 || op == 11) {
      /* Named connections use the same core port validation as the editor. */
      if (argc != 4 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING || rrs_value_type(args[2]) != RRS_STRING ||
          rrs_value_type(args[3]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.logic.connect_ports(from, out_a, to, in_a)");
         return NULL;
      }
      bool output = false, input = false;
      unsigned src_index = 0, dst_index = 0;
      const char *out_name = rrs_value_string(args[1]);
      const char *from = rrs_value_string(args[0]), *to = rrs_value_string(args[2]);
      char source_pin[RR_CONTROL_NAME_LEN];
      const gate_view_t *source = rr_logic_find(from);
      gboolean solar = source && source->timer && source->timer_mode >= 4;
      gboolean normal = rr_control_graph_port_index(out_name, &output, &src_index) && output && src_index == 0;
      if (solar && (!strcmp(out_name, "out") || !strcmp(out_name, "OUT"))) {
         normal = TRUE;
      }
      if (solar && (!strcmp(out_name, "dusk") || !strcmp(out_name, "DUSK") || !strcmp(out_name, "dawn") || !strcmp(out_name, "DAWN"))) {
         const char *suffix = g_ascii_tolower(out_name[0]) == 'd' && g_ascii_tolower(out_name[1]) == 'u' ? "dusk" : "dawn";
         g_snprintf(source_pin, sizeof(source_pin), "%s.%s", from, suffix);
         if (strlen(source_pin) >= sizeof(source_pin) - 1) {
            return rrs_boolean(false);
         }
         from = source_pin;
         normal = TRUE;
      }
      if (!normal || !rr_control_graph_port_index(rrs_value_string(args[3]), &input, &dst_index) || input) {
         rrs_vm_raise(vm, "Invalid routing pin names or directions");
         return NULL;
      }
      if (op == 10) {
         return rrs_boolean(rr_logic_connect(from, to, dst_index, TRUE));
      }
      for (unsigned i = 0; i < rr_logic_wire_count; i++) {
         if (!strcmp(rr_logic_wires[i].from, from) && !strcmp(rr_logic_wires[i].to, to) && rr_logic_wires[i].pin == dst_index) {
            return rrs_boolean(rr_logic_disconnect_index(i));
         }
      }
      return rrs_boolean(false);
   }
   if (op == 13) {
      /* A note is a persistent graph annotation, not a UI-only widget. */
      if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.logic.note(text)");
         return NULL;
      }
      gate_view_t *note = rr_logic_add_note(rrs_value_string(args[0]));
      if (!note) {
         rrs_vm_raise(vm, "Unable to create graph annotation");
         return NULL;
      }
      return rrs_string(note->id);
   }
   if (op == 14) {
      if (argc != 2 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING) {
         rrs_vm_raise(vm, "routing.logic.note_set(id, text)");
         return NULL;
      }
      return rrs_boolean(rr_logic_note_set_text(rrs_value_string(args[0]), rrs_value_string(args[1])));
   }
   if (op == 15) {
      double width = 0, height = 0;
      if (argc != 3 || rrs_value_type(args[0]) != RRS_STRING || !native_routing_number(args[1], &width) || !native_routing_number(args[2], &height)) {
         rrs_vm_raise(vm, "routing.logic.note_size(id, width, height)");
         return NULL;
      }
      return rrs_boolean(rr_logic_note_resize(rrs_value_string(args[0]), width, height));
   }
   if (op == 16 || op == 17 || op == 18) {
      /* Note-only CRUD: never expose an unrelated gate through this API. */
      if (op == 16) {
         if (argc != 0) {
            rrs_vm_raise(vm, "routing.logic.note_list()");
            return NULL;
         }
         rrs_value_t *list = rrs_array();
         if (!list) {
            return NULL;
         }
         for (unsigned i = 0; i < rr_logic_block_count; i++) {
            const gate_view_t *b = &rr_logic_blocks[i];
            if (!b->note) {
               continue;
            }
            rrs_value_t *id = rrs_string(b->id);
            bool ok = id && rrs_array_append(list, id);
            rrs_value_free(id);
            if (!ok) {
               rrs_value_free(list);
               return NULL;
            }
         }
         return list;
      }
      if (argc != 1 || rrs_value_type(args[0]) != RRS_STRING) {
         rrs_vm_raise(vm, op == 17 ? "routing.logic.note_get(id)" : "routing.logic.note_remove(id)");
         return NULL;
      }
      const char *id = rrs_value_string(args[0]);
      gate_view_t *b = rr_logic_find(id);
      if (!b || !b->note) {
         return op == 17 ? rrs_null() : rrs_boolean(false);
      }
      if (op == 18) {
         return rrs_boolean(rr_logic_remove(id));
      }
      rrs_value_t *out = rrs_dictionary();
      if (!out) {
         return NULL;
      }
#define NOTE_FIELD(name, expr)                                                                                                                                 \
   do {                                                                                                                                                        \
      rrs_value_t *v = (expr);                                                                                                                                 \
      bool ok = v && rrs_dict_put(out, (name), v);                                                                                                             \
      rrs_value_free(v);                                                                                                                                       \
      if (!ok) {                                                                                                                                               \
         rrs_value_free(out);                                                                                                                                  \
         return NULL;                                                                                                                                          \
      }                                                                                                                                                        \
   } while (0)
      NOTE_FIELD("id", rrs_string(b->id));
      NOTE_FIELD("text", rrs_string(b->label));
      NOTE_FIELD("x", rrs_floating(b->x));
      NOTE_FIELD("y", rrs_floating(b->y));
      NOTE_FIELD("width", rrs_floating(b->width));
      NOTE_FIELD("height", rrs_floating(b->height));
      NOTE_FIELD("font", rrs_string(b->font));
      NOTE_FIELD("foreground", rrs_integer(b->off_fg));
      NOTE_FIELD("background", rrs_integer(b->off_bg));
      NOTE_FIELD("page", rrs_integer(rr_logic_page_of(b->id)));
#undef NOTE_FIELD
      return out;
   }
   if (op == 12) {
      if (argc != 3 || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_STRING || rrs_value_type(args[2]) != RRS_INT ||
          rrs_value_int(args[2]) < 1 || rrs_value_int(args[2]) > 32) {
         rrs_vm_raise(vm, "routing.logic.configure(id, kind, inputs)");
         return NULL;
      }
      rr_gate_kind_t kind;
      if (!rr_gate_kind_parse(rrs_value_string(args[1]), &kind)) {
         rrs_vm_raise(vm, "Unknown logic gate kind");
         return NULL;
      }
      return rrs_boolean(rr_logic_configure(rrs_value_string(args[0]), kind, (unsigned)rrs_value_int(args[2])));
   }
   if (op == 4 || op == 5 || op == 6 || op == 7) {
      if (argc < 1 || rrs_value_type(args[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "Expected logic block id");
         return NULL;
      }
      const char *id = rrs_value_string(args[0]);
      gate_view_t *b = rr_logic_find(id);
      if (!b) {
         return rrs_boolean(false);
      }
      if (op == 4) {
         if (argc != 3) {
            rrs_vm_raise(vm, "routing.logic.move(id, x, y)");
            return NULL;
         }
         double x = 0, y = 0;
         if (!native_routing_number(args[1], &x) || !native_routing_number(args[2], &y) || x < 0 || x > 100000 || y < 0 || y > 100000) {
            rrs_vm_raise(vm, "Expected finite graph coordinates 0..100000");
            return NULL;
         }
         b->x = x;
         b->y = y;
         rr_logic_save();
         return rrs_boolean(true);
      }
      if (op == 5) {
         if (argc != 1) {
            rrs_vm_raise(vm, "routing.logic.remove(id)");
            return NULL;
         }
         return rrs_boolean(rr_logic_remove(id));
      }
      if (op == 6) {
         if (argc != 2 || !b->constant || rrs_value_type(args[1]) != RRS_BOOL) {
            rrs_vm_raise(vm, "routing.logic.set(id, boolean) requires a constant block");
            return NULL;
         }
         bool level = rrs_value_bool(args[1]);
         return rrs_boolean(rr_logic_constant_set(id, level));
      }
      if (argc != 1) {
         rrs_vm_raise(vm, "routing.logic.state(id)");
         return NULL;
      }
      bool valid = false, high = false;
      if (!rr_logic_output(id, &valid, &high)) {
         return rrs_null();
      }
      return valid ? rrs_boolean(high) : rrs_null();
   }
   rrs_vm_raise(vm, "Unknown logic routing operation");
   return NULL;
}

/* Snapshot lookup for scripted pad panels; null means no live graph block. */
static rrs_value_t *native_soundboard_info(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *unused) {
   (void)unused;
   if (argc != 1 || rrs_value_type(args[0]) != RRS_INT || rrs_value_int(args[0]) < 1 || rrs_value_int(args[0]) > RR_SOUNDBOARD_MAX) {
      rrs_vm_raise(vm, "soundboard.info(slot): expected 1..8");
      return NULL;
   }
   rr_soundboard_info_t info = {0};
   if (!rr_soundboard_get((unsigned)rrs_value_int(args[0]), &info)) {
      return rrs_null();
   }
   rrs_value_t *result = rrs_dictionary();
   rrs_value_t *value = rrs_integer(info.board);
   rrs_dict_put(result, "slot", value);
   rrs_value_free(value);
   value = rrs_integer(info.columns);
   rrs_dict_put(result, "columns", value);
   rrs_value_free(value);
   value = rrs_integer(info.rows);
   rrs_dict_put(result, "rows", value);
   rrs_value_free(value);
   value = rrs_integer(info.selected);
   rrs_dict_put(result, "selected", value);
   rrs_value_free(value);
   return result;
}

/* Script soundboard commands only enqueue core-owned requests. */
static rrs_value_t *native_soundboard(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc < 2 || rrs_value_type(argv[0]) != RRS_STRING || rrs_value_type(argv[1]) != RRS_INT) {
      rrs_vm_raise(vm, "soundboard.request(action,board[,value[,value]])");
      return NULL;
   }
   const char *action = rrs_value_string(argv[0]);
   gint64 slot = rrs_value_int(argv[1]);
   if (slot < 1 || slot > RR_SOUNDBOARD_MAX) {
      rrs_vm_raise(vm, "Soundboard slot must be 1..8");
      return NULL;
   }
   rr_soundboard_request_t req = {.board = (uint8_t)slot};
   if (!strcmp(action, "add") && argc == 4 && rrs_value_type(argv[2]) == RRS_INT && rrs_value_type(argv[3]) == RRS_INT) {
      gint64 cols = rrs_value_int(argv[2]), rows = rrs_value_int(argv[3]);
      if (cols < 1 || cols > 8 || rows < 1 || rows > 8) {
         rrs_vm_raise(vm, "Soundboard rows/columns must be 1..8");
         return NULL;
      }
      req.action = 'A';
      req.columns = (uint8_t)cols;
      req.rows = (uint8_t)rows;
   } else if (!strcmp(action, "size") && argc == 4 && rrs_value_type(argv[2]) == RRS_INT && rrs_value_type(argv[3]) == RRS_INT) {
      gint64 cols = rrs_value_int(argv[2]), rows = rrs_value_int(argv[3]);
      if (cols < 1 || cols > 8 || rows < 1 || rows > 8) {
         rrs_vm_raise(vm, "Soundboard rows/columns must be 1..8");
         return NULL;
      }
      req.action = 'S';
      req.columns = (uint8_t)cols;
      req.rows = (uint8_t)rows;
   } else if (!strcmp(action, "play") && argc == 3 && rrs_value_type(argv[2]) == RRS_INT) {
      gint64 pad = rrs_value_int(argv[2]);
      if (pad < 1 || pad > RR_SOUNDBOARD_PADS) {
         rrs_vm_raise(vm, "Soundboard pad must be 1..64");
         return NULL;
      }
      req.action = 'P';
      req.pad = (uint8_t)pad;
   } else if (!strcmp(action, "select") && argc == 3 && rrs_value_type(argv[2]) == RRS_INT) {
      gint64 pad = rrs_value_int(argv[2]);
      if (pad < 1 || pad > RR_SOUNDBOARD_PADS) {
         rrs_vm_raise(vm, "Soundboard selector must be 1..64");
         return NULL;
      }
      req.action = 'N';
      req.selector = (double)pad;
   } else if (!strcmp(action, "trigger") && argc == 3 && rrs_value_type(argv[2]) == RRS_BOOL) {
      req.action = 'T';
      req.trigger = rrs_value_bool(argv[2]);
   } else if (!strcmp(action, "file") && argc == 4 && rrs_value_type(argv[2]) == RRS_INT && rrs_value_type(argv[3]) == RRS_STRING) {
      gint64 pad = rrs_value_int(argv[2]);
      const char *path = rrs_value_string(argv[3]);
      if (pad < 1 || pad > RR_SOUNDBOARD_PADS || strlen(path) >= sizeof(req.path) ||
          (path[0] && (!g_path_is_absolute(path) ||
                       !(strrchr(path, '.') && (!g_ascii_strcasecmp(strrchr(path, '.'), ".ogg") || !g_ascii_strcasecmp(strrchr(path, '.'), ".wav") ||
                                                !g_ascii_strcasecmp(strrchr(path, '.'), ".mp3")))))) {
         rrs_vm_raise(vm, "Expected pad 1..64 and absolute .ogg/.wav/.mp3 path");
         return NULL;
      }
      req.action = 'F';
      req.pad = (uint8_t)pad;
      g_strlcpy(req.path, path, sizeof(req.path));
   } else if (!strcmp(action, "remove") && argc == 2) {
      req.action = 'D';
   } else {
      rrs_vm_raise(vm, "Use add/size(board,cols,rows), select(board,pad), trigger(board,bool), play(board,pad), file(board,pad,path), remove(board)");
      return NULL;
   }
   rr_soundboard_request(&req);
   return rrs_boolean(true); /* Enqueued; not an execution acknowledgement. */
}

/* Notes are user-owned, persistent objects shared across scripts and UI. */
static rrs_value_t *native_note(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int action = GPOINTER_TO_INT(user);
   if (argc < 1 || argc > 2 || rrs_value_type(argv[0]) != RRS_STRING || (argc == 2 && rrs_value_type(argv[1]) != RRS_STRING) || (action == 2 && argc != 2) ||
       (action >= 3 && argc != 1)) {
      rrs_vm_raise(vm, "note.new(name[,text]), note.set(name,text), note.get(name), note.remove(name)");
      return NULL;
   }
   const char *name = rrs_value_string(argv[0]);
   if (!name || !*name || strlen(name) > 252 || !g_utf8_validate(name, -1, NULL) || g_utf8_strlen(name, -1) > 63 || strpbrk(name, "\r\n\t")) {
      rrs_vm_raise(vm, "Note name must be a nonempty single line of at most 63 characters");
      return NULL;
   }
   char *key = g_strdup_printf("ui.note.text.%s", name);
   char *old = rrclient_database_setting_get(key);
   rrs_value_t *result = NULL;
   if (action == 3) {
      result = old ? rrs_string(old) : rrs_null();
   } else if (action == 4) {
      result = rrs_boolean(old && rrclient_database_setting_delete(key));
   } else if (action == 1 && old) {
      result = rrs_boolean(false);
   } else if (action == 2 && !old) {
      result = rrs_boolean(false);
   } else {
      const char *body = argc == 2 ? rrs_value_string(argv[1]) : "";
      if (!body || strlen(body) > 65536 || !g_utf8_validate(body, -1, NULL)) {
         rrs_vm_raise(vm, "Note text must be valid UTF-8, at most 64 KiB");
      } else {
         result = rrs_boolean(rrclient_database_setting_set(key, body));
      }
   }
   g_free(old);
   g_free(key);
   return result;
}
/* Channel memories are shared with the GTK manager, not script-specific
 * setting keys. All operations run on the client core thread. */
static rrs_value_t *channel_value(const rr_channel_preset_t *p) {
   rrs_value_t *out = rrs_dictionary(), *v;
   if (!out) {
      return NULL;
   }
#define CHANNEL_FIELD(key, val)                                                                                                                                \
   do {                                                                                                                                                        \
      v = (val);                                                                                                                                               \
      rrs_dict_put(out, key, v);                                                                                                                               \
      rrs_value_free(v);                                                                                                                                       \
   } while (0)
   CHANNEL_FIELD("group", rrs_string(p->group));
   CHANNEL_FIELD("slot", rrs_integer(p->slot));
   CHANNEL_FIELD("name", rrs_string(p->name));
   CHANNEL_FIELD("freq", rrs_integer((int64_t)p->frequency_hz));
   CHANNEL_FIELD("mode", rrs_string(p->mode));
   CHANNEL_FIELD("bandwidth", rrs_integer(p->bandwidth_hz));
   CHANNEL_FIELD("tx_power", rrs_integer(p->tx_power));
   CHANNEL_FIELD("notes", rrs_string(p->notes));
#undef CHANNEL_FIELD
   return out;
}
static void channel_list_one(const rr_channel_preset_t *p, void *user) {
   rrs_value_t *list = user, *entry = channel_value(p);
   if (entry) {
      rrs_array_append(list, entry);
      rrs_value_free(entry);
   }
}
static rrs_value_t *native_channels(rrs_vm_t *vm, int argc, const rrs_value_t *const args[], void *data) {
   unsigned op = GPOINTER_TO_UINT(data);
   if (op == 1) {
      if (argc) {
         goto invalid;
      }
      rrs_value_t *list = rrs_array();
      rr_channel_preset_foreach(channel_list_one, list);
      return list;
   }
   if (op == 2 || op == 4 || op == 7) {
      if ((op == 7 ? (argc != 4 && argc != 5) : (argc != 2)) || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_INT ||
          rrs_value_int(args[1]) < 0 || rrs_value_int(args[1]) > 99999) {
         goto invalid;
      }
      rr_channel_preset_t p;
      const char *group = rrs_value_string(args[0]);
      unsigned slot = (unsigned)rrs_value_int(args[1]);
      if (op == 4) {
         return rrs_boolean(rr_channel_preset_delete(group, slot));
      }
      if (!rr_channel_preset_load(group, slot, &p)) {
         return op == 2 ? rrs_null() : rrs_boolean(false);
      }
      if (op == 2) {
         return channel_value(&p);
      }
      if (rrs_value_type(args[2]) != RRS_STRING || rrs_value_type(args[3]) != RRS_STRING) {
         goto invalid;
      }
      if (argc == 5 && rrs_value_type(args[4]) != RRS_STRING) {
         goto invalid;
      }
      return rrs_boolean(
         rr_channel_preset_apply_profile(&p, argc == 5 ? rrs_value_string(args[4]) : NULL, rrs_value_string(args[2]), rrs_value_string(args[3])));
   }
   if (op == 3) {
      if ((argc != 7 && argc != 8) || rrs_value_type(args[0]) != RRS_STRING || rrs_value_type(args[1]) != RRS_INT || rrs_value_type(args[2]) != RRS_STRING ||
          rrs_value_type(args[3]) != RRS_INT || rrs_value_type(args[4]) != RRS_STRING || rrs_value_type(args[5]) != RRS_INT ||
          rrs_value_type(args[6]) != RRS_INT || (argc == 8 && rrs_value_type(args[7]) != RRS_STRING)) {
         goto invalid;
      }
      gint64 slot = rrs_value_int(args[1]), freq = rrs_value_int(args[3]), width = rrs_value_int(args[5]), power = rrs_value_int(args[6]);
      if (slot < 0 || slot > 99999 || freq <= 0 || width < 0 || width > 10000000 || power < 0 || power > 10000) {
         goto invalid;
      }
      rr_channel_preset_t p = {0};
      g_strlcpy(p.group, rrs_value_string(args[0]), sizeof(p.group));
      p.slot = (unsigned)slot;
      g_strlcpy(p.name, rrs_value_string(args[2]), sizeof(p.name));
      p.frequency_hz = (uint64_t)freq;
      g_strlcpy(p.mode, rrs_value_string(args[4]), sizeof(p.mode));
      p.bandwidth_hz = (unsigned)width;
      p.tx_power = (unsigned)power;
      if (argc == 8) {
         g_strlcpy(p.notes, rrs_value_string(args[7]), sizeof(p.notes));
      }
      return rrs_boolean(rr_channel_preset_save(&p));
   }
   if (op == 5 || op == 6) {
      if (argc != (op == 5 ? 2 : 1) || rrs_value_type(args[0]) != RRS_STRING || (op == 5 && rrs_value_type(args[1]) != RRS_BOOL)) {
         goto invalid;
      }
      const char *path = rrs_value_string(args[0]);
      if (!path || !*path || strlen(path) > 4096) {
         goto invalid;
      }
      char *error = NULL;
      bool ok = op == 5 ? rr_channel_preset_import(path, rrs_value_bool(args[1]), &error) : rr_channel_preset_export(path, &error);
      if (!ok) {
         rrs_vm_raise(vm, error ? error : "Channel file operation failed");
         g_free(error);
         return NULL;
      }
      g_free(error);
      return rrs_boolean(true);
   }
invalid:
   rrs_vm_raise(vm, "channel.list(), get(group,slot), save(group,slot,name,freq_hz,mode,width_hz,tx_power[,notes]), delete(group,slot), import(path,replace), "
                    "export(path), apply(group,slot,room,vfo)");
   return NULL;
}
/* Pages belong to the same core graph used by the UI. No independent
 * script-side connections are permitted. */
static rrs_value_t *native_routing_page(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   rr_logic_model_init();
   if (op == 1) {
      if (argc) {
         rrs_vm_raise(vm, "routing.page.list()");
         return NULL;
      }
      rrs_value_t *list = rrs_array();
      for (size_t i = 0; list && i < rr_logic_page_count(); i++) {
         rr_page_info_t pg;
         if (!rr_logic_page_at(i, &pg)) {
            continue;
         }
         rrs_value_t *row = rrs_dictionary();
         char fallback[32];
         g_snprintf(fallback, sizeof(fallback), "Page %u", pg.id);
         rrs_value_t *id = rrs_integer(pg.id);
         rrs_value_t *name = rrs_string(pg.name[0] ? pg.name : fallback);
         rrs_value_t *desc = rrs_string(pg.description);
         rrs_dict_put(row, "id", id);
         rrs_dict_put(row, "name", name);
         rrs_dict_put(row, "description", desc);
         rrs_value_free(id);
         rrs_value_free(name);
         rrs_value_free(desc);
         rrs_array_append(list, row);
         rrs_value_free(row);
      }
      return list;
   }
   if (op == 2 && argc == 2 && rrs_value_type(argv[0]) == RRS_STRING && rrs_value_type(argv[1]) == RRS_STRING) {
      uint32_t id = 0;
      return rr_logic_page_add(rrs_value_string(argv[0]), rrs_value_string(argv[1]), &id) ? rrs_integer(id) : rrs_null();
   }
   if (op == 3 && argc == 3 && rrs_value_type(argv[0]) == RRS_INT && rrs_value_type(argv[1]) == RRS_STRING && rrs_value_type(argv[2]) == RRS_STRING &&
       rrs_value_int(argv[0]) >= 1 && rrs_value_int(argv[0]) <= UINT32_MAX) {
      return rrs_boolean(rr_logic_page_update((uint32_t)rrs_value_int(argv[0]), rrs_value_string(argv[1]), rrs_value_string(argv[2])));
   }
   if (op == 4 && argc == 2 && rrs_value_type(argv[0]) == RRS_STRING && rrs_value_type(argv[1]) == RRS_INT && rrs_value_int(argv[1]) >= 1 &&
       rrs_value_int(argv[1]) <= UINT32_MAX) {
      return rrs_boolean(rr_logic_page_move(rrs_value_string(argv[0]), (uint32_t)rrs_value_int(argv[1])));
   }
   if (op == 5 && argc == 1 && rrs_value_type(argv[0]) == RRS_INT && rrs_value_int(argv[0]) >= 2 && rrs_value_int(argv[0]) <= UINT32_MAX) {
      return rrs_boolean(rr_logic_page_remove((uint32_t)rrs_value_int(argv[0])));
   }
   if (op == 6 && argc == 1 && rrs_value_type(argv[0]) == RRS_STRING) {
      return rrs_integer(rr_logic_page_of(rrs_value_string(argv[0])));
   }
   rrs_vm_raise(vm, "routing.page.list(), add(name,description), update(id,name,description), move(node,id), remove(id), of(node)");
   return NULL;
}
#include "script.graph.inc"
#include "script.trace.inc"
#include "script.rackbay.inc"
#include "script.api.inc"

/* Hotkeys are core records, never GTK objects. Script actions are
 * delivered to the originating VM through its owner-scoped event. */
static void hotkey_field(rrs_value_t *row,const char *key,rrs_value_t *value) {
   rrs_dict_put(row,key,value);rrs_value_free(value);
}
static rrs_value_t *hotkey_value(const rr_hotkey_info_t *v) {
   rrs_value_t *row=rrs_dictionary();
   hotkey_field(row,"id",rrs_string(v->id));
   hotkey_field(row,"name",rrs_string(v->label));
   hotkey_field(row,"keys",rrs_string(v->keys));
   hotkey_field(row,"windows",rrs_string(v->windows));
   hotkey_field(row,"default_keys",rrs_string(v->default_keys));
   hotkey_field(row,"default_windows",rrs_string(v->default_windows));
   hotkey_field(row,"conflict",rrs_boolean(v->conflict));
   return row;
}
static rrs_value_t *native_hotkeys(rrs_vm_t *vm,int argc,const rrs_value_t *const args[],void *data) {
   unsigned op=GPOINTER_TO_UINT(data);
   if(op==12 && argc==2 && rrs_value_type(args[0])==RRS_STRING && rrs_value_type(args[1])==RRS_INT) {
      const char *filter=rrs_value_string(args[0]);
      int64_t index=rrs_value_int(args[1]);
      GPtrArray *list=rr_hotkey_list(NULL,NULL);
      rrs_value_t *out=NULL;
      for(unsigned i=0;index>=0&&i<list->len;i++) {
         rr_hotkey_info_t *v=g_ptr_array_index(list,i);
         if(*filter&&!g_strrstr(v->id,filter)&&!g_strrstr(v->label,filter)) continue;
         if(index--==0) {out=hotkey_value(v);break;}
      }
      g_ptr_array_unref(list);return out?out:rrs_null();
   }
   for(int i=0;i<argc;i++) if(rrs_value_type(args[i])!=RRS_STRING) goto invalid;
   const char *a=argc?rrs_value_string(args[0]):NULL;
   const char *b=argc>1?rrs_value_string(args[1]):NULL;
   const char *c=argc>2?rrs_value_string(args[2]):NULL;
   if(op==1 && argc<=1) {
      GPtrArray *list=rr_hotkey_list(a,NULL);
      rrs_value_t *out=rrs_array();
      for(unsigned i=0;i<list->len;i++) {
         rrs_value_t *row=hotkey_value(g_ptr_array_index(list,i));
         rrs_array_append(out,row);rrs_value_free(row);
      }
      g_ptr_array_unref(list);return out;
   }
   if(op==2 && argc==4) {
      char owner[32];
      if(!rrscript_host_vm_owner(vm,owner)) return rrs_boolean(false);
      return rrs_boolean(rr_hotkey_register(a,b,c,rrs_value_string(args[3]),owner,NULL,NULL));
   }
   if(op==3 && argc==3) return rrs_boolean(rr_hotkey_set(a,b,c));
   if(op==4 && argc==1) return rrs_boolean(rr_hotkey_reset(a));
   if(op==5 && argc==1) {
      char owner[32];
      return rrs_boolean(rrscript_host_vm_owner(vm,owner)&&rr_hotkey_unregister(a,owner));
   }
   if(op==6 && !argc) {
      char *scope=rr_hotkey_active_context();
      rrs_value_t *out=rrs_string(scope);g_free(scope);return out;
   }
   if(op==7 && !argc) {
      const rr_frontend_ops_t *frontend=frontend_ops();
      return rrs_boolean(frontend&&frontend->script_gui_available&&frontend->script_gui_available());
   }
   if((op==8 || op==9) && argc<=1) {
      char *scope=op==9?rr_hotkey_active_context():NULL;
      GPtrArray *list=rr_hotkey_list(scope&&g_str_has_prefix(scope,"main/")?"main":scope,scope);
      GString *out=g_string_new("");
      for(unsigned i=0;i<list->len;i++) {
         rr_hotkey_info_t *v=g_ptr_array_index(list,i);
         if(a&&*a&&!g_strrstr(v->id,a)&&!g_strrstr(v->label,a)) continue;
         g_string_append_printf(out,"%s | %s | %s | %s%s\n",v->id,*v->keys?v->keys:"(unbound)",*v->windows?v->windows:"(all)",v->label,v->conflict?" [possible conflict]":"");
      }
      rrs_value_t *result=rrs_string(out->str);
      g_string_free(out,TRUE);g_ptr_array_unref(list);g_free(scope);return result;
   }
   if(op==10 && argc==1) {
      GPtrArray *list=rr_hotkey_list(NULL,NULL);
      rrs_value_t *out=NULL;
      for(unsigned i=0;i<list->len;i++) {
         rr_hotkey_info_t *v=g_ptr_array_index(list,i);
         if(!strcmp(v->id,a)) {out=hotkey_value(v);break;}
      }
      g_ptr_array_unref(list);return out?out:rrs_null();
   }
   if(op==11 && argc==1) {
      gint count=0;gchar **words=NULL;
      bool ok=g_shell_parse_argv(a,&count,&words,NULL);
      if(ok&&count==4&&!strcmp(words[0],"set"))
         ok=rr_hotkey_set(words[1],words[2],words[3]);
      else if(ok&&count==2&&!strcmp(words[0],"reset"))
         ok=rr_hotkey_reset(words[1]);
      else ok=false;
      g_strfreev(words);return rrs_boolean(ok);
   }
invalid:
   rrs_vm_raise(vm,"Invalid hotkeys API arguments");
   return NULL;
}
static bool register_window_api(rrs_vm_t *vm) {
   rrui_actions_t *actions = rr_logic_actions();
   if (actions && !rrui_actions_bind(actions, vm)) {
      return false;
   }
   return rrs_vm_register_native(vm,"hotkeys.list",native_hotkeys,GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm,"hotkeys.register",native_hotkeys,GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm,"hotkeys.set",native_hotkeys,GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm,"hotkeys.reset",native_hotkeys,GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm,"hotkeys.unregister",native_hotkeys,GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm,"hotkeys.context",native_hotkeys,GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm,"hotkeys.gui",native_hotkeys,GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm,"hotkeys.text",native_hotkeys,GINT_TO_POINTER(8)) &&
          rrs_vm_register_native(vm,"hotkeys.active",native_hotkeys,GINT_TO_POINTER(9)) &&
          rrs_vm_register_native(vm,"hotkeys.get",native_hotkeys,GINT_TO_POINTER(10)) &&
          rrs_vm_register_native(vm,"hotkeys.command",native_hotkeys,GINT_TO_POINTER(11)) &&
          rrs_vm_register_native(vm,"hotkeys.at",native_hotkeys,GINT_TO_POINTER(12)) &&
          rrs_vm_register_native(vm, "api.version", native_script_api, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "api.capabilities", native_script_api, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "api.supports", native_script_api, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "rackbay.module", native_rackbay, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "rackbay.control", native_rackbay, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "rackbay.modules", native_rackbay, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "rackbay.get", native_rackbay, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "rackbay.midi.note", native_rackbay_midi, NULL) &&
          rrs_vm_register_native(vm, "routing.graph.ready", native_routing_graph, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.graph.nodes", native_routing_graph, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.graph.links", native_routing_graph, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.graph.upstream", native_routing_graph, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.graph.downstream", native_routing_graph, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.graph.incoming", native_routing_graph, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "routing.graph.outgoing", native_routing_graph, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "routing.graph.origins", native_routing_graph_origins, NULL) &&
          rrs_vm_register_native(vm, "routing.trace", native_routing_trace, NULL) &&
          rrs_vm_register_native(vm, "channel.list", native_channels, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "channel.get", native_channels, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "channel.save", native_channels, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "channel.delete", native_channels, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "channel.import", native_channels, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "channel.export", native_channels, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "channel.apply", native_channels, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "note.new", native_note, GINT_TO_POINTER(1)) && rrs_vm_register_native(vm, "note.set", native_note, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "note.get", native_note, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "note.remove", native_note, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "soundboard.info", native_soundboard_info, NULL) &&
          rrs_vm_register_native(vm, "soundboard.request", native_soundboard, NULL) &&
          rrs_vm_register_native(vm, "routing.logic.create", native_routing_logic, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.logic.connect", native_routing_logic, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.logic.disconnect", native_routing_logic, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.logic.move", native_routing_logic, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.logic.remove", native_routing_logic, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.logic.set", native_routing_logic, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "routing.logic.state", native_routing_logic, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "routing.logic.blocks", native_routing_logic, GINT_TO_POINTER(8)) &&
          rrs_vm_register_native(vm, "routing.logic.wires", native_routing_logic, GINT_TO_POINTER(9)) &&
          rrs_vm_register_native(vm, "routing.logic.connect_ports", native_routing_logic, GINT_TO_POINTER(10)) &&
          rrs_vm_register_native(vm, "routing.logic.disconnect_ports", native_routing_logic, GINT_TO_POINTER(11)) &&
          rrs_vm_register_native(vm, "routing.logic.configure", native_routing_logic, GINT_TO_POINTER(12)) &&
          rrs_vm_register_native(vm, "routing.annotation.list", native_routing_annotation, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.annotation.get", native_routing_annotation, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.annotation.create", native_routing_annotation, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.annotation.update", native_routing_annotation, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.annotation.move", native_routing_annotation, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.annotation.remove", native_routing_annotation, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "routing.annotation.editor_active", native_routing_annotation, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "routing.logic.note", native_routing_logic, GINT_TO_POINTER(13)) &&
          rrs_vm_register_native(vm, "routing.logic.note_set", native_routing_logic, GINT_TO_POINTER(14)) &&
          rrs_vm_register_native(vm, "routing.logic.note_size", native_routing_logic, GINT_TO_POINTER(15)) &&
          rrs_vm_register_native(vm, "routing.logic.note_list", native_routing_logic, GINT_TO_POINTER(16)) &&
          rrs_vm_register_native(vm, "routing.logic.note_get", native_routing_logic, GINT_TO_POINTER(17)) &&
          rrs_vm_register_native(vm, "routing.logic.note_remove", native_routing_logic, GINT_TO_POINTER(18)) &&
          rrs_vm_register_native(vm, "routing.page.list", native_routing_page, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.page.add", native_routing_page, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.page.update", native_routing_page, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.page.move", native_routing_page, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.page.remove", native_routing_page, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.page.of", native_routing_page, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "routing.vrig.audio", native_vrig_audio, NULL) &&
          rrs_vm_register_native(vm, "routing.voltmeter.create", native_voltage_meter, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.voltmeter.bind", native_voltage_meter, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.voltmeter.remove", native_voltage_meter, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.voltmeter.get", native_voltage_meter, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.voltmeter.list", native_voltage_meter, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.utility.create", native_routing_utility, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.utility.set", native_routing_utility, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.utility.wire", native_routing_utility, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.utility.remove", native_routing_utility, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.utility.ports", native_routing_utility, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.utility.properties", native_routing_utility, GINT_TO_POINTER(12)) &&
          rrs_vm_register_native(vm, "routing.utility.state", native_routing_utility, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "routing.utility.list", native_routing_utility, GINT_TO_POINTER(7)) &&
          rrs_vm_register_native(vm, "routing.utility.export", native_routing_utility, GINT_TO_POINTER(8)) &&
          rrs_vm_register_native(vm, "routing.utility.inputs", native_routing_utility, GINT_TO_POINTER(9)) &&
          rrs_vm_register_native(vm, "routing.utility.open", native_routing_utility, GINT_TO_POINTER(10)) &&
          rrs_vm_register_native(vm, "routing.utility.listener", native_routing_utility, GINT_TO_POINTER(11)) &&
          rrs_vm_register_native(vm, "ui.wizard.pages", native_wizard_pages, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.entries", native_wizard_entries, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.module", native_wizard_module, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.attach", native_wizard_attach, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.signal", native_wizard_signal, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.count", native_wizard_array, NULL) &&
          rrs_vm_register_native(vm, "ui.wizard.at", native_wizard_array, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "server.config.profile", native_server_config, GINT_TO_POINTER(0)) &&
          rrs_vm_register_native(vm, "server.config.refresh", native_server_config, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "server.config.rig.save", native_server_config, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "server.config.setting.save", native_setup_put, NULL) &&
          rrs_vm_register_native(vm, "server.config.user.save", native_setup_put, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "server.config.user.add", native_setup_put, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "server.config.audio.cards", native_config_audio, NULL) &&
          rrs_vm_register_native(vm, "server.config.audio.add", native_config_audio, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "server.config.audio.wire", native_config_audio, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.server.audio.refresh", native_server_audio, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.server.audio.save", native_server_audio, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.server.audio.default", native_server_audio, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.server.rig_group.list", native_server_rig_group, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.server.rig_group.get", native_server_rig_group, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "callsign.lookup", native_callsign_lookup, NULL) &&
          rrs_vm_register_native(vm, "callsign.grid", native_callsign_lookup, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "geo.path", native_geo_path, NULL) && rrs_vm_register_native(vm, "command.run", native_client_command, NULL) &&
          rrs_vm_register_native(vm, "sdr.connect_favorite", native_sdr_favorite, NULL) && rrs_vm_register_native(vm, "sdr.parse", native_sdr_args, NULL) &&
          rrs_vm_register_native(vm, "sdr.favorites", native_sdr_manage, GINT_TO_POINTER(0)) &&
          rrs_vm_register_native(vm, "sdr.list", native_sdr_manage, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "sdr.disconnect", native_sdr_manage, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "chat.print", native_sdr_print, NULL) &&
          rrs_vm_register_native(vm, "setting.get", native_script_settings, GINT_TO_POINTER(0)) &&
          rrs_vm_register_native(vm, "setting.set", native_script_settings, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "chat.send", native_script_chat, GINT_TO_POINTER(0)) &&
          rrs_vm_register_native(vm, "chat.cancel", native_script_chat, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.block.create", native_routing_block, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "routing.block.set", native_routing_block, GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm, "routing.block.remove", native_routing_block, GINT_TO_POINTER(3)) &&
          rrs_vm_register_native(vm, "routing.connect", native_routing_block, GINT_TO_POINTER(4)) &&
          rrs_vm_register_native(vm, "routing.disconnect", native_routing_block, GINT_TO_POINTER(5)) &&
          rrs_vm_register_native(vm, "routing.control.set", native_routing_block, GINT_TO_POINTER(6)) &&
          rrs_vm_register_native(vm, "window.find", native_window_find, NULL) && rrs_vm_register_native(vm, "window.move", native_window_move, NULL) &&
          rrs_vm_register_native(vm, "window.zoom", native_window_percent, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "window.opacity", native_window_percent, NULL) && rrs_vm_register_native(vm, "panel.find", native_window_find, NULL) &&
          rrs_vm_register_native(vm, "panel.move", native_window_move, NULL) &&
          rrs_vm_register_native(vm, "panel.zoom", native_window_percent, GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm, "panel.opacity", native_window_percent, NULL) && register_gui_api(vm);
}

rrscript_host_t *rrclient_script_host;
bool rrclient_soundboard_script_enabled(void) {
   return rrclient_script_host != NULL;
}

void rrclient_script_init(void) {
   script_pcm_graph_token = event_on_message_domain_token(RRCLIENT_AUDIO_GRAPH_RESULT, script_pcm_graph_received, NULL, "core");
   const char *path = cfg_get("security.scripting.path");
   char *default_path = NULL;
   if (!path || !*path) {
      default_path = g_build_filename(g_get_user_config_dir(), "rustyrig", "scripts", NULL);
      path = default_path;
   }
   script_gui_value_token = event_on_message_domain_token(RR_SCRIPT_GUI_CHANGE, script_gui_changed, NULL, "core");
   script_gui_command_token = event_on_message_domain_token(RR_SCRIPT_GUI_COMMAND, script_gui_core_command, NULL, "core");
   rrclient_script_host = rrscript_host_open(path, true, register_window_api);
   g_free(default_path);
}
void rrclient_script_shutdown(void) {
   rrscript_host_close(rrclient_script_host);
   if (script_pcm_graph_token) {
      event_off_token(script_pcm_graph_token);
      script_pcm_graph_token = 0;
   }
   g_mutex_lock(&script_pcm_graph_lock);
   script_pcm_graph_ready = FALSE;
   g_mutex_unlock(&script_pcm_graph_lock);
   rrclient_script_host = NULL;
   if (script_gui_value_token) {
      event_off_token(script_gui_value_token);
      script_gui_value_token = 0;
   }
   if (script_gui_command_token) {
      event_off_token(script_gui_command_token);
      script_gui_command_token = 0;
   }
   g_clear_pointer(&script_gui_values, g_hash_table_destroy);
}
bool rrclient_script_hotkey(const char *sequence) {
   return rrscript_host_hotkey(rrclient_script_host, sequence);
}
