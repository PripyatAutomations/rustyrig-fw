#include <rrclient/gtk.status-log.h>
// SPDX-License-Identifier: GPL-2.0-only
/* Operator-editable SDR directory source list. No network access on edit. */
#include "gtk.directory-sources.h"
#include <rrclient/directory.sources.edit.h>
#include <string.h>
enum { SC_NAME, SC_GROUP, SC_TYPE, SC_PRIORITY, SC_URL, SC_ENABLED, SC_INDEX, SC_NCOL };
typedef struct {
   GtkWidget *dialog, *tree;
   GtkListStore *store;
   GPtrArray *items;
} SourceUI;
static int selected(SourceUI *ui) {
   GtkTreeModel *model = NULL;
   GtkTreeIter iter;
   guint id = G_MAXUINT;
   if (!gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), &model, &iter)) {
      return -1;
   }
   gtk_tree_model_get(model, &iter, SC_INDEX, &id, -1);
   return id < ui->items->len ? (int)id : -1;
}
static void repaint(SourceUI *ui, int select) {
   gtk_list_store_clear(ui->store);
   for (guint i = 0; i < ui->items->len; i++) {
      const rr_directory_source_t *s = g_ptr_array_index(ui->items, i);
      GtkTreeIter it;
      char priority[24];
      g_snprintf(priority, sizeof(priority), "%d", s->priority);
      gtk_list_store_append(ui->store, &it);
      gtk_list_store_set(ui->store, &it, SC_NAME, s->name, SC_GROUP, s->group, SC_TYPE, s->provider, SC_PRIORITY, priority, SC_URL, s->url, SC_ENABLED,
                         s->enabled ? "Yes" : "No", SC_INDEX, i, -1);
      if ((int)i == select) {
         gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), &it);
      }
   }
}
static gboolean edit_one(SourceUI *ui, rr_directory_source_t *s) {
   GtkWidget *dlg = gtk_dialog_new_with_buttons("Directory source", GTK_WINDOW(ui->dialog), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   GtkWidget *fields[4];
   const char *labels[] = {"Name", "Group", "URL", "Priority"};
   const char *values[] = {s->name, s->group, s->url, NULL};
   for (unsigned i = 0; i < 4; i++) {
      GtkWidget *label = gtk_label_new(labels[i]);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      fields[i] = i == 3 ? gtk_spin_button_new_with_range(-1000, 1000, 1) : gtk_entry_new();
      if (i == 3) {
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(fields[i]), s->priority);
      } else {
         gtk_entry_set_text(GTK_ENTRY(fields[i]), values[i] ? values[i] : "");
      }
      gtk_widget_set_hexpand(fields[i], TRUE);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }
   GtkWidget *type = gtk_combo_box_text_new();
   const char *types[] = {"auto", "kiwi", "openwebrx", "spyserver", "ubersdr", "fmdx", "sdrlist", "websdr", "web888", "phantomsdr", "novasdr", "sdrpp", "soapyremote", "rtl_tcp", "ka9q"};
   unsigned current = 0;
   for (unsigned i = 0; i < G_N_ELEMENTS(types); i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(type), types[i]);
      if (s->provider && !strcmp(s->provider, types[i])) {
         current = i;
      }
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(type), current);
   GtkWidget *label = gtk_label_new("Type");
   gtk_label_set_xalign(GTK_LABEL(label), 0);
   gtk_grid_attach(GTK_GRID(grid), label, 0, 4, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), type, 1, 4, 1, 1);
   GtkWidget *enabled = gtk_check_button_new_with_label("Enabled");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enabled), s->enabled);
   gtk_grid_attach(GTK_GRID(grid), enabled, 0, 5, 2, 1);
   GtkWidget *note = gtk_label_new("Native catalog feeds include KiwiSDR, SpyServer, FM-DX, UberSDR and SDR List. "
                                    "Classic WebSDR and Web-888 are browser reference directories, not JSON feeds. "
                                    "Connected clients prefer the server's verified cached catalog.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_label_set_xalign(GTK_LABEL(note), 0);
   gtk_grid_attach(GTK_GRID(grid), note, 0, 6, 2, 1);
   GtkWidget *error = gtk_label_new("");
   rr_gtk_status_watch(error,"gtk.directory-sources",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(error), 0);
   gtk_grid_attach(GTK_GRID(grid), error, 0, 7, 2, 1);
   gtk_box_pack_start(GTK_BOX(box), grid, TRUE, TRUE, 0);
   gtk_widget_show_all(dlg);
   gboolean saved = FALSE;
   while (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      rr_directory_source_t proposed = {0};
      proposed.id = s->id;
      proposed.name = (char *)gtk_entry_get_text(GTK_ENTRY(fields[0]));
      proposed.group = (char *)gtk_entry_get_text(GTK_ENTRY(fields[1]));
      proposed.url = (char *)gtk_entry_get_text(GTK_ENTRY(fields[2]));
      proposed.priority = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(fields[3]));
      proposed.provider = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(type));
      proposed.enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(enabled));
      if (rr_directory_source_validate(&proposed)) {
         g_free(s->name);
         s->name = g_strdup(proposed.name);
         g_free(s->group);
         s->group = g_strdup(proposed.group);
         g_free(s->url);
         s->url = g_strdup(proposed.url);
         g_free(s->provider);
         s->provider = g_strdup(proposed.provider);
         s->priority = proposed.priority;
         s->enabled = proposed.enabled;
         saved = TRUE;
      } else {
         gtk_label_set_text(GTK_LABEL(error), "Invalid source: use HTTPS, a supported type and valid name/group.");
      }
      g_free(proposed.provider);
      if (saved) {
         break;
      }
   }
   gtk_widget_destroy(dlg);
   return saved;
}
static void source_change(GtkButton *button, gpointer data) {
   SourceUI *ui = data;
   const char *action = g_object_get_data(G_OBJECT(button), "action");
   int index = selected(ui);
   if (!strcmp(action, "add")) {
      rr_directory_source_t *s = g_new0(rr_directory_source_t, 1);
      s->id = g_strdup_printf("source_%08x", g_random_int());
      s->name = g_strdup("New directory");
      s->group = g_strdup("Public directories");
      s->provider = g_strdup("auto");
      s->url = g_strdup("");
      s->priority = 0;
      s->enabled = FALSE;
      if (edit_one(ui, s)) {
         g_ptr_array_add(ui->items, s);
         index = (int)ui->items->len - 1;
      } else {
         rr_directory_source_free(s);
      }
   } else if (index < 0) {
      return;
   } else if (!strcmp(action, "open")) {
      const rr_directory_source_t *src = g_ptr_array_index(ui->items, (guint)index);
      if (src->url && (g_str_has_prefix(src->url, "https://") || g_str_has_prefix(src->url, "http://"))) {
         GError *error = NULL;
         if (!gtk_show_uri_on_window(GTK_WINDOW(ui->dialog), src->url, GDK_CURRENT_TIME, &error)) {
            g_warning("Unable to open SDR directory %s: %s", src->url, error ? error->message : "unknown error");
            g_clear_error(&error);
         }
      }
   } else if (!strcmp(action, "edit")) {
      edit_one(ui, g_ptr_array_index(ui->items, (guint)index));
   } else if (!strcmp(action, "remove")) {
      g_ptr_array_remove_index(ui->items, (guint)index);
      index = -1;
   } else if (!strcmp(action, "up") && index > 0) {
      gpointer temp = g_ptr_array_index(ui->items, (guint)index);
      g_ptr_array_index(ui->items, (guint)index) = g_ptr_array_index(ui->items, (guint)index - 1);
      g_ptr_array_index(ui->items, (guint)index - 1) = temp;
      index--;
   } else if (!strcmp(action, "down") && (guint)index + 1 < ui->items->len) {
      gpointer temp = g_ptr_array_index(ui->items, (guint)index);
      g_ptr_array_index(ui->items, (guint)index) = g_ptr_array_index(ui->items, (guint)index + 1);
      g_ptr_array_index(ui->items, (guint)index + 1) = temp;
      index++;
   }
   repaint(ui, index);
}
void rr_gtk_directory_sources_edit(GtkWindow *parent) {
   SourceUI ui = {0};
   ui.items = rr_directory_sources_load();
   ui.dialog = gtk_dialog_new_with_buttons("SDR directory sources", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
                                           "_Save Changes", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(ui.dialog), 920, 470);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(ui.dialog));
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_widget_set_vexpand(scroll, TRUE);
   ui.store = gtk_list_store_new(SC_NCOL, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT);
   ui.tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui.store));
   const char *titles[] = {"Directory", "Group", "Type", "Priority", "URL", "Enabled"};
   for (int i = 0; i < 6; i++) {
      GtkCellRenderer *cell = gtk_cell_renderer_text_new();
      GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(titles[i], cell, "text", i, NULL);
      gtk_tree_view_column_set_resizable(column, TRUE);
      gtk_tree_view_column_set_expand(column, i == 4);
      gtk_tree_view_append_column(GTK_TREE_VIEW(ui.tree), column);
   }
   gtk_container_add(GTK_CONTAINER(scroll), ui.tree);
   gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 3);
   GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   const char *labels[] = {"Add…", "Edit…", "Open Website", "Remove", "Move Up", "Move Down"};
   const char *names[] = {"add", "edit", "open", "remove", "up", "down"};
   for (unsigned i = 0; i < G_N_ELEMENTS(labels); i++) {
      GtkWidget *button = gtk_button_new_with_label(labels[i]);
      g_object_set_data(G_OBJECT(button), "action", (gpointer)names[i]);
      g_signal_connect(button, "clicked", G_CALLBACK(source_change), &ui);
      gtk_box_pack_start(GTK_BOX(actions), button, FALSE, FALSE, 0);
   }
   gtk_box_pack_start(GTK_BOX(box), actions, FALSE, FALSE, 5);
   GtkWidget *hint = gtk_label_new("Entries are local to this host. A rrserver has its own directory "
                                   "source settings and publishes cached catalogs to connected clients.");
   gtk_label_set_xalign(GTK_LABEL(hint), 0);
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 5);
   repaint(&ui, -1);
   gtk_widget_show_all(ui.dialog);
   if (gtk_dialog_run(GTK_DIALOG(ui.dialog)) == GTK_RESPONSE_ACCEPT) {
      if (!rr_directory_sources_save(ui.items)) {
         GtkWidget *msg =
            gtk_message_dialog_new(GTK_WINDOW(ui.dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "Unable to save directory sources.");
         gtk_dialog_run(GTK_DIALOG(msg));
         gtk_widget_destroy(msg);
      }
   }
   gtk_widget_destroy(ui.dialog);
   g_object_unref(ui.store);
   g_ptr_array_unref(ui.items);
}
