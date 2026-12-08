// SPDX-License-Identifier: GPL-2.0-only
/* Configurable, persistent colored soundboard pads. GTK never decodes audio:
 * one core-domain request plays a file into the board's PCM source. */
#include "gtk.soundboard.h"
#include "gtk.toolbar-icons.h"
#include "gtk.floating-panel.h"
#include "gtk.core.h"
#include <rrclient/soundboard.h>
#include <rrclient/database.h>
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <gio/gio.h>
#ifdef RR_HAVE_GSTREAMER
#include <gst/pbutils/pbutils.h>
#endif

typedef struct {
   unsigned board, columns, rows;
   GtkWidget *root, *grid, *columns_spin, *rows_spin, *voices_spin, *route, *selected_label;
   guint hold_timer;
   GtkWidget *held_button;
   gboolean hold_active, suppress_click;
   RRFloatPanel *floating;
} gtk_soundboard_t;
static RRFloatPanel *open_boards[RR_SOUNDBOARD_MAX];
static gtk_soundboard_t *board_ui[RR_SOUNDBOARD_MAX];
extern GtkWidget *main_window, *main_notebook;

static char *board_setting(unsigned board, const char *field) {
   char key[112];
   g_snprintf(key, sizeof(key), "audio.soundboard.%u.%s", board, field);
   return rrclient_database_setting_get(key);
}
static gboolean board_is_enabled(unsigned board) {
   char *value = board_setting(board, "enabled");
   gboolean enabled = value && !g_ascii_strcasecmp(value, "true");
   g_free(value);
   return enabled;
}
static void board_request_simple(unsigned board, char action, unsigned pad) {
   rr_soundboard_request_t req = {.board = (uint8_t)board, .action = action, .pad = (uint8_t)pad};
   rr_soundboard_request(&req);
}
static void board_widget_destroy(gpointer data) {
   gtk_soundboard_t *panel = data;
   if (!panel) {
      return;
   }
   if (panel->hold_timer) {
      g_source_remove(panel->hold_timer);
   }
   if (panel->hold_active && panel->held_button) {
      unsigned pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(panel->held_button), "rr-pad"));
      if (pad) board_request_simple(panel->board, 'Q', pad);
   }
   if (panel->board && panel->board <= RR_SOUNDBOARD_MAX) {
      if (board_ui[panel->board - 1] == panel) {
         board_ui[panel->board - 1] = NULL;
         /* The enclosing floating panel may be destroyed when the main
          * window is rebuilt. Never retain a dangling pointer. */
         open_boards[panel->board - 1] = NULL;
      }
   }
   g_free(panel);
}
static void board_color(GtkWidget *button, unsigned board, unsigned index) {
   /* Golden-angle progression gives each pad a distinct default hue.
    * Users can override any pad individually; colors persist in client.db. */
   double hue = fmod((double)index * 137.508, 360.) / 60.;
   double chroma = .38, x = chroma * (1. - fabs(fmod(hue, 2.) - 1.)), m = .27;
   double r = 0., g = 0., b = 0.;
   switch ((unsigned)hue) {
      case 0:
         r = chroma;
         g = x;
         break;
      case 1:
         r = x;
         g = chroma;
         break;
      case 2:
         g = chroma;
         b = x;
         break;
      case 3:
         g = x;
         b = chroma;
         break;
      case 4:
         r = x;
         b = chroma;
         break;
      default:
         r = chroma;
         b = x;
         break;
   }
   unsigned red = (unsigned)round((r + m) * 255.);
   unsigned green = (unsigned)round((g + m) * 255.);
   unsigned blue = (unsigned)round((b + m) * 255.);
   char field[48];
   g_snprintf(field, sizeof(field), "pad.%u.color", index + 1);
   char *saved = board_setting(board, field);
   unsigned sr = 0, sg = 0, sb = 0;
   char extra = 0;
   if (saved && sscanf(saved, "#%02x%02x%02x%c", &sr, &sg, &sb, &extra) == 3 && strlen(saved) == 7 && sr <= 255 && sg <= 255 && sb <= 255) {
      red = sr;
      green = sg;
      blue = sb;
   }
   g_free(saved);
   char css[420];
   g_snprintf(css, sizeof(css),
              "button.rr-sound-pad {background-image:none;"
              "background-color:rgb(%u,%u,%u);color:#fff;font-weight:bold;"
              "border:1px solid rgba(255,255,255,.35);"
              "min-height:28px;min-width:28px;}"
              "button.rr-sound-pad:hover {background-image:none;"
              "background-color:rgb(%u,%u,%u);}"
              "button.rr-sound-pad:focus {outline:2px solid white;}",
              red, green, blue, red, green, blue);
   GtkStyleContext *context = gtk_widget_get_style_context(button);
   GtkCssProvider *old = g_object_get_data(G_OBJECT(button), "rr-pad-css");
   if (old) {
      gtk_style_context_remove_provider(context, GTK_STYLE_PROVIDER(old));
      g_object_set_data(G_OBJECT(button), "rr-pad-css", NULL);
   }
   GtkCssProvider *provider = gtk_css_provider_new();
   gtk_css_provider_load_from_data(provider, css, -1, NULL);
   gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   gtk_style_context_add_class(context, "rr-sound-pad");
   g_object_set_data_full(G_OBJECT(button), "rr-pad-css", provider, g_object_unref);
}
static void board_choose_color(gtk_soundboard_t *panel, GtkWidget *button, unsigned pad) {
   GtkWidget *top = gtk_widget_get_toplevel(panel->root);
   GtkWidget *dialog = gtk_color_chooser_dialog_new("Soundboard pad color", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL);
   char field[48];
   g_snprintf(field, sizeof(field), "pad.%u.color", pad);
   char *stored = board_setting(panel->board, field);
   GdkRGBA initial = {.red = .35, .green = .42, .blue = .65, .alpha = 1.};
   if (stored) {
      gdk_rgba_parse(&initial, stored);
   }
   gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &initial);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
      GdkRGBA choice;
      gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &choice);
      char value[16];
      g_snprintf(value, sizeof(value), "#%02x%02x%02x", (unsigned)CLAMP(lround(choice.red * 255.), 0, 255),
                 (unsigned)CLAMP(lround(choice.green * 255.), 0, 255), (unsigned)CLAMP(lround(choice.blue * 255.), 0, 255));
      char key[112];
      g_snprintf(key, sizeof(key), "audio.soundboard.%u.%s", panel->board, field);
      rrclient_database_setting_set(key, value);
      board_color(button, panel->board, pad - 1);
   }
   g_free(stored);
   gtk_widget_destroy(dialog);
}
/* Keep the pad face numeric at every zoom factor. Filenames belong in
 * tooltips and the searchable settings library, not on the pad itself. */
static char *board_pad_label(unsigned pad, const char *path) {
   (void)path;
   return g_strdup_printf("%u", pad);
}
/* The board owns a small searchable list of imported audio files. Import
 * can add many files; each pad still stores exactly one absolute filename. */
static gboolean board_audio_path(const char *path) {
   if (!path || !g_path_is_absolute(path) || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
      return FALSE;
   }
   const char *ext = strrchr(path, '.');
   return ext && (!g_ascii_strcasecmp(ext, ".ogg") || !g_ascii_strcasecmp(ext, ".wav") || !g_ascii_strcasecmp(ext, ".mp3"));
}
static char *board_library_key(unsigned board) {
   return g_strdup_printf("audio.soundboard.%u.library", board);
}
static gboolean board_library_contains(GtkWidget *list, const char *path) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   gboolean found = FALSE;
   for (GList *it = rows; it; it = it->next) {
      const char *stored = g_object_get_data(G_OBJECT(it->data), "rr-sound-path");
      if (!g_strcmp0(stored, path)) {
         found = TRUE;
         break;
      }
   }
   g_list_free(rows);
   return found;
}
static GtkWidget *board_library_add(GtkWidget *list, const char *path) {
   if (!board_audio_path(path) || strchr(path, '\n')) {
      return NULL;
   }
   if (board_library_contains(list, path)) {
      return NULL;
   }
   char *base = g_path_get_basename(path);
   GtkWidget *label = gtk_label_new(base);
   gtk_label_set_xalign(GTK_LABEL(label), 0.);
   gtk_widget_set_tooltip_text(label, path);
   gtk_widget_set_margin_start(label, 6);
   gtk_widget_set_margin_end(label, 6);
   gtk_widget_set_margin_top(label, 4);
   gtk_widget_set_margin_bottom(label, 4);
   gtk_list_box_insert(GTK_LIST_BOX(list), label, -1);
   GtkWidget *row = gtk_widget_get_parent(label);
   g_object_set_data_full(G_OBJECT(row), "rr-sound-path", g_strdup(path), g_free);
   gtk_widget_show_all(row);
   g_free(base);
   return row;
}
static void board_library_save(GtkWidget *list, unsigned board) {
   GString *paths = g_string_new("");
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      const char *path = g_object_get_data(G_OBJECT(it->data), "rr-sound-path");
      if (!path) {
         continue;
      }
      if (paths->len) {
         g_string_append_c(paths, '\n');
      }
      g_string_append(paths, path);
   }
   g_list_free(rows);
   char *key = board_library_key(board);
   rrclient_database_setting_set(key, paths->str);
   g_free(key);
   g_string_free(paths, TRUE);
}
static gboolean board_library_filter(GtkListBoxRow *row, gpointer user) {
   GtkWidget *search = user;
   const char *query = gtk_entry_get_text(GTK_ENTRY(search));
   if (!query || !*query) {
      return TRUE;
   }
   const char *path = g_object_get_data(G_OBJECT(row), "rr-sound-path");
   if (!path) {
      return FALSE;
   }
   char *haystack = g_utf8_casefold(path, -1);
   char *needle = g_utf8_casefold(query, -1);
   gboolean show = strstr(haystack, needle) != NULL;
   g_free(haystack);
   g_free(needle);
   return show;
}
static void board_library_import(GtkButton *button, gpointer user) {
   (void)button;
   GtkWidget *dialog = user;
   GtkWidget *list = g_object_get_data(G_OBJECT(dialog), "rr-library-list");
   unsigned board = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(dialog), "rr-board"));
   GtkWidget *chooser = gtk_file_chooser_dialog_new("Import sound files", GTK_WINDOW(dialog), GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL,
                                                    "_Add files", GTK_RESPONSE_ACCEPT, NULL);
   gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(chooser), TRUE);
   GtkFileFilter *filter = gtk_file_filter_new();
   gtk_file_filter_set_name(filter, "Ogg, WAV and MP3");
   const char *patterns[] = {"*.ogg", "*.wav", "*.mp3", "*.OGG", "*.WAV", "*.MP3"};
   for (unsigned i = 0; i < G_N_ELEMENTS(patterns); i++) {
      gtk_file_filter_add_pattern(filter, patterns[i]);
   }
   gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);
   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(chooser));
      for (GSList *it = files; it; it = it->next) {
         board_library_add(list, it->data);
      }
      g_slist_free_full(files, g_free);
      board_library_save(list, board);
   }
   gtk_widget_destroy(chooser);
}
/* Discover lazily on hover, off the GTK thread. Keep the result on the
 * pad until its assigned path changes. A weak reference handles grid rebuilds. */
typedef struct {
   GWeakRef button;
   char *path;
} board_duration_job;
static char *board_title(const char *path) {
   char *base = g_filename_display_basename(path);
   char *dot = strrchr(base, '.');
   if (dot && dot != base) {
      *dot = 0;
   }
   return base;
}
#ifdef RR_HAVE_GSTREAMER
static void board_duration_free(gpointer data) {
   board_duration_job *job = data;
   g_weak_ref_clear(&job->button);
   g_free(job->path);
   g_free(job);
}
static void board_duration_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel) {
   (void)source;
   (void)cancel;
   board_duration_job *job = data;
   GError *error = NULL;
   GstClockTime duration = GST_CLOCK_TIME_NONE;
   if (gst_init_check(NULL, NULL, &error)) {
      GstDiscoverer *discoverer = gst_discoverer_new(3 * GST_SECOND, &error);
      if (discoverer) {
         char *uri = g_filename_to_uri(job->path, NULL, NULL);
         GstDiscovererInfo *info = uri ? gst_discoverer_discover_uri(discoverer, uri, &error) : NULL;
         if (info) {
            duration = gst_discoverer_info_get_duration(info);
            gst_discoverer_info_unref(info);
         }
         g_free(uri);
         g_object_unref(discoverer);
      }
   }
   g_clear_error(&error);
   char *value = GST_CLOCK_TIME_IS_VALID(duration)
                    ? g_strdup_printf("%" G_GUINT64_FORMAT ":%02u", (guint64)(duration / GST_SECOND / 60), (unsigned)(duration / GST_SECOND % 60))
                    : g_strdup("Length unavailable");
   g_task_return_pointer(task, value, g_free);
}
static void board_duration_ready(GObject *source, GAsyncResult *result, gpointer unused) {
   (void)source;
   (void)unused;
   GTask *task = G_TASK(result);
   board_duration_job *job = g_task_get_task_data(task);
   char *duration = g_task_propagate_pointer(task, NULL);
   GtkWidget *button = g_weak_ref_get(&job->button);
   if (button) {
      const char *path = g_object_get_data(G_OBJECT(button), "rr-pad-path");
      if (!g_strcmp0(path, job->path)) {
         g_object_set_data_full(G_OBJECT(button), "rr-pad-duration", g_strdup(duration), g_free);
         gtk_tooltip_trigger_tooltip_query(gtk_widget_get_display(button));
      }
      g_object_unref(button);
   }
   g_free(duration);
}
#endif
static gboolean board_pad_tooltip(GtkWidget *button, gint x, gint y, gboolean keyboard, GtkTooltip *tooltip, gpointer unused) {
   (void)x;
   (void)y;
   (void)keyboard;
   (void)unused;
   const char *path = g_object_get_data(G_OBJECT(button), "rr-pad-path");
   if (!path || !*path) {
      gtk_tooltip_set_text(tooltip, "Click: play | Right-click: assign file | Hold: play until release");
      return TRUE;
   }
   const char *duration = g_object_get_data(G_OBJECT(button), "rr-pad-duration");
#ifdef RR_HAVE_GSTREAMER
   if (!duration && !g_object_get_data(G_OBJECT(button), "rr-pad-probing")) {
      g_object_set_data(G_OBJECT(button), "rr-pad-probing", GINT_TO_POINTER(1));
      board_duration_job *job = g_new0(board_duration_job, 1);
      g_weak_ref_init(&job->button, G_OBJECT(button));
      job->path = g_strdup(path);
      GTask *task = g_task_new(NULL, NULL, board_duration_ready, NULL);
      g_task_set_task_data(task, job, board_duration_free);
      g_task_run_in_thread(task, board_duration_worker);
      g_object_unref(task);
   }
   if (!duration) {
      duration = "Reading length…";
   }
#else
   if (!duration) {
      duration = "Length unavailable";
   }
#endif
   char *title = board_title(path);
   char *label = g_strdup_printf("%s\n%s", title, duration);
   gtk_tooltip_set_text(tooltip, label);
   g_free(label);
   g_free(title);
   return TRUE;
}
static void board_pad_set_path(GtkWidget *button, const char *path) {
   const char *old = g_object_get_data(G_OBJECT(button), "rr-pad-path");
   if (g_strcmp0(old, path)) {
      g_object_set_data_full(G_OBJECT(button), "rr-pad-path", g_strdup(path), g_free);
      g_object_set_data(G_OBJECT(button), "rr-pad-duration", NULL);
      g_object_set_data(G_OBJECT(button), "rr-pad-probing", NULL);
   }
   gtk_widget_set_has_tooltip(button, TRUE);
}
static void board_pad_refresh(gtk_soundboard_t *panel, unsigned pad) {
   GtkWidget *button = gtk_grid_get_child_at(GTK_GRID(panel->grid), (pad - 1) % panel->columns, (pad - 1) / panel->columns);
   if (!GTK_IS_BUTTON(button)) {
      return;
   }
   char field[48];
   g_snprintf(field, sizeof(field), "pad.%u.file", pad);
   char *path = board_setting(panel->board, field);
   char *label = board_pad_label(pad, path);
   gtk_button_set_label(GTK_BUTTON(button), label);
   board_pad_set_path(button, path);
   g_free(label);
   g_free(path);
}
static void board_choose_file(gtk_soundboard_t *panel, unsigned pad) {
   GtkWidget *top = gtk_widget_get_toplevel(panel->root);
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Select sound for pad", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Assign to pad", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 480, 360);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *search = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Filter available sound files…");
   gtk_box_pack_start(GTK_BOX(box), search, FALSE, FALSE, 5);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 5);
   GtkWidget *list = gtk_list_box_new();
   gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_SINGLE);
   gtk_list_box_set_filter_func(GTK_LIST_BOX(list), board_library_filter, search, NULL);
   g_signal_connect_swapped(search, "changed", G_CALLBACK(gtk_list_box_invalidate_filter), list);
   gtk_container_add(GTK_CONTAINER(scroll), list);
   g_object_set_data(G_OBJECT(dialog), "rr-library-list", list);
   g_object_set_data(G_OBJECT(dialog), "rr-board", GUINT_TO_POINTER(panel->board));
   char *key = board_library_key(panel->board);
   char *saved = rrclient_database_setting_get(key);
   char **paths = g_strsplit(saved ? saved : "", "\n", -1);
   for (unsigned i = 0; paths[i]; i++) {
      board_library_add(list, paths[i]);
   }
   g_strfreev(paths);
   g_free(saved);
   g_free(key);
   char field[48];
   g_snprintf(field, sizeof(field), "pad.%u.file", pad);
   char *existing = board_setting(panel->board, field);
   GtkWidget *selected = NULL;
   if (existing && *existing) {
      selected = board_library_add(list, existing);
      if (!selected) {
         GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
         for (GList *it = rows; it; it = it->next) {
            if (!g_strcmp0(existing, g_object_get_data(G_OBJECT(it->data), "rr-sound-path"))) {
               selected = it->data;
               break;
            }
         }
         g_list_free(rows);
      }
   }
   if (selected) {
      gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(selected));
   }
   g_free(existing);
   GtkWidget *import = gtk_button_new_with_label("Add files from computer…");
   g_signal_connect(import, "clicked", G_CALLBACK(board_library_import), dialog);
   gtk_box_pack_start(GTK_BOX(box), import, FALSE, FALSE, 5);
   gtk_widget_show_all(box);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
      const char *path = row ? g_object_get_data(G_OBJECT(row), "rr-sound-path") : NULL;
      if (path) {
         rr_soundboard_request_t req = {.action = 'F', .board = panel->board, .pad = pad};
         g_strlcpy(req.path, path, sizeof(req.path));
         rr_soundboard_request(&req);
         char storage[112];
         g_snprintf(storage, sizeof(storage), "audio.soundboard.%u.pad.%u.file", panel->board, pad);
         rrclient_database_setting_set(storage, path);
         board_pad_refresh(panel, pad);
      }
   }
   board_library_save(list, panel->board);
   gtk_widget_destroy(dialog);
}
static void board_select(gtk_soundboard_t *panel, unsigned pad) {
   rr_soundboard_request(&(rr_soundboard_request_t){.action = 'N', .board = (uint8_t)panel->board, .selector = (double)pad});
   if (panel->selected_label) {
      char label[48];
      g_snprintf(label, sizeof(label), "Selected: %u", pad);
      gtk_label_set_text(GTK_LABEL(panel->selected_label), label);
   }
}
static gboolean board_hold_timeout(gpointer data) {
   gtk_soundboard_t *panel = data;
   panel->hold_timer = 0;
   if (!panel->held_button) {
      return G_SOURCE_REMOVE;
   }
   unsigned pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(panel->held_button), "rr-pad"));
   if (pad) {
      board_select(panel, pad);
      board_request_simple(panel->board, 'P', pad);
      panel->hold_active = TRUE;
      panel->suppress_click = TRUE;
   }
   return G_SOURCE_REMOVE;
}
static gboolean board_pad_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   gtk_soundboard_t *panel = data;
   unsigned pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(widget), "rr-pad"));
   if (event->button == 3) {
      if (event->state & GDK_SHIFT_MASK) {
         board_choose_color(panel, widget, pad);
      } else {
         board_choose_file(panel, pad);
      }
      return TRUE;
   }
   if (event->button == 1 && (event->state & GDK_SHIFT_MASK)) {
      board_choose_file(panel, pad);
      return TRUE;
   }
   if (event->button == 1) {
      if (panel->hold_timer) {
         g_source_remove(panel->hold_timer);
      }
      panel->hold_timer = 0;
      panel->held_button = widget;
      panel->hold_active = FALSE;
      panel->suppress_click = FALSE;
      panel->hold_timer = g_timeout_add(1000, board_hold_timeout, panel);
   }
   return FALSE;
}
static gboolean board_pad_release(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   gtk_soundboard_t *panel = data;
   if (event->button != 1 || panel->held_button != widget) {
      return FALSE;
   }
   if (panel->hold_timer) {
      g_source_remove(panel->hold_timer);
      panel->hold_timer = 0;
   }
   if (panel->hold_active) {
      unsigned pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(widget), "rr-pad"));
      if (pad) board_request_simple(panel->board, 'Q', pad);
      panel->hold_active = FALSE;
   }
   panel->held_button = NULL;
   return FALSE;
}
static void board_pad_clicked(GtkButton *button, gpointer data) {
   gtk_soundboard_t *panel = data;
   if (panel->suppress_click) {
      panel->suppress_click = FALSE;
      return;
   }
   unsigned pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "rr-pad"));
   board_select(panel, pad);
   board_request_simple(panel->board, 'P', pad);
}
static void board_trigger(GtkButton *button, gpointer data) {
   (void)button;
   gtk_soundboard_t *panel = data;
   board_request_simple(panel->board, 'P', 0);
}
static void board_stop_all(GtkButton *button, gpointer data) {
   (void)button;
   (void)data;
   board_request_simple(0, 'X', 0);
}
static void board_build_grid(gtk_soundboard_t *panel) {
   /* A grid resize can destroy the held pad. Cancel the callback before
    * GTK frees its widget and stop any hold-triggered playback. */
   if (panel->hold_timer) {
      g_source_remove(panel->hold_timer);
      panel->hold_timer = 0;
   }
   if (panel->hold_active && panel->held_button) {
      unsigned held_pad = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(panel->held_button), "rr-pad"));
      if (held_pad) board_request_simple(panel->board, 'Q', held_pad);
   }
   panel->held_button = NULL;
   panel->hold_active = FALSE;
   panel->suppress_click = FALSE;
   GList *children = gtk_container_get_children(GTK_CONTAINER(panel->grid));
   for (GList *item = children; item; item = item->next) {
      gtk_widget_destroy(GTK_WIDGET(item->data));
   }
   g_list_free(children);
   for (unsigned i = 0; i < panel->columns * panel->rows; i++) {
      unsigned pad = i + 1;
      GtkWidget *button = gtk_button_new();
      g_object_set_data(G_OBJECT(button), "rr-pad", GUINT_TO_POINTER(pad));
      char field[48];
      g_snprintf(field, sizeof(field), "pad.%u.file", pad);
      char *path = board_setting(panel->board, field);
      char *label = board_pad_label(pad, path);
      gtk_button_set_label(GTK_BUTTON(button), label);
      board_pad_set_path(button, path);
      g_signal_connect(button, "query-tooltip", G_CALLBACK(board_pad_tooltip), NULL);
      gtk_widget_set_size_request(button, 30, 30);
      gtk_widget_set_hexpand(button, TRUE);
      gtk_widget_set_vexpand(button, TRUE);
      board_color(button, panel->board, i);
      gtk_grid_attach(GTK_GRID(panel->grid), button, i % panel->columns, i / panel->columns, 1, 1);
      gtk_widget_add_events(button, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
      g_signal_connect(button, "button-press-event", G_CALLBACK(board_pad_press), panel);
      g_signal_connect(button, "button-release-event", G_CALLBACK(board_pad_release), panel);
      g_signal_connect(button, "clicked", G_CALLBACK(board_pad_clicked), panel);
      g_free(label);
      g_free(path);
   }
   gtk_widget_show_all(panel->grid);
}
static void board_apply_size(GtkButton *button, gpointer data) {
   (void)button;
   gtk_soundboard_t *panel = data;
   panel->columns = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(panel->columns_spin));
   panel->rows = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(panel->rows_spin));
   rr_soundboard_request_t req = {.action = 'S', .board = panel->board, .columns = panel->columns, .rows = panel->rows};
   rr_soundboard_request(&req);
   board_build_grid(panel);
}
static void board_voices_changed(GtkSpinButton *spin, gpointer data) {
   gtk_soundboard_t *panel = data;
   rr_soundboard_request_t req = {
      .action = 'V', .board = (uint8_t)panel->board,
      .voice_limit = (uint8_t)CLAMP(gtk_spin_button_get_value_as_int(spin), 1, 32)
   };
   rr_soundboard_request(&req);
}
static void board_route_changed(GtkComboBox *combo, gpointer data) {
   gtk_soundboard_t *panel = data;
   const char *id = gtk_combo_box_get_active_id(combo);
   if (!id || !*id) {
      return;
   }
   rr_soundboard_request_t req = {.action = 'R', .board = panel->board, .route = *id};
   rr_soundboard_request(&req);
}
static void board_remove(GtkButton *button, gpointer data) {
   (void)button;
   gtk_soundboard_t *panel = data;
   GtkWidget *top = gtk_widget_get_toplevel(panel->root);
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_YES_NO, "Remove Soundboard %u from routing?", panel->board);
   gboolean remove = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_YES;
   gtk_widget_destroy(dialog);
   if (remove) {
      board_request_simple(panel->board, 'D', 0);
      if (panel->floating) {
         rr_floating_panel_hide(panel->floating);
      }
   }
}
GtkWidget *gtk_soundboard_widget_new(unsigned slot) {
   if (!slot || slot > RR_SOUNDBOARD_MAX) {
      return NULL;
   }
   gtk_soundboard_t *panel = g_new0(gtk_soundboard_t, 1);
   panel->board = slot;
   char *columns = board_setting(slot, "columns");
   char *rows = board_setting(slot, "rows");
   panel->columns = columns ? CLAMP(atoi(columns), 1, 8) : 4;
   panel->rows = rows ? CLAMP(atoi(rows), 1, 8) : 4;
   g_free(columns);
   g_free(rows);

   GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   panel->root = outer;
   gtk_container_set_border_width(GTK_CONTAINER(outer), 4);
   g_object_set_data_full(G_OBJECT(outer), "rr-soundboard-ui", panel, board_widget_destroy);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), FALSE);
   gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 120);
   gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 100);
   gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);
   panel->grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(panel->grid), 4);
   gtk_grid_set_column_spacing(GTK_GRID(panel->grid), 4);
   gtk_grid_set_row_homogeneous(GTK_GRID(panel->grid), TRUE);
   gtk_grid_set_column_homogeneous(GTK_GRID(panel->grid), TRUE);
   gtk_widget_set_hexpand(panel->grid, TRUE);
   gtk_widget_set_vexpand(panel->grid, TRUE);
   gtk_container_add(GTK_CONTAINER(scroll), panel->grid);

   /* Only the pad grid and one compact action row are permanently visible.
    * All configuration controls live in the gear popover. */
   GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(outer), footer, FALSE, FALSE, 0);
   GtkWidget *trigger = gtk_button_new_with_label("Trigger");
   gtk_widget_set_tooltip_text(trigger, "Play the currently selected pad");
   g_signal_connect(trigger, "clicked", G_CALLBACK(board_trigger), panel);
   gtk_box_pack_start(GTK_BOX(footer), trigger, FALSE, FALSE, 0);
   GtkWidget *stop = gtk_button_new_with_label("Stop");
   gtk_widget_set_tooltip_text(stop, "Stop audio from all soundboards");
   g_signal_connect(stop, "clicked", G_CALLBACK(board_stop_all), panel);
   gtk_box_pack_start(GTK_BOX(footer), stop, FALSE, FALSE, 0);
   panel->selected_label = gtk_label_new("Selected: 1");
   gtk_label_set_xalign(GTK_LABEL(panel->selected_label), 0.);
   gtk_box_pack_start(GTK_BOX(footer), panel->selected_label, TRUE, TRUE, 0);
   GtkWidget *gear = gtk_menu_button_new();
   GtkWidget *image = rr_icon_new("settings");
   gtk_container_add(GTK_CONTAINER(gear), image);
   gtk_widget_set_tooltip_text(gear, "Soundboard settings");
   gtk_box_pack_end(GTK_BOX(footer), gear, FALSE, FALSE, 0);

   GtkWidget *settings = gtk_popover_new(gear);
   GtkWidget *options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(options), 10);
   GtkWidget *dimensions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(options), dimensions, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(dimensions), gtk_label_new("Columns"), FALSE, FALSE, 0);
   panel->columns_spin = gtk_spin_button_new_with_range(1, 8, 1);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(panel->columns_spin), panel->columns);
   gtk_box_pack_start(GTK_BOX(dimensions), panel->columns_spin, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(dimensions), gtk_label_new("Rows"), FALSE, FALSE, 0);
   panel->rows_spin = gtk_spin_button_new_with_range(1, 8, 1);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(panel->rows_spin), panel->rows);
   gtk_box_pack_start(GTK_BOX(dimensions), panel->rows_spin, FALSE, FALSE, 0);
   GtkWidget *resize = gtk_button_new_with_label("Apply grid size");
   gtk_box_pack_start(GTK_BOX(options), resize, FALSE, FALSE, 0);
   g_signal_connect(resize, "clicked", G_CALLBACK(board_apply_size), panel);
   GtkWidget *voices_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(options), voices_row, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(voices_row), gtk_label_new("Simultaneous voices"), FALSE, FALSE, 0);
   panel->voices_spin = gtk_spin_button_new_with_range(1, 32, 1);
   char *saved_voices = board_setting(slot, "voice-limit");
   unsigned voices = saved_voices && atoi(saved_voices) >= 1 ?
      CLAMP((unsigned)atoi(saved_voices), 1u, 32u) : 16u;
   g_free(saved_voices);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(panel->voices_spin), voices);
   gtk_widget_set_tooltip_text(panel->voices_spin,
      "Maximum overlapping sounds on this board (default 16). "
      "New triggers fade out the oldest voice once the limit is reached.");
   g_signal_connect(panel->voices_spin, "value-changed", G_CALLBACK(board_voices_changed), panel);
   gtk_box_pack_start(GTK_BOX(voices_row), panel->voices_spin, FALSE, FALSE, 0);
   GtkWidget *route_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(options), route_row, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(route_row), gtk_label_new("Output"), FALSE, FALSE, 0);
   panel->route = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route), "M", "Unconnected");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route), "L", "RX left");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route), "R", "RX right");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route), "S", "RX stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route), "T", "TX mix (PTT interlocked)");
   char *saved_route = board_setting(slot, "route");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(panel->route), saved_route && strchr("LRSMT", *saved_route) ? saved_route : "M");
   g_free(saved_route);
   g_signal_connect(panel->route, "changed", G_CALLBACK(board_route_changed), panel);
   gtk_box_pack_start(GTK_BOX(route_row), panel->route, FALSE, FALSE, 0);
   GtkWidget *note = gtk_label_new("Right-click pad: assign audio. Shift-right-click: pad color.\n"
                                   "Each click adds an overlapping voice; hold a pad to play it only while held.");
   gtk_label_set_xalign(GTK_LABEL(note), 0.);
   gtk_box_pack_start(GTK_BOX(options), note, FALSE, FALSE, 0);
   GtkWidget *remove = gtk_button_new_with_label("Remove board…");
   gtk_box_pack_start(GTK_BOX(options), remove, FALSE, FALSE, 0);
   g_signal_connect(remove, "clicked", G_CALLBACK(board_remove), panel);
   gtk_container_add(GTK_CONTAINER(settings), options);
   gtk_widget_show_all(options);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(gear), settings);
   board_build_grid(panel);
   return outer;
}
static void gtk_soundboard_open_internal(unsigned slot, gboolean create, gboolean automatic) {
   if (!slot || slot > RR_SOUNDBOARD_MAX) {
      return;
   }
   if (!create && !board_is_enabled(slot)) {
      return;
   }
   if (create && !board_is_enabled(slot)) {
      char *columns = board_setting(slot, "columns");
      char *rows = board_setting(slot, "rows");
      rr_soundboard_request(&(rr_soundboard_request_t){
         .action = 'A', .board = (uint8_t)slot, .columns = columns ? CLAMP(atoi(columns), 1, 8) : 4, .rows = rows ? CLAMP(atoi(rows), 1, 8) : 4});
      char key[96];
      g_snprintf(key, sizeof(key), "audio.soundboard.%u.enabled", slot);
      rrclient_database_setting_set(key, "true");
      g_free(columns);
      g_free(rows);
   }
   if (open_boards[slot - 1]) {
      rr_floating_panel_present(open_boards[slot - 1]);
      return;
   }
   GtkWidget *overlay = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   if (!GTK_IS_OVERLAY(overlay) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   char title[64];
   g_snprintf(title, sizeof(title), "Soundboard %u", slot);
   char id[64];
   g_snprintf(id, sizeof(id), "soundboard-controls-%u", slot);
   RRFloatPanel *floating = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(main_notebook), id, title);
   if (!floating) {
      return;
   }
   open_boards[slot - 1] = floating;
   rr_floating_panel_set_initial_centered(floating, TRUE);
   rr_floating_panel_set_resizable(floating, TRUE);
   rr_floating_panel_set_closable(floating, TRUE);
   /* Compact 4x4 grid by default; user resizing and dock zoom remain
    * independent, with the pad grid consuming available panel space. */
   rr_floating_panel_set_default_dimensions(floating, 240, 260);
   GtkWidget *controls = gtk_soundboard_widget_new(slot);
   if (!controls) {
      open_boards[slot - 1] = NULL;
      rr_floating_panel_destroy(floating);
      return;
   }
   gtk_soundboard_t *panel = g_object_get_data(G_OBJECT(controls), "rr-soundboard-ui");
   panel->floating = floating;
   board_ui[slot - 1] = panel;
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(floating)), controls, TRUE, TRUE, 0);
   gtk_widget_show_all(controls);
   if (automatic) rr_floating_panel_show(floating);
   else rr_floating_panel_present(floating);
}
void gtk_soundboard_open(unsigned slot, gboolean create) {
   gtk_soundboard_open_internal(slot, create, FALSE);
}
void gtk_soundboard_restore_enabled(void) {
   for (unsigned slot = 1; slot <= RR_SOUNDBOARD_MAX; slot++)
      if (board_is_enabled(slot)) gtk_soundboard_open_internal(slot, FALSE, TRUE);
}
void gtk_soundboard_add(void) {
   for (unsigned slot = 1; slot <= RR_SOUNDBOARD_MAX; slot++) {
      if (!board_is_enabled(slot)) {
         gtk_soundboard_open(slot, TRUE);
         return;
      }
   }
   GtkWidget *dialog = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "Maximum of %u soundboards reached", RR_SOUNDBOARD_MAX);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}
