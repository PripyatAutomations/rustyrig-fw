// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include "gtk.tree-style.h"
/* Reusable, bounded, structured GTK3 log view. TUI keeps its own tabs. */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <errno.h>
#include <sys/stat.h>
#include <librustyaxe/core.h>
extern dict *cfg;
#include <string.h>
#include <time.h>
#include <librustyaxe/logger.h>
#include <rrclient/database.h>
#include <rrclient/config.layers.h>
#include "log-subsystems.h"
#include <rrclient/gtk/gtk.logview.h>

enum { COL_TIME, COL_SOURCE, COL_LEVEL, COL_SUBSYS, COL_MESSAGE, COL_HOST, COL_COUNT };
struct GtkLogView {
   GtkWidget *page, *tree, *filter, *client, *host;
   GtkListStore *store;
   GtkTreeModel *filtered;
   GtkAdjustment *vadj;
   guint scroll_idle;
   rr_event_token_t level_token, file_token;
   gboolean follow_end;
   unsigned limit;
   FILE *session_log;
   gchar *session_path;
};
/* Keep the newest visible entry in view until the user scrolls away. */
static gboolean logview_at_end(GtkLogView *v) {
   if (!v->vadj) {
      return TRUE;
   }

   return gtk_adjustment_get_value(v->vadj) >= gtk_adjustment_get_upper(v->vadj) - gtk_adjustment_get_page_size(v->vadj) - 2.0;
}

static void logview_scrolled(GtkAdjustment *adj, gpointer data) {
   (void)adj;
   GtkLogView *v = data;
   /* GTK can update the adjustment while appended rows are still being
    * measured. That isn't a user scroll and must not disable follow. */
   /* Only a user gesture may turn following off. Adjustment changes also
    * happen during insertion, filtering and delayed row measurement. When
    * already paused, returning to the bottom resumes following. */
   if (!v->scroll_idle && !v->follow_end && logview_at_end(v)) {
      v->follow_end = TRUE;
   }
}
static gboolean logview_wheel(GtkWidget *widget, GdkEventScroll *event, gpointer data) {
   (void)widget;
   GtkLogView *v = data;
   /* An explicit upward gesture must cancel even a pending auto-scroll. */
   double dx = 0., dy = 0.;
   if (event->direction == GDK_SCROLL_UP || (event->direction == GDK_SCROLL_SMOOTH && gdk_event_get_scroll_deltas((GdkEvent *)event, &dx, &dy) && dy < 0.)) {
      v->follow_end = FALSE;
      if (v->scroll_idle) {
         g_source_remove(v->scroll_idle);
         v->scroll_idle = 0;
      }
   }
   return FALSE;
}

static gboolean logview_scroll_end(gpointer data);
/* Range change-value is emitted by real scrollbar interactions, unlike
 * adjustment notifications caused by GTK adding/measuring rows. */
static gboolean logview_range_change(GtkRange *range, GtkScrollType type, gdouble value, gpointer data) {
   (void)range;
   (void)type;
   GtkLogView *v = data;
   if (v->scroll_idle) {
      g_source_remove(v->scroll_idle);
      v->scroll_idle = 0;
   }
   v->follow_end = value >= gtk_adjustment_get_upper(v->vadj) - gtk_adjustment_get_page_size(v->vadj) - 2.;
   return FALSE;
}
static gboolean logview_scroll_end(gpointer data) {
   GtkLogView *v = data;
   v->scroll_idle = 0;

   if (v->follow_end && v->vadj) {
      /* GtkTreeView may retain a selected/cursor row when the model changes.
       * Explicitly expose the last *visible* row, without changing selection
       * or the keyboard cursor, then clamp the adjustment to the bottom. */
      GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(v->tree));
      gint count = gtk_tree_model_iter_n_children(model, NULL);
      if (count > 0) {
         GtkTreePath *last = gtk_tree_path_new_from_indices(count - 1, -1);
         gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(v->tree), last, NULL, TRUE, 1.0, 0.0);
         gtk_tree_path_free(last);
      }
      gtk_adjustment_set_value(v->vadj, MAX(gtk_adjustment_get_lower(v->vadj), gtk_adjustment_get_upper(v->vadj) - gtk_adjustment_get_page_size(v->vadj)));
   }

   return G_SOURCE_REMOVE;
}

static void logview_destroy(GtkWidget *widget, gpointer data) {
   (void)widget;
   GtkLogView *v = data;

   if (v->scroll_idle) {
      g_source_remove(v->scroll_idle);
   }
   if (v->level_token) {
      event_off_token(v->level_token);
   }
   if (v->file_token) {
      event_off_token(v->file_token);
   }
   if (v->session_log) {
      fclose(v->session_log);
   }
   g_free(v->session_path);
   g_free(v);
}

static gboolean visible(GtkTreeModel *model, GtkTreeIter *iter, gpointer data) {
   GtkLogView *v = data;
   gboolean host = FALSE;
   char *time = NULL, *source = NULL, *level = NULL, *subsys = NULL, *message = NULL;
   gtk_tree_model_get(model, iter, COL_HOST, &host, COL_TIME, &time, COL_SOURCE, &source, COL_LEVEL, &level, COL_SUBSYS, &subsys, COL_MESSAGE, &message, -1);
   const char *query = gtk_entry_get_text(GTK_ENTRY(v->filter));
   gboolean ok = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(host ? v->host : v->client));

   if (ok && !host && level) {
      ok = !debug_filter(subsys, log_priority_from_str(level));
   }

   if (ok && query && *query) {
      gchar *needle = g_utf8_casefold(query, -1);
      const char *parts[] = {time, source, level, subsys, message};
      ok = FALSE;

      for (unsigned i = 0; i < G_N_ELEMENTS(parts); i++) {
         gchar *haystack = g_utf8_casefold(parts[i] ? parts[i] : "", -1);

         if (g_strstr_len(haystack, -1, needle)) {
            ok = TRUE;
         }
         g_free(haystack);

         if (ok) {
            break;
         }
      }

      g_free(needle);
   }
   g_free(time);
   g_free(source);
   g_free(level);
   g_free(subsys);
   g_free(message);

   return ok;
}

static void log_source_toggled(GtkToggleButton *button, gpointer data) {
   GtkLogView *v = data;
   const char *key = button == GTK_TOGGLE_BUTTON(v->host) ? "ui.gtk.log.host" : "ui.gtk.log.client";

   const gboolean active = gtk_toggle_button_get_active(button);

   /* Also update the in-memory effective config. This UI choice is saved immediately and should not require the exit-time Save dialog. */
   if (cfg) {
      dict_add_bool(cfg, key, active);
   }

   if (!rrclient_database_setting_set(key, active ? "true" : "false")) {
      Log(LOG_WARN, "gtk.log", "Unable to persist %s", key);
   }
   gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(v->filtered));
}

static void refresh(GtkWidget *widget, gpointer data) {
   (void)widget;
   GtkLogView *v = data;
   gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(v->filtered));
}

static void log_levels_applied(const rr_event_message_t *message, void *data) {
   (void)message;
   refresh(NULL, data);
}

static void log_file_applied(const rr_event_message_t *message, void *user) {
   GtkLogView *v = user;
   if (!message || !message->payload || message->length != sizeof(rrclient_log_file_applied_t)) {
      return;
   }
   const rrclient_log_file_applied_t *result = message->payload;
   gchar *text =
      g_strdup_printf(result->success ? "Runtime log.file reopened: %s" : "Unable to open log.file: %s (previous destination retained)", result->path);
   gtk_logview_append(v, FALSE, "Client", result->success ? LOG_INFO : LOG_WARN, "client.log", text);
   g_free(text);
}
static gchar *logview_selected_text(GtkLogView *v, gboolean csv);
static void copy_item(GtkMenuItem *item, gpointer data) {
   GtkLogView *v = data;
   gboolean csv = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "copy-csv"));
   /* Read selection at activation, not when the menu opened: Select All can change it while this menu is being reused. */
   gchar *text = logview_selected_text(v, csv);

   if (*text) {
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text, -1);
   }
   g_free(text);
}

static void copy_option(GtkWidget *menu, const char *title, GtkLogView *v, gboolean csv) {
   GtkWidget *item = gtk_menu_item_new_with_label(title);
   g_object_set_data(G_OBJECT(item), "copy-csv", GINT_TO_POINTER(csv));
   g_signal_connect(item, "activate", G_CALLBACK(copy_item), v);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

/* GTK closes menus after activation. Reopen after the selection-done signal so Select All can be followed immediately by Copy CSV or TSV. */
static gboolean logview_reopen_menu(gpointer data) {
   GtkWidget *menu = data;
   g_object_set_data(G_OBJECT(menu), "reopen-after-select", NULL);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), NULL);

   return G_SOURCE_REMOVE;
}

static void logview_menu_done(GtkMenuShell *shell, gpointer unused) {
   (void)unused;

   if (!g_object_get_data(G_OBJECT(shell), "reopen-after-select")) {
      gtk_widget_destroy(GTK_WIDGET(shell));
   }
}

static void logview_select_all(GtkMenuItem *item, gpointer data) {
   GtkLogView *v = data;
   GtkWidget *menu = gtk_widget_get_parent(GTK_WIDGET(item));
   gtk_tree_selection_select_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)));
   g_object_set_data(G_OBJECT(menu), "reopen-after-select", GINT_TO_POINTER(1));
   g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, logview_reopen_menu, g_object_ref(menu), g_object_unref);
}

static void csv_value(GString *out, const char *s) {
   g_string_append_c(out, '"');

   for (const char *p = s ? s : ""; *p; p++) {
      if (*p == '"') {
         g_string_append_c(out, '"');
      }
      g_string_append_c(out, *p);
   }

   g_string_append_c(out, '"');
}

static void logview_append_selected(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer user) {
   (void)path;
   struct {
      GString *output;
      gboolean csv;
   } *state = user;

   if (state->output->len) {
      g_string_append_c(state->output, '\n');
   }

   for (int i = 0; i < 5; i++) {
      char *value = NULL;
      gtk_tree_model_get(model, iter, i, &value, -1);

      if (i) {
         g_string_append_c(state->output, state->csv ? ',' : '\t');
      }

      if (state->csv) {
         csv_value(state->output, value);
      } else {
         g_string_append(state->output, value ? value : "");
      }
      g_free(value);
   }
}

static gchar *logview_selected_text(GtkLogView *v, gboolean csv) {
   struct {
      GString *output;
      gboolean csv;
   } state = {g_string_new(NULL), csv};
   gtk_tree_selection_selected_foreach(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), logview_append_selected, &state);

   return g_string_free(state.output, FALSE);
}

/* CSV exports are snapshots of the retained model, independent of text,
 * source, or level filters. Selected exports use the visible selection. */
static void logview_csv_row(GString *out, GtkTreeModel *model, GtkTreeIter *iter) {
   for (int i = 0; i < 5; i++) {
      gchar *value = NULL;
      gtk_tree_model_get(model, iter, i, &value, -1);
      if (i) {
         g_string_append_c(out, ',');
      }
      csv_value(out, value);
      g_free(value);
   }
   g_string_append_c(out, '\n');
}
static gchar *logview_csv(GtkLogView *v, gboolean selected) {
   GString *out = g_string_new("Time,Source,Level,Subsystem,Message\n");
   if (selected) {
      gchar *rows = logview_selected_text(v, TRUE);
      if (rows && *rows) {
         g_string_append(out, rows);
         g_string_append_c(out, '\n');
      }
      g_free(rows);
   } else {
      GtkTreeModel *model = GTK_TREE_MODEL(v->store);
      GtkTreeIter iter;
      if (gtk_tree_model_get_iter_first(model, &iter)) {
         do {
            logview_csv_row(out, model, &iter);
         } while (gtk_tree_model_iter_next(model, &iter));
      }
   }
   return g_string_free(out, FALSE);
}
static void logview_io_error(GtkLogView *v, const char *title, const char *details) {
   GtkWidget *dialog =
      gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(v->page)), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", details ? details : "Unknown error");
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}
static gchar *logview_choose_csv(GtkLogView *v, const char *title, const char *filename) {
   GtkWidget *chooser = gtk_file_chooser_dialog_new(title, GTK_WINDOW(gtk_widget_get_toplevel(v->page)), GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel",
                                                    GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
   gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), filename);
   gchar *path = NULL;
   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
   }
   gtk_widget_destroy(chooser);
   return path;
}
static void logview_export_menu_item(GtkMenuItem *item, gpointer user) {
   GtkLogView *v = user;
   gboolean selected = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "selected-only"));
   gchar *path =
      logview_choose_csv(v, selected ? "Export Selected Logs (CSV)" : "Export All Logs (CSV)", selected ? "rustyrig-selected-logs.csv" : "rustyrig-logs.csv");
   if (!path) {
      return;
   }
   gchar *csv = logview_csv(v, selected);
   GError *error = NULL;
   if (!g_file_set_contents(path, csv, -1, &error)) {
      logview_io_error(v, "Cannot export logs", error ? error->message : NULL);
      g_clear_error(&error);
   }
   g_free(csv);
   g_free(path);
}
/* A tiny uncompressed ZIP writer keeps diagnostic bundles available on
 * minimal Devuan installs without shelling out to an optional zip utility. */
typedef struct {
   const char *name;
   guint32 crc, size, offset;
} LogZipItem;
static void logzip_u16(GByteArray *b, guint16 x) {
   guint8 p[2] = {(guint8)x, (guint8)(x >> 8)};
   g_byte_array_append(b, p, 2);
}
static void logzip_u32(GByteArray *b, guint32 x) {
   guint8 p[4] = {(guint8)x, (guint8)(x >> 8), (guint8)(x >> 16), (guint8)(x >> 24)};
   g_byte_array_append(b, p, 4);
}
static guint32 logzip_crc(const guint8 *p, gsize size) {
   guint32 crc = 0xffffffffu;
   for (gsize i = 0; i < size; i++) {
      crc ^= p[i];
      for (unsigned bit = 0; bit < 8; bit++) {
         crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
      }
   }
   return ~crc;
}
static gboolean logzip_add(GByteArray *zip, GArray *items, const char *name, const guint8 *data, gsize len) {
   if (len > 8 * 1024 * 1024 || zip->len > 24 * 1024 * 1024 || items->len >= 64 || strlen(name) > 250) {
      return FALSE;
   }
   LogZipItem item = {name, logzip_crc(data, len), (guint32)len, (guint32)zip->len};
   logzip_u32(zip, 0x04034b50u);
   logzip_u16(zip, 20);
   logzip_u16(zip, 0);
   logzip_u16(zip, 0);
   logzip_u16(zip, 0);
   logzip_u16(zip, 0);
   logzip_u32(zip, item.crc);
   logzip_u32(zip, item.size);
   logzip_u32(zip, item.size);
   logzip_u16(zip, (guint16)strlen(name));
   logzip_u16(zip, 0);
   g_byte_array_append(zip, (const guint8 *)name, strlen(name));
   if (len) {
      g_byte_array_append(zip, data, len);
   }
   g_array_append_val(items, item);
   return TRUE;
}
static gboolean logzip_finish(GByteArray *zip, GArray *items) {
   guint32 start = zip->len;
   for (guint i = 0; i < items->len; i++) {
      LogZipItem *it = &g_array_index(items, LogZipItem, i);
      logzip_u32(zip, 0x02014b50u);
      logzip_u16(zip, 20);
      logzip_u16(zip, 20);
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u32(zip, it->crc);
      logzip_u32(zip, it->size);
      logzip_u32(zip, it->size);
      logzip_u16(zip, (guint16)strlen(it->name));
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u16(zip, 0);
      logzip_u32(zip, 0);
      logzip_u32(zip, it->offset);
      g_byte_array_append(zip, (const guint8 *)it->name, strlen(it->name));
   }
   guint32 length = zip->len - start;
   logzip_u32(zip, 0x06054b50u);
   logzip_u16(zip, 0);
   logzip_u16(zip, 0);
   logzip_u16(zip, (guint16)items->len);
   logzip_u16(zip, (guint16)items->len);
   logzip_u32(zip, length);
   logzip_u32(zip, start);
   logzip_u16(zip, 0);
   return TRUE;
}
static void logview_export_bundle(GtkLogView *v) {
   GtkWidget *warning = gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(v->page)), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK_CANCEL,
                                               "Create diagnostic bundle?");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(warning), "Log messages and watchdog files may contain callsigns, server addresses,"
                                                                         " chat content, or other private details. Review the ZIP before sharing."
                                                                         " Credentials and full configuration files are not collected.");
   gint decision = gtk_dialog_run(GTK_DIALOG(warning));
   gtk_widget_destroy(warning);
   if (decision != GTK_RESPONSE_OK) {
      return;
   }
   gchar *path = logview_choose_csv(v, "Export Diagnostic Bundle (ZIP)", "rustyrig-diagnostics.zip");
   if (!path) {
      return;
   }
   GByteArray *zip = g_byte_array_new();
   GArray *items = g_array_new(FALSE, FALSE, sizeof(LogZipItem));
   gchar *logs = logview_csv(v, FALSE);
   gboolean ok = logzip_add(zip, items, "logs.csv", (guint8 *)logs, strlen(logs));
   g_free(logs);
   gchar *readme = g_strdup_printf("RustyRig diagnostic bundle (client PID %ld)\n"
                                   "Contains the retained Log tab rows, not the full runtime history.\n"
                                   "Active log.level: %s\n"
                                   "No private keys, passwords, or full configuration database are bundled.\n"
                                   "NOTE: individual log messages may contain private station data.\n"
                                   "Review before sharing.\n",
                                   (long)getpid(), cfg_get("log.level") ? cfg_get("log.level") : "(unset)");
   if (ok) {
      ok = logzip_add(zip, items, "README.txt", (guint8 *)readme, strlen(readme));
   }
   g_free(readme);
   const struct {
      const char *filename, *entry;
   } optional[] = {{"rustyrig-core-stalls", "core-stalls.log"}, {"rustyrig-gtk-profile", "gtk-profile.log"}};
   for (unsigned i = 0; ok && i < G_N_ELEMENTS(optional); i++) {
      gchar *source = g_strdup_printf("%s/%s-%ld.log", g_get_home_dir(), optional[i].filename, (long)getpid());
      gchar *contents = NULL;
      gsize len = 0;
      GStatBuf statbuf;
      if (g_stat(source, &statbuf) == 0 && S_ISREG(statbuf.st_mode) && statbuf.st_size > 8 * 1024 * 1024) {
         ok = FALSE;
      } else if (g_file_get_contents(source, &contents, &len, NULL)) {
         ok = logzip_add(zip, items, optional[i].entry, (const guint8 *)contents, len);
      }
      g_free(contents);
      g_free(source);
   }
   if (ok) {
      ok = logzip_finish(zip, items);
   }
   if (ok) {
      GError *error = NULL;
      ok = g_file_set_contents(path, (const gchar *)zip->data, zip->len, &error);
      if (!ok) {
         logview_io_error(v, "Cannot write diagnostic ZIP", error ? error->message : "Write failed");
      }
      g_clear_error(&error);
   } else {
      logview_io_error(v, "Diagnostic bundle too large", "The retained logs or a watchdog file exceed the 8 MB per-file limit.");
   }
   g_array_unref(items);
   g_byte_array_unref(zip);
   g_free(path);
}
static void logview_export_bundle_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   logview_export_bundle(user);
}
static void logview_export_clicked(GtkButton *button, gpointer user) {
   GtkLogView *v = user;
   GtkWidget *menu = gtk_menu_new();
   const char *names[] = {"Export All (CSV)", "Export Selected (CSV)"};
   for (unsigned i = 0; i < G_N_ELEMENTS(names); i++) {
      GtkWidget *item = gtk_menu_item_new_with_label(names[i]);
      g_object_set_data(G_OBJECT(item), "selected-only", GINT_TO_POINTER(i));
      g_signal_connect(item, "activate", G_CALLBACK(logview_export_menu_item), v);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   GtkWidget *bundle = gtk_menu_item_new_with_label("Diagnostic Bundle (ZIP)…");
   g_signal_connect(bundle, "activate", G_CALLBACK(logview_export_bundle_menu), v);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), bundle);
   gtk_widget_show_all(menu);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(button), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}
/* Session capture writes the same structured, escaped CSV as Export All.
 * It includes all retained entries (including rows currently filtered out). */
static void logview_start_session_file(GtkLogView *v, const char *path) {
   if (!path || !*path) {
      return;
   }
   gchar *csv = logview_csv(v, FALSE);
   FILE *f = g_fopen(path, "wb");
   if (!f) {
      logview_io_error(v, "Cannot start session log", g_strerror(errno));
      g_free(csv);
      return;
   }
   size_t len = strlen(csv);
   if (fwrite(csv, 1, len, f) != len || fflush(f) != 0) {
      logview_io_error(v, "Cannot write session log", g_strerror(errno));
      fclose(f);
      g_free(csv);
      return;
   }
   g_free(csv);
   if (v->session_log) {
      fclose(v->session_log);
   }
   v->session_log = f;
   g_free(v->session_path);
   v->session_path = g_strdup(path);
   /* Include the same boundary in the visible Log tab for support bundles. */
   gtk_logview_append(v, FALSE, "Client", LOG_INFO, "gtk.log",
                      "SESSION CAPTURE START — preceding rows are retained backlog; following rows were captured live");
}
static void logview_message_width(GObject *column, GParamSpec *property, gpointer data) {
   (void)property;
   int width = gtk_tree_view_column_get_width(GTK_TREE_VIEW_COLUMN(column));

   if (width > 0) {
      g_object_set(G_OBJECT(data), "wrap-width", MAX(40, width - 14), NULL);
   }
}

static gboolean logview_key(GtkWidget *widget, GdkEventKey *event, gpointer data) {
   (void)widget;
   GtkLogView *v = data;

   if ((event->state & GDK_CONTROL_MASK) && (event->keyval == GDK_KEY_c || event->keyval == GDK_KEY_C)) {
      /* Ctrl+C copies columns as TSV; Ctrl+Shift+C exports valid CSV. */
      gboolean csv = (event->state & GDK_SHIFT_MASK) != 0;
      gchar *selection = logview_selected_text(data, csv);

      if (*selection) {
         gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), selection, -1);
      }
      g_free(selection);

      return TRUE;
   }

   /* Keep copying selected rows and manual tail navigation in one handler. */
   switch (event->keyval) {
      case GDK_KEY_Up:
      case GDK_KEY_KP_Up:
      case GDK_KEY_Page_Up:
      case GDK_KEY_KP_Page_Up:
      case GDK_KEY_Home:
      case GDK_KEY_KP_Home:
         v->follow_end = FALSE;
         if (v->scroll_idle) {
            g_source_remove(v->scroll_idle);
            v->scroll_idle = 0;
         }
         break;
      case GDK_KEY_End:
      case GDK_KEY_KP_End:
         v->follow_end = TRUE;
         if (!v->scroll_idle) {
            v->scroll_idle = g_idle_add(logview_scroll_end, v);
         }
         break;
      default:
         break;
   }
   return FALSE;
}

static gboolean context(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   if (event->type != GDK_BUTTON_PRESS || event->button != 3) {
      return FALSE;
   }
   GtkLogView *v = data;
   GtkTreePath *path = NULL;

   if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), (int)event->x, (int)event->y, &path, NULL, NULL, NULL)) {
      return FALSE;
   }
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(widget));

   /* Right-clicking an already selected row preserves multi-selection. */
   if (!gtk_tree_selection_path_is_selected(selection, path)) {
      gtk_tree_selection_unselect_all(selection);
      gtk_tree_selection_select_path(selection, path);
   }
   gtk_tree_path_free(path);
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *all = gtk_menu_item_new_with_label("Select All");
   g_signal_connect(all, "activate", G_CALLBACK(logview_select_all), v);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), all);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   copy_option(menu, "Copy Selected Rows (CSV)", v, TRUE);
   copy_option(menu, "Copy Selected Rows (TSV)", v, FALSE);
   GtkWidget *related = gtk_menu_item_new_with_label("Find Related…");
   gtk_widget_set_sensitive(related, FALSE);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), related);
   gtk_widget_show_all(menu);
   g_signal_connect(menu, "selection-done", G_CALLBACK(logview_menu_done), NULL);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

/* The server side is a template only. Never send a log.level command. */
typedef struct {
   GtkWidget *dialog, *target, *spec, *subsys, *level, *apply;
   GtkWidget *profile, *session_file, *runtime_file;
   GtkLogView *view;
   gchar *client_draft, *server_draft;
   int current_target;
} LogComposer;
/* Debugging recipes are intentionally narrow: keep the default noise low
 * and opt into the subsystem implicated by a user's bug report. */
typedef struct {
   const char *name, *rules;
} LogPreset;
static const LogPreset log_presets[] = {
   {"Normal", "*:info"},
   /* A cross-subsystem report with latency, audio quality and stall context.
    * Keep unrelated network, chat and hardware traffic at WARN. */
   {"Profiling / performance", "*:warn,profiling.*:debug,profile.*:debug,core.scheduler:debug,core.thread:debug,core.event:debug,audio.*:info,fwdsp.*:info,gtk."
                               "*:info,local.bridge:info,local.bridge.*:info,profile.media.rtp:debug"},
   {"Core stalls / freezes", "*:warn,core.scheduler:debug,core.thread:debug,core.event:debug,profiling.gtk:debug"},
   {"SDR connection / directory", "*:warn,receiver.*:debug,sdr.*:debug,local.bridge.*:debug,bridge:debug"},
   {"Audio / underruns", "*:warn,audio.*:debug,profiling.audio:debug,core.scheduler:debug,fwdsp.*:debug,profile.media.rtp:debug"},
   {"Patchbay / DSP", "*:warn,audio.*:debug,profiling.audio:debug,routing.*:debug,gtk.routing:debug,core.scheduler:debug"},
   {"Modems / decoders", "*:warn,modem.*:debug,decoder.*:debug,audio.*:info"},
   {"Network / cluster", "*:warn,connman.*:debug,media.*:debug,mesh.*:debug,ws.*:debug"},
   {"GTK UI / windows", "*:warn,gtk.*:debug,profiling.gtk:debug,core.scheduler:debug"},
   {"Everything (very verbose)", "*:debug"}};
/* Built-in recipes are reserved regardless of capitalization. They are
 * never persisted under their names, even if older user settings collide. */
static gboolean composer_profile_builtin(const char *name) {
   if (!name) return FALSE;
   for (unsigned i = 0; i < G_N_ELEMENTS(log_presets); i++) {
      if (!g_ascii_strcasecmp(name, log_presets[i].name)) return TRUE;
   }
   return FALSE;
}
/* Return the stored spelling, so replacing "My Profile" via
 * "my profile" updates its existing key rather than orphaning a new one. */
static gchar *composer_profile_user_name(const char *name) {
   gchar *list = rrclient_database_setting_get("ui.gtk.log.profile.names");
   gchar *found = NULL;
   if (list) {
      gchar **names = g_strsplit(list, "\n", -1);
      for (unsigned i = 0; names[i]; i++) {
         if (!g_ascii_strcasecmp(name, names[i])) {
            found = g_strdup(names[i]);
            break;
         }
      }
      g_strfreev(names);
   }
   g_free(list);
   return found;
}
static gchar *composer_profile_key(const char *name) {
   gchar *encoded = g_uri_escape_string(name, NULL, TRUE);
   gchar *key = g_strconcat("ui.gtk.log.profile.", encoded, NULL);
   g_free(encoded);
   return key;
}
static void composer_profiles_refresh(LogComposer *c, const char *selected) {
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c->profile));
   for (unsigned i = 0; i < G_N_ELEMENTS(log_presets); i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c->profile), log_presets[i].name, log_presets[i].name);
   }
   char *list = rrclient_database_setting_get("ui.gtk.log.profile.names");
   if (list && *list) {
      gchar **names = g_strsplit(list, "\n", -1);
      for (unsigned i = 0; names[i]; i++) {
         if (*names[i] && !composer_profile_builtin(names[i])) {
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c->profile), names[i], names[i]);
         }
      }
      g_strfreev(names);
   }
   g_free(list);
   if (!selected || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(c->profile), selected)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(c->profile), 0);
   }
}
static void composer_profile_load(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   const char *name = gtk_combo_box_get_active_id(GTK_COMBO_BOX(c->profile));
   if (!name) {
      return;
   }
   const char *spec = NULL;
   for (unsigned i = 0; i < G_N_ELEMENTS(log_presets); i++) {
      if (!strcmp(name, log_presets[i].name)) {
         spec = log_presets[i].rules;
         break;
      }
   }
   gchar *saved = NULL;
   if (!spec) {
      gchar *key = composer_profile_key(name);
      saved = rrclient_database_setting_get(key);
      g_free(key);
      spec = saved;
   }
   if (spec) {
      gtk_entry_set_text(GTK_ENTRY(c->spec), spec);
   }
   g_free(saved);
}
static void composer_profile_save(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   GtkWidget *d = gtk_dialog_new_with_buttons("Save log-level profile", GTK_WINDOW(c->dialog),
                                              GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              "_Cancel", GTK_RESPONSE_CANCEL,
                                              "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Profile name");
   gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), entry, FALSE, FALSE, 0);
   gtk_widget_show_all(d);
   if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
      gchar *name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
      g_strstrip(name);
      gboolean valid = *name && strlen(name) <= 80 && g_utf8_validate(name, -1, NULL) &&
                       !strchr(name, '\n') && !strchr(name, '\r');
      if (!valid) {
         logview_io_error(c->view, "Invalid profile name",
                          "Use a nonempty UTF-8 name of up to 80 bytes without line breaks.");
      } else if (composer_profile_builtin(name)) {
         logview_io_error(c->view, "Reserved profile name",
                          "That name belongs to a system-supplied log profile. Choose another name.");
      } else {
         gchar *stored_name = composer_profile_user_name(name);
         gboolean registered = stored_name != NULL;
         gboolean existing = registered;
         /* Use the existing user's canonical spelling for the key and
          * overwrite confirmation. */
         if (stored_name) {
            g_free(name);
            name = stored_name;
         }
         /* The list is the normal index, but an orphaned saved key may
          * also be present after an interrupted or older profile save. */
         gchar *key = composer_profile_key(name);
         gchar *prior = rrclient_database_setting_get(key);
         if (prior) existing = TRUE;
         g_free(prior);
         gboolean proceed = TRUE;
         if (existing) {
            GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(c->dialog),
                 GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                 GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                 "Replace your existing profile '%s'?", name);
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm),
                 "The saved log-level rules for this user profile will be overwritten.");
            gtk_dialog_add_buttons(GTK_DIALOG(confirm), "_Cancel", GTK_RESPONSE_CANCEL,
                                   "_Replace", GTK_RESPONSE_ACCEPT, NULL);
            proceed = gtk_dialog_run(GTK_DIALOG(confirm)) == GTK_RESPONSE_ACCEPT;
            gtk_widget_destroy(confirm);
         }
         if (proceed) {
            if (rrclient_database_setting_set(key, gtk_entry_get_text(GTK_ENTRY(c->spec)))) {
               if (!registered) {
                  gchar *old = rrclient_database_setting_get("ui.gtk.log.profile.names");
                  gchar *list = g_strdup_printf("%s%s%s", old ? old : "",
                                                old && *old ? "\n" : "", name);
                  if (!rrclient_database_setting_set("ui.gtk.log.profile.names", list))
                     logview_io_error(c->view, "Profile index save failed",
                                      "Profile rules were saved, but the profile list could not be updated.");
                  g_free(list);
                  g_free(old);
               }
               composer_profiles_refresh(c, name);
            } else {
               logview_io_error(c->view, "Profile save failed",
                                "Could not save this log-level profile.");
            }
         }
         g_free(key);
      }
      g_free(name);
   }
   gtk_widget_destroy(d);
}
static void composer_runtime_reopen(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   const char *path = gtk_entry_get_text(GTK_ENTRY(c->runtime_file));
   if (!path || !*path || !strcmp(path, "-") || strlen(path) >= sizeof(((rrclient_log_file_request_t *)0)->path)) {
      logview_io_error(c->view, "Invalid log.file", "Specify a nonempty writable path (up to 1023 bytes).");
      return;
   }
   rrclient_log_file_request_t request = {0};
   g_strlcpy(request.path, path, sizeof(request.path));
   rr_event_message_t msg = {.name = RRCLIENT_LOG_FILE_REQUEST, .payload = &request, .length = sizeof(request)};
   event_emit_message(&msg);
}
static void composer_session_browse(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   gchar *path = logview_choose_csv(c->view, "Capture Session Log (CSV)", "rustyrig-session-log.csv");
   if (path) {
      gtk_entry_set_text(GTK_ENTRY(c->session_file), path);
   }
   g_free(path);
}
static void composer_session_start(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   const char *path = gtk_entry_get_text(GTK_ENTRY(c->session_file));
   logview_start_session_file(c->view, path);
}
static void composer_session_stop(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   GtkLogView *v = c->view;
   if (!v->session_log) {
      return;
   }
   gtk_logview_append(v, FALSE, "Client", LOG_INFO, "gtk.log", "SESSION CAPTURE STOP — live session recording ended");
   fclose(v->session_log);
   v->session_log = NULL;
   g_clear_pointer(&v->session_path, g_free);
}

/* Filter the subsystem dropdown against text typed directly into its entry. Keep the entry editable so manually specified subsystem globs still work. */
static gboolean composer_subsys_visible(GtkTreeModel *model, GtkTreeIter *iter, gpointer data) {
   GtkEntry *entry = GTK_ENTRY(data);
   const gchar *search = gtk_entry_get_text(entry);

   if (!search || !*search) {
      return TRUE;
   }
   gchar *name = NULL;
   gtk_tree_model_get(model, iter, 0, &name, -1);
   gchar *needle = g_utf8_casefold(search, -1);
   gchar *haystack = g_utf8_casefold(name ? name : "", -1);
   gboolean match = g_strstr_len(haystack, -1, needle) != NULL;
   g_free(name);
   g_free(needle);
   g_free(haystack);

   return match;
}

static void composer_subsys_search_changed(GtkEditable *entry, gpointer data) {
   (void)entry;
   gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(data));
}

static void composer_target_changed(GtkComboBox *combo, gpointer data) {
   LogComposer *c = data;
   int target = gtk_combo_box_get_active(combo);
   gboolean server = target == 1;

   if (c->current_target == 1) {
      g_free(c->server_draft);
      c->server_draft = g_strdup(gtk_entry_get_text(GTK_ENTRY(c->spec)));
   } else if (c->current_target == 0) {
      g_free(c->client_draft);
      c->client_draft = g_strdup(gtk_entry_get_text(GTK_ENTRY(c->spec)));
   }
   c->current_target = target;
   gtk_entry_set_text(GTK_ENTRY(c->spec), server ? c->server_draft : c->client_draft);
   gtk_widget_set_sensitive(c->apply, !server);
   gtk_widget_set_tooltip_text(c->apply, server ? "Remote log.level cannot be changed over the network; copy it for the server administrator." : NULL);
}

static void composer_add_rule(GtkButton *button, gpointer data) {
   (void)button;
   LogComposer *c = data;
   gchar *name = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(c->subsys));
   gchar *level = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(c->level));

   if (!name || !level) {
      g_free(name);
      g_free(level);

      return;
   }
   const char *old = gtk_entry_get_text(GTK_ENTRY(c->spec));
   gchar *next = g_strdup_printf("%s%s%s:%s", old, *old ? "," : "", name, level);
   gtk_entry_set_text(GTK_ENTRY(c->spec), next);
   g_free(next);
   g_free(name);
   g_free(level);
}

void gtk_logview_settings_open(GtkLogView *view) {
   if (!view || !GTK_IS_WINDOW(gtk_widget_get_toplevel(view->page))) {
      return;
   }
   LogComposer c = {.current_target = -1};
   c.dialog =
      gtk_dialog_new_with_buttons("Logger Settings", GTK_WINDOW(gtk_widget_get_toplevel(view->page)), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Close", GTK_RESPONSE_CLOSE, "_Copy", GTK_RESPONSE_APPLY, "_Apply to Client", GTK_RESPONSE_ACCEPT, NULL);
   c.apply = gtk_dialog_get_widget_for_response(GTK_DIALOG(c.dialog), GTK_RESPONSE_ACCEPT);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(c.dialog));
   GtkWidget *layout = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(layout), 8);
   gtk_grid_set_column_spacing(GTK_GRID(layout), 8);
   gtk_container_set_border_width(GTK_CONTAINER(layout), 12);
   gtk_container_add(GTK_CONTAINER(area), layout);

   c.target = gtk_combo_box_text_new();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c.target), "Client (local)");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c.target), "Server (copy only)");
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("Target"), 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), c.target, 1, 0, 2, 1);

   c.subsys = gtk_combo_box_text_new_with_entry();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c.subsys), "*");

   for (size_t i = 0; rr_log_subsystems[i]; i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c.subsys), rr_log_subsystems[i]);
   }

   /* Wrap the built-in subsystem list in a live substring filter. The combo's entry is both the search field and the custom-rule input. */
   GtkTreeModel *subsystems = gtk_combo_box_get_model(GTK_COMBO_BOX(c.subsys));
   GtkTreeModel *filtered_subsystems = gtk_tree_model_filter_new(subsystems, NULL);
   GtkWidget *subsys_entry = gtk_bin_get_child(GTK_BIN(c.subsys));
   gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(filtered_subsystems), composer_subsys_visible, subsys_entry, NULL);
   gtk_combo_box_set_model(GTK_COMBO_BOX(c.subsys), filtered_subsystems);
   g_signal_connect(subsys_entry, "changed", G_CALLBACK(composer_subsys_search_changed), filtered_subsystems);
   gtk_combo_box_set_active(GTK_COMBO_BOX(c.subsys), 0);
   g_object_unref(filtered_subsystems);
   c.level = gtk_combo_box_text_new();
   const char *const levels[] = {"crit", "audit", "warn", "info", "debug", "crazy", "blitz", NULL};

   for (unsigned i = 0; levels[i]; i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c.level), levels[i]);
   }

   gtk_combo_box_set_active(GTK_COMBO_BOX(c.level), 3);
   GtkWidget *add = gtk_button_new_with_label("Add rule");
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("Subsystem"), 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), c.subsys, 1, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), c.level, 2, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), add, 2, 2, 1, 1);
   g_signal_connect(add, "clicked", G_CALLBACK(composer_add_rule), &c);

   c.spec = gtk_entry_new();
   gtk_widget_set_hexpand(c.spec, TRUE);
   gtk_entry_set_placeholder_text(GTK_ENTRY(c.spec), "*:info,media.*:debug");
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("log.level"), 0, 3, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), c.spec, 1, 3, 2, 1);
   GtkWidget *help = gtk_label_new("Client applies locally; server can only be copied. No network changes.");
   gtk_grid_attach(GTK_GRID(layout), help, 0, 4, 3, 1);

   /* Reusable diagnostic profiles, saved in the client settings DB. */
   GtkWidget *profile_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   c.profile = gtk_combo_box_text_new();
   gtk_widget_set_hexpand(c.profile, TRUE);
   GtkWidget *load = gtk_button_new_with_label("Load");
   GtkWidget *save = gtk_button_new_with_label("Save as…");
   gtk_box_pack_start(GTK_BOX(profile_row), c.profile, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(profile_row), load, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(profile_row), save, FALSE, FALSE, 0);
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("Debug profile"), 0, 5, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), profile_row, 1, 5, 2, 1);
   c.view = view;
   composer_profiles_refresh(&c, "Normal");
   g_signal_connect(load, "clicked", G_CALLBACK(composer_profile_load), &c);
   g_signal_connect(save, "clicked", G_CALLBACK(composer_profile_save), &c);

   GtkWidget *session_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   c.session_file = gtk_entry_new();
   gtk_widget_set_hexpand(c.session_file, TRUE);
   gtk_entry_set_placeholder_text(GTK_ENTRY(c.session_file), "Choose a CSV file for retained history + live session events");
   if (view->session_path) {
      gtk_entry_set_text(GTK_ENTRY(c.session_file), view->session_path);
   }
   GtkWidget *browse = gtk_button_new_with_label("Browse…");
   GtkWidget *capture = gtk_button_new_with_label("Start capture");
   GtkWidget *stop_capture = gtk_button_new_with_label("Stop");
   gtk_box_pack_start(GTK_BOX(session_row), c.session_file, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(session_row), browse, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(session_row), capture, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(session_row), stop_capture, FALSE, FALSE, 0);
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("Session log file"), 0, 6, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), session_row, 1, 6, 2, 1);
   g_signal_connect(browse, "clicked", G_CALLBACK(composer_session_browse), &c);
   g_signal_connect(capture, "clicked", G_CALLBACK(composer_session_start), &c);
   g_signal_connect(stop_capture, "clicked", G_CALLBACK(composer_session_stop), &c);
   GtkWidget *session_help = gtk_label_new("Capture starts with the retained backlog, adds a SESSION CAPTURE START marker, "
                                           "then appends new entries until Stop or client exit.");
   gtk_label_set_line_wrap(GTK_LABEL(session_help), TRUE);
   gtk_label_set_xalign(GTK_LABEL(session_help), 0.);
   gtk_grid_attach(GTK_GRID(layout), session_help, 0, 7, 3, 1);

   GtkWidget *runtime_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   c.runtime_file = gtk_entry_new();
   gtk_widget_set_hexpand(c.runtime_file, TRUE);
   gtk_entry_set_placeholder_text(GTK_ENTRY(c.runtime_file), "~/rrclient.log or /absolute/path/rrclient.log");
   gtk_entry_set_text(GTK_ENTRY(c.runtime_file), cfg_get("log.file") ? cfg_get("log.file") : "~/rrclient.log");
   GtkWidget *reopen = gtk_button_new_with_label("Apply / Reopen");
   gtk_box_pack_start(GTK_BOX(runtime_row), c.runtime_file, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(runtime_row), reopen, FALSE, FALSE, 0);
   gtk_grid_attach(GTK_GRID(layout), gtk_label_new("Runtime log.file"), 0, 8, 1, 1);
   gtk_grid_attach(GTK_GRID(layout), runtime_row, 1, 8, 2, 1);
   g_signal_connect(reopen, "clicked", G_CALLBACK(composer_runtime_reopen), &c);
   GtkWidget *runtime_hint = gtk_label_new(rrclient_config_file_log_explicit() ? "Reopens the logger now; ~ and $HOME are supported. An explicit "
                                                                                 "log.file in rrclient.cfg takes precedence on the next startup/reload. "
                                                                                 "Edit rrclient.cfg to persist the path."
                                                                               : "Reopens the logger without restarting; ~ and $HOME are supported. "
                                                                                 "Use Save Config or /save to keep this destination.");
   gtk_label_set_line_wrap(GTK_LABEL(runtime_hint), TRUE);
   gtk_label_set_xalign(GTK_LABEL(runtime_hint), 0.);
   gtk_grid_attach(GTK_GRID(layout), runtime_hint, 0, 9, 3, 1);

   c.client_draft = g_strdup(cfg_get("log.level") ? cfg_get("log.level") : "*:info");
   c.server_draft = g_strdup("*:info");
   gtk_combo_box_set_active(GTK_COMBO_BOX(c.target), 0);
   gtk_entry_set_text(GTK_ENTRY(c.spec), c.client_draft);
   g_signal_connect(c.target, "changed", G_CALLBACK(composer_target_changed), &c);
   gtk_widget_show_all(area);

   int response;
   while ((response = gtk_dialog_run(GTK_DIALOG(c.dialog))) != GTK_RESPONSE_CLOSE && response != GTK_RESPONSE_DELETE_EVENT) {
      const char *text = gtk_entry_get_text(GTK_ENTRY(c.spec));

      if (response == GTK_RESPONSE_APPLY) {
         gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text, -1);
      } else if (response == GTK_RESPONSE_ACCEPT && gtk_combo_box_get_active(GTK_COMBO_BOX(c.target)) == 0) {
         if (strlen(text) >= sizeof(((rrclient_log_level_request_t *)0)->spec)) {
            GtkWidget *warning = gtk_message_dialog_new(GTK_WINDOW(c.dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "log.level is too long");
            gtk_dialog_run(GTK_DIALOG(warning));
            gtk_widget_destroy(warning);
         } else {
            rrclient_log_level_request_t request = {0};
            g_strlcpy(request.spec, text, sizeof(request.spec));
            rr_event_message_t message = {.name = RRCLIENT_LOG_LEVEL_REQUEST, .payload = &request, .length = sizeof(request)};
            event_emit_message(&message);
         }
      }
   }
   gtk_widget_destroy(c.dialog);
   g_free(c.client_draft);
   g_free(c.server_draft);
}

static void composer_open(GtkButton *button, gpointer data) {
   (void)button;
   gtk_logview_settings_open(data);
}

GtkLogView *gtk_logview_new(unsigned limit) {
   GtkLogView *v = g_new0(GtkLogView, 1);
   v->limit = limit ? limit : 1000;
   v->follow_end = TRUE;
   v->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   v->client = gtk_check_button_new_with_label("Client");
   v->host = gtk_check_button_new_with_label("Host");
   char *client_setting = rrclient_config_ignore_db() ? NULL : rrclient_database_setting_get("ui.gtk.log.client");
   char *host_setting = rrclient_config_ignore_db() ? NULL : rrclient_database_setting_get("ui.gtk.log.host");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(v->client),
                                client_setting ? !g_ascii_strcasecmp(client_setting, "true") : cfg_get_bool("ui.gtk.log.client", true));
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(v->host), host_setting ? !g_ascii_strcasecmp(host_setting, "true") : cfg_get_bool("ui.gtk.log.host", false));
   g_free(client_setting);
   g_free(host_setting);
   GtkWidget *levels_button = gtk_button_new();
   GtkWidget *settings_label = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *settings_icon = gtk_image_new_from_icon_name("preferences-system", GTK_ICON_SIZE_BUTTON);
   gtk_box_pack_start(GTK_BOX(settings_label), settings_icon, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(settings_label), gtk_label_new("Logger Settings"), FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(levels_button), settings_label);
   gtk_widget_show_all(settings_label);
   GtkWidget *export_button = gtk_button_new_with_label("Export ▾");
   g_signal_connect(export_button, "clicked", G_CALLBACK(logview_export_clicked), v);
   g_signal_connect(levels_button, "clicked", G_CALLBACK(composer_open), v);
   v->filter = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(v->filter), "Filter logs…");
   gtk_entry_set_width_chars(GTK_ENTRY(v->filter), 24);
   gtk_box_pack_start(GTK_BOX(top), v->client, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(top), v->host, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(top), v->filter, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(top), levels_button, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(top), export_button, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(v->page), top, FALSE, FALSE, 0);
   v->store = gtk_list_store_new(COL_COUNT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
   v->filtered = gtk_tree_model_filter_new(GTK_TREE_MODEL(v->store), NULL);
   gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(v->filtered), visible, v, NULL);
   v->tree = gtk_tree_view_new_with_model(v->filtered);
   rr_gtk_tree_style(v->tree);
   gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(v->tree)), GTK_SELECTION_MULTIPLE);
   const char *headers[] = {"Time", "Source", "Level", "Subsystem", "Message"};
   const int widths[] = {150, 135, 72, 130, 460};

   for (int i = 0; i < 5; i++) {
      GtkCellRenderer *cell = gtk_cell_renderer_text_new();
      GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(headers[i], cell, "text", i, NULL);

      if (i == COL_MESSAGE) {
         /* Wrap even UUIDs/URLs with no whitespace. Track column resizing. */
         g_object_set(G_OBJECT(cell), "wrap-mode", PANGO_WRAP_CHAR, "wrap-width", widths[i] - 14, NULL);
         g_signal_connect(column, "notify::width", G_CALLBACK(logview_message_width), cell);
      }
      gtk_tree_view_column_set_cell_data_func(column, cell, rr_gtk_tree_stripe_cell, v->tree, NULL);
      gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_FIXED);
      gtk_tree_view_column_set_fixed_width(column, widths[i]);
      gtk_tree_view_column_set_resizable(column, TRUE);
      gtk_tree_view_column_set_expand(column, i == COL_MESSAGE);
      gtk_tree_view_append_column(GTK_TREE_VIEW(v->tree), column);
   }

   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_container_add(GTK_CONTAINER(scroll), v->tree);
   v->vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
   g_signal_connect(v->vadj, "value-changed", G_CALLBACK(logview_scrolled), v);
   g_signal_connect(scroll, "scroll-event", G_CALLBACK(logview_wheel), v);
   g_signal_connect(v->tree, "key-press-event", G_CALLBACK(logview_key), v);
   GtkWidget *bar = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scroll));
   g_signal_connect(bar, "change-value", G_CALLBACK(logview_range_change), v);
   gtk_box_pack_start(GTK_BOX(v->page), scroll, TRUE, TRUE, 0);
   g_signal_connect(v->client, "toggled", G_CALLBACK(log_source_toggled), v);
   g_signal_connect(v->host, "toggled", G_CALLBACK(log_source_toggled), v);
   g_signal_connect(v->filter, "changed", G_CALLBACK(refresh), v);
   g_signal_connect(v->tree, "button-press-event", G_CALLBACK(context), v);
   g_signal_connect(v->page, "destroy", G_CALLBACK(logview_destroy), v);
   v->level_token = event_on_message_domain_token(RRCLIENT_LOG_LEVEL_APPLIED, log_levels_applied, v, "gtk");
   v->file_token = event_on_message_domain_token(RRCLIENT_LOG_FILE_APPLIED, log_file_applied, v, "gtk");
   g_object_unref(v->filtered);
   g_object_unref(v->store);

   return v;
}

GtkWidget *gtk_logview_widget(GtkLogView *view) {
   return view ? view->page : NULL;
}

void gtk_logview_clear(GtkLogView *view) {
   if (view) {
      gtk_list_store_clear(view->store);
      view->follow_end = TRUE;
   }
}

void gtk_logview_append(GtkLogView *v, gboolean host, const char *source, logpriority_t level, const char *subsys, const char *message) {
   if (!v) {
      return;
   }
   time_t current = time(NULL);
   struct tm local;
   char timestamp[40] = "";

   if (localtime_r(&current, &local)) {
      strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local);
   }
   GtkTreeIter row;
   gboolean follow = v->follow_end;
   /* Register the follow operation before changing model height: GTK may
    * emit adjustment value-changed synchronously while inserting rows. */
   if (follow && !v->scroll_idle) {
      v->scroll_idle = g_idle_add(logview_scroll_end, v);
   }
   gtk_list_store_append(v->store, &row);
   gchar *safe = g_utf8_make_valid(message ? message : "", -1);
   gtk_list_store_set(v->store, &row, COL_TIME, timestamp, COL_SOURCE, source ? source : (host ? "host" : "client"), COL_LEVEL, log_priority_to_str(level),
                      COL_SUBSYS, subsys ? subsys : "", COL_MESSAGE, safe, COL_HOST, host, -1);
   if (v->session_log) {
      GString *line = g_string_new(NULL);
      logview_csv_row(line, GTK_TREE_MODEL(v->store), &row);
      if (fwrite(line->str, 1, line->len, v->session_log) != line->len || fflush(v->session_log) != 0) {
         /* Keep the tab operational even if disk fills or is removed. */
         fclose(v->session_log);
         v->session_log = NULL;
         g_clear_pointer(&v->session_path, g_free);
      }
      g_string_free(line, TRUE);
   }
   g_free(safe);

   if (gtk_tree_model_iter_n_children(GTK_TREE_MODEL(v->store), NULL) > (gint)v->limit) {
      GtkTreeIter first;

      if (gtk_tree_model_get_iter_first(GTK_TREE_MODEL(v->store), &first)) {
         gtk_list_store_remove(v->store, &first);
      }
   }
   if (follow) {
      v->follow_end = TRUE;
   }
}
