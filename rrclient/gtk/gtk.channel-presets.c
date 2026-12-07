#include <rrclient/gtk.status-log.h>
// SPDX-License-Identifier: GPL-2.0-only
/* Client channel-memory manager, intentionally independent of a specific rig.
 * All edits and imports operate on the same core-owned client.db table. */
#include <gtk/gtk.h>
#include "gtk.channel-presets.h"
#include "gtk.chat.h"
#include "gtk.floating-panel.h"
#include "gtk.core.h"
#include "gtk.tree-style.h"
#include <librustyui/groups.h>
#include <rrclient/channel.presets.h>
#include <rrclient/vfo.h>
#include <rrclient/vfo.snapshot.h>
#include <librustyaxe/event-bus.h>
#include <rrclient/connman.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>

enum { P_GROUP, P_SLOT, P_NAME, P_FREQ, P_MODE, P_WIDTH, P_POWER, P_NOTES, P_COUNT };
typedef struct {
   RRFloatPanel *panel;
   GtkWidget *window, *tree, *status, *group, *slot, *name, *freq, *mode, *width, *power, *notes, *room, *vfo, *server;
   GtkTreeStore *store;
   GHashTable *group_rows;
   char *drag_group;
   unsigned drag_slot;
} PresetUI;
static PresetUI *active;
static rrclient_vfo_snapshot_t memory_vfo_snapshot;
static gboolean memory_vfo_known;
static rr_event_token_t memory_vfo_token;
static void memory_vfo_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(memory_vfo_snapshot)) return;
   const rrclient_vfo_snapshot_t *v = message->payload;
   if (!memchr(v->vfo, 0, sizeof(v->vfo)) ||
       !memchr(v->mode, 0, sizeof(v->mode))) return;
   memory_vfo_snapshot = *v;
   memory_vfo_known = TRUE;
}

/* Group headings have no channel number. G_MAXUINT is model metadata,
 * never a user-visible slot. Keep the same shared alternating-row style. */
static void memory_slot_cell(GtkTreeViewColumn *column, GtkCellRenderer *cell,
                             GtkTreeModel *model, GtkTreeIter *iter,
                             gpointer user) {
   rr_gtk_tree_stripe_cell(column, cell, model, iter, user);
   GtkTreeIter parent;
   if (!gtk_tree_model_iter_parent(model, &parent, iter)) {
      g_object_set(cell, "text", "", NULL);
   } else {
      guint slot = 0;
      gtk_tree_model_get(model, iter, P_SLOT, &slot, -1);
      char label[16];
      g_snprintf(label, sizeof(label), "%u", slot);
      g_object_set(cell, "text", label, NULL);
   }
}

static void refresh_servers(PresetUI *ui) {
   if (!ui->server) {
      return;
   }
   gchar *prior = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(ui->server));
   const char *selected = prior && *prior ? prior : rrclient_selected_server();
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(ui->server));
   int active_index = -1, items = 0;
   for (unsigned i = 0; i < 128; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      if (rrclient_connection_state(profile) != 1) {
         continue;
      }
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui->server), profile);
      if (selected && !strcmp(profile, selected)) {
         active_index = items;
      }
      items++;
   }
   if (active_index < 0 && items) {
      active_index = 0;
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(ui->server), active_index);
   g_free(prior);
}
static void tell(PresetUI *ui, const char *message) {
   gtk_label_set_text(GTK_LABEL(ui->status), message);
}
/* Include user-created empty groups as visible expandable headings. */
static void group_append(const char *name, void *user) {
   PresetUI *ui = user;
   if (!name || !*name || g_hash_table_contains(ui->group_rows, name)) return;
   GtkTreeIter *parent = g_new0(GtkTreeIter, 1);
   gtk_tree_store_append(ui->store, parent, NULL);
   gtk_tree_store_set(ui->store, parent, P_GROUP, name,
                      P_NAME, "", P_SLOT, G_MAXUINT, -1);
   g_hash_table_insert(ui->group_rows, g_strdup(name), parent);
}
/* Group nodes carry no memory: only their children may be selected/applied. */
static void row_append(const rr_channel_preset_t *p, void *user) {
   PresetUI *ui = user;
   /* An orphan row is presented under Ungrouped without losing its
    * stored identity; deletion itself reassigns ownership transactionally. */
   GtkTreeIter *parent = g_hash_table_lookup(ui->group_rows, p->group);
   if (!parent) parent = g_hash_table_lookup(ui->group_rows, "Ungrouped");
   if (!parent) return;
   GtkTreeIter row;
   gtk_tree_store_append(ui->store, &row, parent);
   char freq[32], width[32], power[32];
   g_snprintf(freq, sizeof(freq), "%" G_GUINT64_FORMAT, (guint64)p->frequency_hz);
   g_snprintf(width, sizeof(width), "%u", p->bandwidth_hz);
   g_snprintf(power, sizeof(power), "%u", p->tx_power);
   gtk_tree_store_set(ui->store, &row, P_GROUP, p->group, P_SLOT, p->slot,
                      P_NAME, p->name, P_FREQ, freq, P_MODE, p->mode,
                      P_WIDTH, width, P_POWER, power, P_NOTES, p->notes, -1);
}
static void remember_group_expansion(GtkTreeView *view, GtkTreePath *path,
                                     gpointer data) {
   (void)view;
   GHashTable *expanded = data;
   GtkTreeIter row;
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(active->tree));
   if (gtk_tree_model_get_iter(model, &row, path)) {
      gchar *group = NULL;
      gtk_tree_model_get(model, &row, P_GROUP, &group, -1);
      if (group) g_hash_table_add(expanded, group);
   }
}
static void refresh(PresetUI *ui) {
   GHashTable *expanded = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   gboolean first = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(ui->store), NULL) == 0;
   gtk_tree_view_map_expanded_rows(GTK_TREE_VIEW(ui->tree), remember_group_expansion, expanded);
   gtk_tree_store_clear(ui->store);
   g_hash_table_remove_all(ui->group_rows);
   group_append("Ungrouped", ui);
   rr_channel_group_foreach(group_append, ui);
   rr_channel_preset_foreach(row_append, ui);
   GtkTreeModel *model = GTK_TREE_MODEL(ui->store);
   GtkTreeIter row;
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &row); valid;
        valid = gtk_tree_model_iter_next(model, &row)) {
      gchar *group = NULL;
      gtk_tree_model_get(model, &row, P_GROUP, &group, -1);
      if (first || (group && g_hash_table_contains(expanded, group))) {
         GtkTreePath *path = gtk_tree_model_get_path(model, &row);
         gtk_tree_view_expand_row(GTK_TREE_VIEW(ui->tree), path, FALSE);
         gtk_tree_path_free(path);
      }
      g_free(group);
   }
   g_hash_table_destroy(expanded);
}
/* Drag only leaf memories. Dropping onto a group heading or a child
 * of that group moves the selected memory, not the group itself. */
static char memory_drag_mime[] = "application/x-rustyrig-channel-memory";
static GtkTargetEntry memory_drag_targets[] = {
   {memory_drag_mime, GTK_TARGET_SAME_WIDGET, 0}
};
static void memory_drag_end(GtkWidget *widget, GdkDragContext *context, gpointer user) {
   (void)widget; (void)context;
   PresetUI *ui = user;
   g_clear_pointer(&ui->drag_group, g_free);
}
static void memory_drag_begin(GtkWidget *widget, GdkDragContext *context, gpointer user) {
   (void)widget; (void)context;
   PresetUI *ui = user;
   g_clear_pointer(&ui->drag_group, g_free);
   GtkTreeModel *model = NULL;
   GtkTreeIter row, parent;
   if (!gtk_tree_selection_get_selected(
           gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), &model, &row) ||
       !gtk_tree_model_iter_parent(model, &parent, &row))
      return;
   gtk_tree_model_get(model, &row, P_GROUP, &ui->drag_group,
                      P_SLOT, &ui->drag_slot, -1);
}
static void memory_drag_data_get(GtkWidget *widget, GdkDragContext *context,
                                 GtkSelectionData *data, guint info, guint time,
                                 gpointer user) {
   (void)widget; (void)context; (void)info; (void)time;
   PresetUI *ui = user;
   if (!ui->drag_group) return;
   static const char payload[] = "channel-memory";
   gtk_selection_data_set(data, gtk_selection_data_get_target(data), 8,
                          (const guchar *)payload, sizeof(payload)-1);
}
static char *memory_drop_group(PresetUI *ui, gint x, gint y, GtkTreePath **highlight) {
   GtkTreePath *path = NULL;
   GtkTreeViewDropPosition position;
   if (!gtk_tree_view_get_dest_row_at_pos(GTK_TREE_VIEW(ui->tree), x, y,
                                           &path, &position))
      return NULL;
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(ui->tree));
   GtkTreeIter row, parent;
   if (!gtk_tree_model_get_iter(model, &row, path)) {
      gtk_tree_path_free(path);
      return NULL;
   }
   if (gtk_tree_model_iter_parent(model, &parent, &row)) {
      gtk_tree_path_free(path);
      path = gtk_tree_model_get_path(model, &parent);
      row = parent;
   }
   char *group = NULL;
   gtk_tree_model_get(model, &row, P_GROUP, &group, -1);
   if (!group || !*group || !ui->drag_group ||
       !g_ascii_strcasecmp(group, ui->drag_group)) {
      g_free(group);
      gtk_tree_path_free(path);
      return NULL;
   }
   if (highlight) *highlight = path;
   else gtk_tree_path_free(path);
   return group;
}
static gboolean memory_drag_motion(GtkWidget *widget, GdkDragContext *context,
                                   gint x, gint y, guint time, gpointer user) {
   (void)widget;
   PresetUI *ui = user;
   GtkTreePath *path = NULL;
   char *group = memory_drop_group(ui, x, y, &path);
   gtk_tree_view_set_drag_dest_row(GTK_TREE_VIEW(ui->tree), path,
                                   GTK_TREE_VIEW_DROP_INTO_OR_BEFORE);
   if (path) gtk_tree_path_free(path);
   gdk_drag_status(context, group ? GDK_ACTION_MOVE : 0, time);
   g_free(group);
   return TRUE;
}
static void memory_select_moved(PresetUI *ui, const char *group, unsigned slot) {
   GtkTreeModel *model = GTK_TREE_MODEL(ui->store);
   GtkTreeIter *parent = g_hash_table_lookup(ui->group_rows, group);
   if (!parent) return;
   GtkTreePath *group_path = gtk_tree_model_get_path(model, parent);
   gtk_tree_view_expand_row(GTK_TREE_VIEW(ui->tree), group_path, FALSE);
   gtk_tree_path_free(group_path);
   GtkTreeIter row;
   for (gboolean valid = gtk_tree_model_iter_children(model, &row, parent);
        valid; valid = gtk_tree_model_iter_next(model, &row)) {
      guint candidate = G_MAXUINT;
      gtk_tree_model_get(model, &row, P_SLOT, &candidate, -1);
      if (candidate != slot) continue;
      GtkTreePath *path = gtk_tree_model_get_path(model, &row);
      gtk_tree_selection_select_path(
         gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), path);
      gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(ui->tree), path,
                                   NULL, FALSE, 0., 0.);
      gtk_tree_path_free(path);
      return;
   }
}
static void memory_drag_received(GtkWidget *widget, GdkDragContext *context,
                                 gint x, gint y, GtkSelectionData *data,
                                 guint info, guint time, gpointer user) {
   (void)widget; (void)info;
   PresetUI *ui = user;
   static const char payload[] = "channel-memory";
   gboolean expected = data && gtk_selection_data_get_length(data) ==
                       sizeof(payload)-1 &&
                       !memcmp(gtk_selection_data_get_data(data),
                               payload, sizeof(payload)-1);
   char *group = expected ? memory_drop_group(ui, x, y, NULL) : NULL;
   gboolean ok = FALSE;
   if (group) {
      unsigned slot = 0;
      ok = rr_channel_preset_move(ui->drag_group, ui->drag_slot, group, &slot);
      if (ok) {
         refresh(ui);
         memory_select_moved(ui, group, slot);
         tell(ui, slot == ui->drag_slot ?
              "Memory moved to selected group." :
              "Memory moved to selected group (free slot assigned).");
      } else {
         tell(ui, "Unable to move memory; the destination may be full.");
      }
   }
   gtk_drag_finish(context, ok, FALSE, time);
   g_free(group);
}
static GtkWidget *field(GtkWidget *grid, int col, int row, const char *label) {
   GtkWidget *text = gtk_label_new(label);
   gtk_widget_set_halign(text, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), text, col, row, 1, 1);
   GtkWidget *entry = gtk_entry_new();
   gtk_widget_set_hexpand(entry, TRUE);
   gtk_grid_attach(GTK_GRID(grid), entry, col + 1, row, 1, 1);
   return entry;
}
static void select_changed(GtkTreeSelection *selection, gpointer user) {
   PresetUI *ui = user;
   GtkTreeModel *model;
   GtkTreeIter row;
   if (!gtk_tree_selection_get_selected(selection, &model, &row)) {
      return;
   }
   gchar *values[7] = {0};
   guint slot = 0;
   if (!gtk_tree_model_iter_parent(model, &(GtkTreeIter){0}, &row)) {
      gchar *group = NULL;
      gtk_tree_model_get(model, &row, P_GROUP, &group, -1);
      if (group) gtk_entry_set_text(GTK_ENTRY(ui->group), group);
      g_free(group);
      return;
   }
   gtk_tree_model_get(model, &row, P_GROUP, &values[0], P_SLOT, &slot, P_NAME, &values[1], P_FREQ, &values[2], P_MODE, &values[3], P_WIDTH, &values[4], P_POWER,
                      &values[5], P_NOTES, &values[6], -1);
   GtkWidget *entries[] = {ui->group, ui->name, ui->freq, ui->mode, ui->width, ui->power, ui->notes};
   for (guint i = 0; i < G_N_ELEMENTS(entries); i++) {
      gtk_entry_set_text(GTK_ENTRY(entries[i]), values[i] ? values[i] : "");
      g_free(values[i]);
   }
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(ui->slot), (double)slot);
}
static gboolean number(const char *text, guint64 max, guint64 *out) {
   if (!text || !*text || *text == '-' || *text == '+') {
      return FALSE;
   }
   char *end = NULL;
   guint64 value = g_ascii_strtoull(text, &end, 10);
   if (end == text || !end || *end || value > max) {
      return FALSE;
   }
   *out = value;
   return TRUE;
}
static gboolean read_form(PresetUI *ui, rr_channel_preset_t *p) {
   memset(p, 0, sizeof(*p));
   g_strlcpy(p->group, gtk_entry_get_text(GTK_ENTRY(ui->group)), sizeof(p->group));
   p->slot = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ui->slot));
   g_strlcpy(p->name, gtk_entry_get_text(GTK_ENTRY(ui->name)), sizeof(p->name));
   g_strlcpy(p->mode, gtk_entry_get_text(GTK_ENTRY(ui->mode)), sizeof(p->mode));
   g_strlcpy(p->notes, gtk_entry_get_text(GTK_ENTRY(ui->notes)), sizeof(p->notes));
   guint64 freq, width = 0, power = 0;
   if (!number(gtk_entry_get_text(GTK_ENTRY(ui->freq)), 99999999999ULL, &freq) || !number(gtk_entry_get_text(GTK_ENTRY(ui->width)), 10000000, &width) ||
       !number(gtk_entry_get_text(GTK_ENTRY(ui->power)), 10000, &power)) {
      return FALSE;
   }
   p->frequency_hz = freq;
   p->bandwidth_hz = (unsigned)width;
   p->tx_power = (unsigned)power;
   return rr_channel_preset_valid(p);
}
static void save_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   rr_channel_preset_t p;
   if (!read_form(ui, &p)) {
      tell(ui, "Invalid preset: check group/name/mode, frequency Hz and bandwidth.");
      return;
   }
   if (rr_channel_preset_save(&p)) {
      refresh(ui);
      tell(ui, "Preset saved.");
   } else {
      tell(ui, "Unable to save preset.");
   }
}
static void delete_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   const char *group = gtk_entry_get_text(GTK_ENTRY(ui->group));
   unsigned slot = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ui->slot));
   if (rr_channel_preset_delete(group, slot)) {
      refresh(ui);
      tell(ui, "Preset deleted.");
   } else {
      tell(ui, "Unable to delete preset.");
   }
}
typedef struct {
   const char *group;
   gboolean used[100000];
} ChannelSlots;
static void mark_channel_slot(const rr_channel_preset_t *preset, void *user) {
   ChannelSlots *slots = user;
   if (!g_ascii_strcasecmp(slots->group, preset->group) && preset->slot < G_N_ELEMENTS(slots->used))
      slots->used[preset->slot] = TRUE;
}
/* Group management uses the same tree selection and plain-text prompts as
 * the other RustyRig group editors. Database operations are transactional. */
static gchar *group_prompt(PresetUI *ui, const char *title, const char *original) {
   GtkWidget *dialog = gtk_dialog_new_with_buttons(title, GTK_WINDOW(ui->window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
            GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 63);
   gtk_entry_set_text(GTK_ENTRY(entry), original ? original : "");
   gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                      entry, FALSE, FALSE, 0);
   gtk_widget_show_all(gtk_dialog_get_content_area(GTK_DIALOG(dialog)));
   gtk_widget_grab_focus(entry);
   gchar *result = NULL;
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *value = gtk_entry_get_text(GTK_ENTRY(entry));
      if (rrui_group_name_valid(value, 64))
         result = g_strdup(value);
      else
         tell(ui, "Group name must be 1–63 bytes, without surrounding whitespace or control characters.");
   }
   gtk_widget_destroy(dialog);
   return result;
}
static void group_create_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   gchar *name = group_prompt(ui, "New Channel Memory Group", "");
   if (!name) return;
   if (rr_channel_group_create(name)) {
      refresh(ui);
      gtk_entry_set_text(GTK_ENTRY(ui->group), name);
      tell(ui, "Group created.");
   } else tell(ui, "Unable to create group (check for an existing name).");
   g_free(name);
}
static void group_rename_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   gchar *old_name = g_strdup(gtk_entry_get_text(GTK_ENTRY(ui->group)));
   if (!*old_name || !g_ascii_strcasecmp(old_name, "Ungrouped")) {
      tell(ui, "Ungrouped is a permanent group and cannot be renamed.");
      g_free(old_name);
      return;
   }
   gchar *new_name = group_prompt(ui, "Rename Channel Memory Group", old_name);
   if (new_name) {
      if (rr_channel_group_rename(old_name, new_name)) {
         refresh(ui);
         gtk_entry_set_text(GTK_ENTRY(ui->group), new_name);
         tell(ui, "Group renamed, including its memories.");
      } else tell(ui, "Unable to rename group (new name may already exist).");
      g_free(new_name);
   }
   g_free(old_name);
}
static void group_delete_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   gchar *name = g_strdup(gtk_entry_get_text(GTK_ENTRY(ui->group)));
   if (!*name || !g_ascii_strcasecmp(name, "Ungrouped")) {
      tell(ui, "Ungrouped is permanent and cannot be deleted.");
      g_free(name);
      return;
   }
   GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(ui->window),
         GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING,
         GTK_BUTTONS_NONE, "Delete group '%s' and move its memories to Ungrouped?", name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
         "Memories are preserved. If an Ungrouped slot is occupied, another free slot is assigned.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL,
                          "_Delete Group", GTK_RESPONSE_ACCEPT, NULL);
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dialog);
   if (confirmed) {
      if (rr_channel_group_delete(name)) {
         refresh(ui);
         gtk_entry_set_text(GTK_ENTRY(ui->group), "");
         tell(ui, "Group deleted; its memories were moved to Ungrouped.");
      } else tell(ui, "Unable to delete group.");
   }
   g_free(name);
}
static gboolean group_tree_context(GtkWidget *tree, GdkEventButton *event, gpointer user) {
   if (!event || event->button != GDK_BUTTON_SECONDARY ||
       event->type != GDK_BUTTON_PRESS) return FALSE;
   PresetUI *ui = user;
   GtkTreePath *path = NULL;
   if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(tree), (gint)event->x,
                                      (gint)event->y, &path, NULL, NULL, NULL))
      return FALSE;
   GtkTreeIter row, parent;
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
   if (!gtk_tree_model_get_iter(model, &row, path)) {
      gtk_tree_path_free(path);
      return FALSE;
   }
   gboolean group_row = !gtk_tree_model_iter_parent(model, &parent, &row);
   gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(tree)), path);
   gtk_tree_path_free(path);
   if (!group_row) return FALSE;
   GtkWidget *menu = gtk_menu_new();
   const struct { const char *label; GCallback callback; } actions[] = {
      {"New Group", G_CALLBACK(group_create_clicked)},
      {"Rename Group", G_CALLBACK(group_rename_clicked)},
      {"Delete Group", G_CALLBACK(group_delete_clicked)}
   };
   for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
      GtkWidget *item = gtk_menu_item_new_with_label(actions[i].label);
      g_signal_connect(item, "activate", actions[i].callback, ui);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}
static void copy_from_vfo_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   /* Read the core-owned VFO through a GTK-domain snapshot, not its dict. */
   const rrclient_vfo_snapshot_t *v = &memory_vfo_snapshot;
   if (!memory_vfo_known || !v->available || !v->has_mode || v->freq <= 0 ||
       !v->mode[0]) {
      tell(ui, "No current VFO snapshot available; select a receiver first.");
      return;
   }
   guint64 frequency = (guint64)v->freq;
   const char *mode = v->mode;
   const char *existing_group = gtk_entry_get_text(GTK_ENTRY(ui->group));
   char *group = g_strdup(existing_group && *existing_group ? existing_group : "USER");
   ChannelSlots *slots = g_new0(ChannelSlots, 1);
   slots->group = group;
   rr_channel_preset_foreach(mark_channel_slot, slots);
   unsigned slot = 0;
   while (slot < G_N_ELEMENTS(slots->used) && slots->used[slot]) slot++;
   g_free(slots);
   if (slot == 100000) {
      tell(ui, "No free channel slots in this group.");
      g_free(group);
      return;
   }
   /* This is an unsaved new memory, not an update to the selected row. */
   gtk_tree_selection_unselect_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)));
   gtk_entry_set_text(GTK_ENTRY(ui->group), group);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(ui->slot), slot);
   char value[64];
   g_snprintf(value, sizeof(value), "%" G_GUINT64_FORMAT, frequency);
   gtk_entry_set_text(GTK_ENTRY(ui->freq), value);
   gtk_entry_set_text(GTK_ENTRY(ui->mode), mode);
   /* Copy an observed numeric Hz width, if supported. cat.state.power
    * can be signal strength, not TX power, so keep TX power at zero. */
   guint width_hz = v->width > 0 && v->width <= 10000000 ? (guint)v->width : 0;
   g_snprintf(value, sizeof(value), "%u", width_hz);
   gtk_entry_set_text(GTK_ENTRY(ui->width), value);
   gtk_entry_set_text(GTK_ENTRY(ui->power), "0");
   gtk_entry_set_text(GTK_ENTRY(ui->notes), "");
   g_snprintf(value, sizeof(value), "%" G_GUINT64_FORMAT " Hz %s", frequency, mode);
   gtk_entry_set_text(GTK_ENTRY(ui->name), value);
   gtk_widget_grab_focus(ui->name);
   gtk_editable_select_region(GTK_EDITABLE(ui->name), 0, -1);
   tell(ui, "Copied active VFO into a new unsaved memory. Edit its name and click Save.");
   g_free(group);
}
static void use_current_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   const char *room = gtk_chat_controls_room();
   if (room && *room) {
      gtk_entry_set_text(GTK_ENTRY(ui->room), room);
   }
   refresh_servers(ui);
   const char *server = rrclient_selected_server();
   GtkTreeModel *model = gtk_combo_box_get_model(GTK_COMBO_BOX(ui->server));
   GtkTreeIter row;
   int index = 0;
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &row); valid; valid = gtk_tree_model_iter_next(model, &row), index++) {
      gchar *name = NULL;
      gtk_tree_model_get(model, &row, 0, &name, -1);
      if (server && !g_strcmp0(name, server)) {
         gtk_combo_box_set_active(GTK_COMBO_BOX(ui->server), index);
      }
      g_free(name);
   }
   char vfo = vfo_state_get_active();
   gtk_combo_box_set_active(GTK_COMBO_BOX(ui->vfo), vfo == 'B' ? 1 : 0);
   tell(ui, "Using current receiver controls as the target.");
}
static void apply_clicked(GtkButton *button, gpointer user) {
   (void)button;
   PresetUI *ui = user;
   rr_channel_preset_t p;
   if (!read_form(ui, &p)) {
      tell(ui, "Correct the preset fields before applying.");
      return;
   }
   const char *room = gtk_entry_get_text(GTK_ENTRY(ui->room));
   const char *vfo = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(ui->vfo));
   const char *profile = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(ui->server));
   if (rr_channel_preset_request_apply(&p, profile, room, vfo)) {
      tell(ui, "Tuning requested for target receiver (TX power unchanged).");
   } else {
      tell(ui, "Unable to tune selected receiver; verify room and connection.");
   }
   g_free((char *)profile);
   g_free((char *)vfo);
}
static void import_export(GtkButton *button, gpointer user) {
   PresetUI *ui = user;
   gboolean importing = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "import"));
   GtkWidget *chooser = gtk_file_chooser_dialog_new(importing ? "Import channel presets" : "Export channel presets", GTK_WINDOW(ui->window),
                                                    importing ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL,
                                                    importing ? "_Import" : "_Export", GTK_RESPONSE_ACCEPT, NULL);
   if (!importing) {
      gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), "radio.channels.json");
   }
   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
      bool replace = false, proceed = true;
      if (importing) {
         GtkWidget *choice = gtk_dialog_new_with_buttons("Import channel memories", GTK_WINDOW(ui->window),
                                                         GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL,
                                                         "_Import", GTK_RESPONSE_ACCEPT, NULL);
         GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(choice));
         GtkWidget *description = gtk_label_new("Import new memories into the SQLite library. Existing group/slot memories are preserved unless you choose to replace them.");
         gtk_label_set_line_wrap(GTK_LABEL(description), TRUE);
         gtk_box_pack_start(GTK_BOX(content), description, FALSE, FALSE, 8);
         GtkWidget *checkbox = gtk_check_button_new_with_label("Replace existing memories (matching group and slot)");
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(checkbox), FALSE);
         gtk_box_pack_start(GTK_BOX(content), checkbox, FALSE, FALSE, 8);
         gtk_widget_show_all(content);
         proceed = gtk_dialog_run(GTK_DIALOG(choice)) == GTK_RESPONSE_ACCEPT;
         replace = proceed && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(checkbox));
         gtk_widget_destroy(choice);
      }
      if (proceed) {
         char *error = NULL;
         bool ok = importing ? rr_channel_preset_import(filename, replace, &error) : rr_channel_preset_export(filename, &error);
         if (ok) {
            refresh(ui);
            tell(ui, importing ? "Channels imported." : "Channels exported.");
         } else {
            tell(ui, error ? error : "File operation failed.");
         }
         g_free(error);
      }
      g_free(filename);
   }
   gtk_widget_destroy(chooser);
}
static void destroyed(GtkWidget *widget, gpointer user) {
   (void)widget;
   PresetUI *ui = user;
   if (memory_vfo_token) event_off_token(memory_vfo_token);
   memory_vfo_token = 0;
   memory_vfo_known = FALSE;
   g_clear_pointer(&ui->drag_group, g_free);
   g_hash_table_destroy(ui->group_rows);
   g_object_unref(ui->store);
   if (active == ui) {
      active = NULL;
   }
   g_free(ui);
}
static GtkWidget *action(GtkWidget *row, const char *name, GCallback callback, PresetUI *ui) {
   GtkWidget *button = gtk_button_new_with_label(name);
   g_signal_connect(button, "clicked", callback, ui);
   gtk_box_pack_start(GTK_BOX(row), button, FALSE, FALSE, 0);
   return button;
}
void gtk_channel_presets_show(void) {
   if (active) {
      refresh_servers(active);
      rr_floating_panel_present(active->panel);
      /* An explicit launcher click requests a floating editor, not a dock. */
      rr_floating_panel_move_named("channel-memories", "T", -1, -1);
      return;
   }
   extern GtkWidget *main_window, *main_notebook;
   GtkWidget *root = main_window && GTK_IS_BIN(main_window) ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   /* Main window layouts may wrap the notebook/overlay with additional
    * containers; locate the actual overlay instead of silently failing. */
   if (!GTK_IS_OVERLAY(root) && GTK_IS_NOTEBOOK(main_notebook)) {
      GtkWidget *walk = GTK_WIDGET(main_notebook);
      while (walk && !GTK_IS_OVERLAY(walk)) walk = gtk_widget_get_parent(walk);
      if (GTK_IS_OVERLAY(walk)) root = walk;
   }
   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      g_warning("Channel Memories cannot open: main overlay or notebook is unavailable (overlay=%p notebook=%p)",
                (void *)root, (void *)main_notebook);
      return;
   }
   PresetUI *ui = g_new0(PresetUI, 1);
   ui->window = main_window;
   ui->panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "channel-memories", "Channel Memories");
   if (!ui->panel) {
      g_warning("Channel Memories panel construction failed");
      g_free(ui);
      return;
   }
   active = ui;
   rr_floating_panel_default_pinned(ui->panel, TRUE);
   rr_floating_panel_set_default_dimensions(ui->panel, 980, 650);
   /* A persisted shrinkwrap flag can otherwise suppress the resize grips
    * despite the table/editor being explicitly user-resizable. */
   rr_floating_panel_set_resizable(ui->panel, TRUE);
   rr_floating_panel_enable_maximize(ui->panel, TRUE);
   g_signal_connect(rr_floating_panel_widget(ui->panel), "destroy", G_CALLBACK(destroyed), ui);
   GtkWidget *main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(main), 6);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(ui->panel)), main, TRUE, TRUE, 0);
   ui->group_rows = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   ui->store =
      gtk_tree_store_new(P_COUNT, G_TYPE_STRING, G_TYPE_UINT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
   ui->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui->store));
   rr_gtk_tree_style(ui->tree);
   const char *labels[] = {"Group", "#", "Name", "Frequency (Hz)", "Mode", "Width (Hz)", "TX power", "Notes"};
   for (int col = 0; col < P_COUNT; col++) {
      GtkCellRenderer *cell = gtk_cell_renderer_text_new();
      GtkTreeViewColumn *column = col == P_SLOT
            ? gtk_tree_view_column_new_with_attributes(labels[col], cell, NULL)
            : gtk_tree_view_column_new_with_attributes(labels[col], cell, "text", col, NULL);
      gtk_tree_view_column_set_cell_data_func(column, cell,
            col == P_SLOT ? memory_slot_cell : rr_gtk_tree_stripe_cell,
            ui->tree, NULL);
      gtk_tree_view_column_set_resizable(column, TRUE);
      /* Slot numbers remain in the model/editor, but not in the list. */
      if (col == P_SLOT) gtk_tree_view_column_set_visible(column, FALSE);
      if (col == P_NAME) {
         gtk_tree_view_column_set_expand(column, TRUE);
      }
      gtk_tree_view_append_column(GTK_TREE_VIEW(ui->tree), column);
   }
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_container_add(GTK_CONTAINER(scroll), ui->tree);
   gtk_box_pack_start(GTK_BOX(main), scroll, TRUE, TRUE, 0);
   g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), "changed", G_CALLBACK(select_changed), ui);
   g_signal_connect(ui->tree, "button-press-event", G_CALLBACK(group_tree_context), ui);
   gtk_drag_source_set(ui->tree, GDK_BUTTON1_MASK,
                       memory_drag_targets, G_N_ELEMENTS(memory_drag_targets),
                       GDK_ACTION_MOVE);
   gtk_drag_dest_set(ui->tree, GTK_DEST_DEFAULT_DROP,
                     memory_drag_targets, G_N_ELEMENTS(memory_drag_targets),
                     GDK_ACTION_MOVE);
   g_signal_connect(ui->tree, "drag-begin", G_CALLBACK(memory_drag_begin), ui);
   g_signal_connect(ui->tree, "drag-end", G_CALLBACK(memory_drag_end), ui);
   g_signal_connect(ui->tree, "drag-data-get", G_CALLBACK(memory_drag_data_get), ui);
   g_signal_connect(ui->tree, "drag-motion", G_CALLBACK(memory_drag_motion), ui);
   g_signal_connect(ui->tree, "drag-data-received", G_CALLBACK(memory_drag_received), ui);
   GtkWidget *fields = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(fields), 4);
   gtk_grid_set_column_spacing(GTK_GRID(fields), 8);
   ui->group = field(fields, 0, 0, "Group");
   ui->name = field(fields, 2, 0, "Name");
   gtk_grid_attach(GTK_GRID(fields), gtk_label_new("Slot"), 0, 1, 1, 1);
   ui->slot = gtk_spin_button_new_with_range(0, 99999, 1);
   gtk_grid_attach(GTK_GRID(fields), ui->slot, 1, 1, 1, 1);
   ui->freq = field(fields, 2, 1, "Frequency (Hz)");
   ui->mode = field(fields, 0, 2, "Mode");
   ui->width = field(fields, 2, 2, "Width (Hz)");
   ui->power = field(fields, 0, 3, "TX power (metadata)");
   ui->notes = field(fields, 2, 3, "Notes");
   gtk_entry_set_text(GTK_ENTRY(ui->width), "0");
   gtk_entry_set_text(GTK_ENTRY(ui->power), "0");
   gtk_box_pack_start(GTK_BOX(main), fields, FALSE, FALSE, 0);
   GtkWidget *target = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(target), gtk_label_new("Server:"), FALSE, FALSE, 0);
   ui->server = gtk_combo_box_text_new();
   refresh_servers(ui);
   gtk_widget_set_tooltip_text(ui->server, "Choose a connected server; local SDR ignores server selection");
   gtk_box_pack_start(GTK_BOX(target), ui->server, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(target), gtk_label_new("Apply to room:"), FALSE, FALSE, 0);
   ui->room = gtk_entry_new();
   const char *room = gtk_chat_controls_room();
   gtk_entry_set_text(GTK_ENTRY(ui->room), room ? room : "");
   gtk_entry_set_placeholder_text(GTK_ENTRY(ui->room), "#room-rig0 or #sdr-* / &local-sdr");
   gtk_widget_set_tooltip_text(ui->room, "Target room on current connected server; never stored in memory");
   gtk_box_pack_start(GTK_BOX(target), ui->room, TRUE, TRUE, 0);
   ui->vfo = gtk_combo_box_text_new();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui->vfo), "A");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui->vfo), "B");
   gtk_combo_box_set_active(GTK_COMBO_BOX(ui->vfo), 0);
   gtk_box_pack_start(GTK_BOX(target), ui->vfo, FALSE, FALSE, 0);
   GtkWidget *current = gtk_button_new_with_label("Use Current Receiver");
   g_signal_connect(current, "clicked", G_CALLBACK(use_current_clicked), ui);
   gtk_box_pack_start(GTK_BOX(target), current, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(main), target, FALSE, FALSE, 0);
   GtkWidget *groups_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   action(groups_buttons, "New Group", G_CALLBACK(group_create_clicked), ui);
   action(groups_buttons, "Rename Group", G_CALLBACK(group_rename_clicked), ui);
   action(groups_buttons, "Delete Group", G_CALLBACK(group_delete_clicked), ui);
   gtk_box_pack_start(GTK_BOX(main), groups_buttons, FALSE, FALSE, 0);
   GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   action(buttons, "Copy from VFO", G_CALLBACK(copy_from_vfo_clicked), ui);
   action(buttons, "Save", G_CALLBACK(save_clicked), ui);
   action(buttons, "Delete", G_CALLBACK(delete_clicked), ui);
   GtkWidget *import = action(buttons, "Import JSON", G_CALLBACK(import_export), ui);
   GtkWidget *export = action(buttons, "Export JSON", G_CALLBACK(import_export), ui);
   g_object_set_data(G_OBJECT(import), "import", GINT_TO_POINTER(1));
   g_object_set_data(G_OBJECT(export), "import", GINT_TO_POINTER(0));
   action(buttons, "Apply to receiver", G_CALLBACK(apply_clicked), ui);
   gtk_box_pack_start(GTK_BOX(main), buttons, FALSE, FALSE, 0);
   ui->status = gtk_label_new("Select a memory or enter a new group and slot. Applying never changes TX power.");
   rr_gtk_status_watch(ui->status,"gtk.channel-presets",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(ui->status), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(ui->status), TRUE);
   gtk_box_pack_start(GTK_BOX(main), ui->status, FALSE, FALSE, 0);
   refresh(ui);
   rr_floating_panel_present(ui->panel);
   /* Ignore an old saved top/side dock on an explicit editor launch. */
   rr_floating_panel_move_named("channel-memories", "T", -1, -1);
   /* Subscribe only after the panel is fully constructed and visible.
    * Failure to subscribe must not prevent normal memory editing. */
   memory_vfo_known = FALSE;
   memory_vfo_token = event_on_message_domain_token(RRCLIENT_VFO_SNAPSHOT_EVENT,
                                                     memory_vfo_received, NULL, "gtk");
   if (!memory_vfo_token)
      g_warning("Channel Memories opened without VFO snapshot subscription");
}
