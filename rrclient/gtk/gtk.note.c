// SPDX-License-Identifier: GPL-2.0-only
#include "gtk.note.h"
#include "gtk.floating-panel.h"
#include <rrclient/database.h>
#include <gtk/gtk.h>
#include <string.h>

extern GtkWidget *main_window, *main_notebook;
typedef struct {
   char *name, *key, *id;
   RRFloatPanel *panel;
   GtkTextBuffer *buffer;
   gboolean syncing;
} note_view;
static GHashTable *notes;
static guint timer;
static void note_free(gpointer data) {
   note_view *n = data;
   if (n->panel) {
      rr_floating_panel_destroy(n->panel);
   }
   g_free(n->name);
   g_free(n->key);
   g_free(n->id);
   g_free(n);
}
static void note_changed(GtkTextBuffer *buffer, gpointer data) {
   note_view *n = data;
   if (n->syncing) {
      return;
   }
   GtkTextIter start, end;
   gtk_text_buffer_get_bounds(buffer, &start, &end);
   char *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
   rrclient_database_setting_set(n->key, text);
   g_free(text);
}
static gboolean note_paper(GtkWidget *widget, cairo_t *cr, gpointer unused) {
   (void)unused;
   double w = gtk_widget_get_allocated_width(widget) - 5.;
   double h = gtk_widget_get_allocated_height(widget) - 6.;
   if (w < 20 || h < 20) {
      return FALSE;
   }
   cairo_set_source_rgba(cr, 0, 0, 0, .23);
   cairo_rectangle(cr, 4, 5, w, h);
   cairo_fill(cr);
   cairo_move_to(cr, 0, 0);
   cairo_line_to(cr, w - 17, 0);
   cairo_line_to(cr, w, 17);
   cairo_line_to(cr, w, h);
   cairo_line_to(cr, 0, h);
   cairo_close_path(cr);
   cairo_set_source_rgb(cr, 1., 236. / 255., 153. / 255.);
   cairo_fill_preserve(cr);
   cairo_set_source_rgba(cr, .31, .27, .16, .52);
   cairo_set_line_width(cr, 1.1);
   cairo_stroke(cr);
   cairo_move_to(cr, w - 17, 0);
   cairo_line_to(cr, w - 17, 17);
   cairo_line_to(cr, w, 17);
   cairo_close_path(cr);
   cairo_set_source_rgb(cr, .88, 236. / 255. * .88, 153. / 255. * .84);
   cairo_fill_preserve(cr);
   cairo_set_source_rgba(cr, .38, .32, .20, .45);
   cairo_stroke(cr);
   return FALSE;
}
static note_view *note_create(const char *name, const char *key, const char *text) {
   GtkWidget *overlay = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   if (!GTK_IS_OVERLAY(overlay) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return NULL;
   }
   note_view *n = g_new0(note_view, 1);
   n->name = g_strdup(name);
   n->key = g_strdup(key);
   n->id = g_strdup_printf("note.%s", name);
   n->panel = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(main_notebook), n->id, name);
   if (!n->panel) {
      note_free(n);
      return NULL;
   }
   rr_floating_panel_set_initial_centered(n->panel, TRUE);
   rr_floating_panel_set_default_dimensions(n->panel, 220, 160);
   rr_floating_panel_set_resizable(n->panel, TRUE);
   rr_floating_panel_set_closable(n->panel, TRUE);
   GtkWidget *paper = gtk_overlay_new();
   GtkWidget *canvas = gtk_drawing_area_new();
   gtk_container_add(GTK_CONTAINER(paper), canvas);
   g_signal_connect(canvas, "draw", G_CALLBACK(note_paper), NULL);
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_widget_set_margin_start(box, 12);
   gtk_widget_set_margin_end(box, 17);
   gtk_widget_set_margin_top(box, 9);
   gtk_widget_set_margin_bottom(box, 12);
   gtk_overlay_add_overlay(GTK_OVERLAY(paper), box);
   GtkWidget *title = gtk_label_new(name);
   gtk_label_set_xalign(GTK_LABEL(title), 0.);
   gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
   PangoAttrList *attrs = pango_attr_list_new();
   pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
   pango_attr_list_insert(attrs, pango_attr_scale_new(1.3));
   pango_attr_list_insert(attrs, pango_attr_foreground_new(0x2727, 0x2121, 0x1c1c));
   gtk_label_set_attributes(GTK_LABEL(title), attrs);
   pango_attr_list_unref(attrs);
   gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
   GtkWidget *view = gtk_text_view_new();
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
   gtk_container_add(GTK_CONTAINER(scroll), view);
   GtkCssProvider *css = gtk_css_provider_new();
   gtk_css_provider_load_from_data(css, "textview, textview text {background-color: #ffec99; color: #27211c; font: 11pt Sans;}", -1, NULL);
   gtk_style_context_add_provider(gtk_widget_get_style_context(view), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_unref(css);
   n->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
   gtk_text_buffer_set_text(n->buffer, text, -1);
   g_signal_connect(n->buffer, "changed", G_CALLBACK(note_changed), n);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(n->panel)), paper, TRUE, TRUE, 0);
   gtk_widget_show_all(paper);
   rr_floating_panel_present(n->panel);
   return n;
}
static void collect(const char *key, const char *value, void *user) {
   GHashTable *snapshot = user;
   g_hash_table_insert(snapshot, g_strdup(key), g_strdup(value));
}
static gboolean note_sync(gpointer unused) {
   (void)unused;
   GHashTable *snapshot = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   rrclient_database_setting_foreach_prefix("ui.note.text.", collect, snapshot);
   GHashTableIter it;
   gpointer key, value;
   g_hash_table_iter_init(&it, notes);
   while (g_hash_table_iter_next(&it, &key, &value)) {
      note_view *n = value;
      if (!g_hash_table_contains(snapshot, n->key)) {
         g_hash_table_iter_remove(&it);
      }
   }
   g_hash_table_iter_init(&it, snapshot);
   while (g_hash_table_iter_next(&it, &key, &value)) {
      const char *name = (const char *)key + strlen("ui.note.text.");
      if (!*name) {
         continue;
      }
      note_view *n = g_hash_table_lookup(notes, name);
      if (!n) {
         n = note_create(name, key, value);
         if (n) {
            g_hash_table_insert(notes, g_strdup(name), n);
         }
         continue;
      }
      GtkTextIter start, end;
      gtk_text_buffer_get_bounds(n->buffer, &start, &end);
      char *current = gtk_text_buffer_get_text(n->buffer, &start, &end, FALSE);
      if (strcmp(current, value)) {
         n->syncing = TRUE;
         gtk_text_buffer_set_text(n->buffer, value, -1);
         n->syncing = FALSE;
      }
      g_free(current);
   }
   g_hash_table_unref(snapshot);
   return G_SOURCE_CONTINUE;
}
void gtk_notes_start(void) {
   if (timer) {
      return;
   }
   notes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, note_free);
   timer = g_timeout_add(250, note_sync, NULL);
}
void gtk_notes_stop(void) {
   if (timer) {
      g_source_remove(timer);
      timer = 0;
   }
   g_clear_pointer(&notes, g_hash_table_unref);
}
void gtk_note_new_dialog(void) {
   GtkWidget *dialog = gtk_dialog_new_with_buttons("New sticky note", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Create", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Note name");
   gtk_entry_set_max_length(GTK_ENTRY(entry), 63);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry, TRUE, TRUE, 8);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *name = gtk_entry_get_text(GTK_ENTRY(entry));
      if (*name && g_utf8_validate(name, -1, NULL) && !strpbrk(name, "\r\n\t")) {
         char *key = g_strdup_printf("ui.note.text.%s", name);
         char *old = rrclient_database_setting_get(key);
         if (!old) {
            rrclient_database_setting_set(key, "");
         } else {
            char *id = g_strdup_printf("note.%s", name);
            rr_floating_panel_set_visible_named(id, TRUE);
            g_free(id);
         }
         g_free(old);
         g_free(key);
      }
   }
   gtk_widget_destroy(dialog);
}
