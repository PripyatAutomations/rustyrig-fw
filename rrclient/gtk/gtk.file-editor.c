#include <rrclient/gtk.status-log.h>
#include <rrclient/config.layers.h>
#include "gtk.toolbar-icons.h"
//
// rrclient/gtk/gtk.editcfg.h
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#define __RRCLI 1
#include <rrclient/database.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/audio.h>
#include <rrclient/audio.route.model.h>
#include <libfwdspmgr/pipeline.recipe.h>
#include <rrclient/backup.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <errno.h>
#include <glib/gstdio.h>
#include "gtk.window.h"
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include <gtk/gtk.h>
#ifdef RR_HAVE_RUSTYSCRIPT
#include <librustyscript/rrscript.h>
#endif
#include <librustyaxe/audio.host.h>
#include <gio/gio.h>
#include <librustyaxe/core.h>
#include <librustyaxe/config.h>
#include <librustyaxe/json.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/gtk/gtk.core.h>
#include "gtk.floating-panel.h"
#include "gtk.map.h"
#include "gtk.channel-presets.h"
#include "gtk.audio-routing.h"
#include "gtk.profile.h"
#include "gtk.scripts.h"
#include "gtk.logview.h"
extern GtkWidget *main_window;

extern dict *cfg;
extern GtkWidget *main_notebook;
extern dict *cfg_load(const char *path);

GtkWidget *config_tab = NULL;
extern defconfig_t defcfg[];

typedef struct cfg_editor_binding {
   const char *key;
   defconfig_type_t type;
   GtkWidget *widget;
} cfg_editor_binding_t;

static bool cfg_editor_numeric_candidate(GtkEditable *editable, const char *insert, gint position, gint selection_start, gint selection_end,
                                         defconfig_type_t type) {
   const char *current = gtk_entry_get_text(GTK_ENTRY(editable));
   size_t current_len = strlen(current);
   size_t insert_len = strlen(insert);
   size_t prefix_len = (size_t)(selection_start < 0 ? position : selection_start);
   size_t suffix_start = (size_t)(selection_end < 0 ? position : selection_end);

   if (prefix_len > current_len) {
      prefix_len = current_len;
   }

   if (suffix_start > current_len) {
      suffix_start = current_len;
   }

   if (suffix_start < prefix_len) {
      suffix_start = prefix_len;
   }

   char *candidate = calloc(1, prefix_len + insert_len + (current_len - suffix_start) + 1);

   if (!candidate) {
      return false;
   }
   memcpy(candidate, current, prefix_len);
   memcpy(candidate + prefix_len, insert, insert_len);
   memcpy(candidate + prefix_len + insert_len, current + suffix_start, current_len - suffix_start);

   bool valid = true;
   unsigned dots = 0;

   for (size_t i = 0; candidate[i]; i++) {
      if (candidate[i] >= '0' && candidate[i] <= '9') {
         continue;
      }

      if (candidate[i] == '-' && type != DEFCONFIG_UINT && i == 0) {
         continue;
      }

      if (candidate[i] == '.' && type == DEFCONFIG_FLOAT && dots++ == 0) {
         continue;
      }
      valid = false;
      break;
   }

   free(candidate);

   return valid;
}

static void cfg_editor_numeric_insert(GtkEditable *editable, gchar *insert, gint length, gint *position, gpointer user_data) {
   (void)length;
   cfg_editor_binding_t *binding = (cfg_editor_binding_t *)user_data;

   if (!binding || !insert || !position) {
      return;
   }
   gint selection_start = -1, selection_end = -1;
   gtk_editable_get_selection_bounds(editable, &selection_start, &selection_end);

   if (!cfg_editor_numeric_candidate(editable, insert, *position, selection_start, selection_end, binding->type)) {
      g_signal_stop_emission_by_name(editable, "insert-text");
   }
}

static void cfg_editor_changed(GtkWidget *widget, gpointer user_data) {
   cfg_editor_binding_t *binding = (cfg_editor_binding_t *)user_data;

   if (!binding || !binding->key) {
      return;
   }
   if (GTK_IS_RADIO_BUTTON(widget) && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget))) return;
   char value[512] = "";

   switch (binding->type) {
      case DEFCONFIG_BOOL: {
         snprintf(value, sizeof(value), "%s", GTK_IS_RADIO_BUTTON(widget) ? gtk_button_get_label(GTK_BUTTON(widget)) : gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) ? "true" : "false");
         break;
      }
      case DEFCONFIG_INT:
      case DEFCONFIG_UINT:
      case DEFCONFIG_FLOAT: {
         snprintf(value, sizeof(value), "%s", gtk_entry_get_text(GTK_ENTRY(widget)));
         break;
      }
      default: {
         if (GTK_IS_COMBO_BOX_TEXT(widget)) {
            const char *text = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(widget));
            snprintf(value, sizeof(value), "%s", text ? text : "");
            g_free((gpointer)text);
         } else {
            snprintf(value, sizeof(value), "%s", gtk_entry_get_text(GTK_ENTRY(widget)));
         }
         break;
      }
   }

   if (!cfg_set_value(binding->key, value)) {
      Log(LOG_WARN, "gtk.config", "Rejected value for %s", binding->key);
   } else {
      rrclient_config_mark_dirty();
      if (g_str_has_prefix(binding->key, "profiling.gtk.")) {
         rr_gtk_profile_stop();
         rr_gtk_profile_start();
      }
   }
}

static GtkWidget *cfg_editor_widget(const defconfig_t *def, const char *value, cfg_editor_binding_t **binding_out) {
   GtkWidget *widget = NULL;

   if (def->type == DEFCONFIG_BOOL && !strcmp(def->key, "media.direct.prefer")) {
      widget = gtk_check_button_new_with_label("Prefer direct RTP audio");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), value && (!strcasecmp(value, "true") || !strcasecmp(value, "yes") || !strcmp(value, "1")));
   } else if (def->type == DEFCONFIG_BOOL) {
      GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      GtkWidget *on = gtk_radio_button_new_with_label(NULL, "true");
      GtkWidget *off = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(on), "false");
      bool enabled = value && (!strcasecmp(value, "true") || !strcasecmp(value, "yes") || !strcmp(value, "1"));
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enabled ? on : off), TRUE);
      gtk_box_pack_start(GTK_BOX(box), on, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(box), off, FALSE, FALSE, 0);
      widget = box;
   } else if (def->type == DEFCONFIG_ENUM && def->choices && *def->choices) {
      widget = gtk_combo_box_text_new();
      char *choices = strdup(def->choices), *save = NULL;
      int active = 0, selected = -1;

      for (char *p = strtok_r(choices, "|", &save); p; p = strtok_r(NULL, "|", &save), active++) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(widget), p);

         if (value && !strcasecmp(p, value)) {
            selected = active;
         }
      }

      free(choices);
      gtk_combo_box_set_active(GTK_COMBO_BOX(widget), selected >= 0 ? selected : 0);
   } else {
      widget = gtk_entry_new();
      gtk_entry_set_text(GTK_ENTRY(widget), value ? value : "");
      gtk_entry_set_visibility(GTK_ENTRY(widget), def->type != DEFCONFIG_PASSWORD);
      g_signal_connect(widget, "changed", G_CALLBACK(cfg_editor_changed), NULL);
   }

   if (!widget) {
      return NULL;
   }
   cfg_editor_binding_t *binding = calloc(1, sizeof(*binding));

   if (!binding) {
      gtk_widget_destroy(widget);

      return NULL;
   }
   binding->key = def->key;
   binding->type = def->type;
   binding->widget = widget;
   g_object_set_data_full(G_OBJECT(widget), "rr-cfg-binding", binding, free);

   if (GTK_IS_CHECK_BUTTON(widget)) {
      g_signal_connect(widget, "toggled", G_CALLBACK(cfg_editor_changed), binding);
   } else if (def->type == DEFCONFIG_BOOL) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(widget));

      for (GList *it = children; it; it = it->next) {
         g_signal_connect(it->data, "toggled", G_CALLBACK(cfg_editor_changed), binding);
      }

      g_list_free(children);
   } else if (def->type == DEFCONFIG_ENUM && def->choices && *def->choices) {
      g_signal_connect(widget, "changed", G_CALLBACK(cfg_editor_changed), binding);
   } else {
      if (def->type == DEFCONFIG_INT || def->type == DEFCONFIG_UINT || def->type == DEFCONFIG_FLOAT) {
         g_signal_connect(widget, "insert-text", G_CALLBACK(cfg_editor_numeric_insert), binding);
      }
      g_signal_connect(widget, "changed", G_CALLBACK(cfg_editor_changed), binding);
   }

   if (binding_out) {
      *binding_out = binding;
   }

   return widget;
}

static int cfg_editor_defconfig_compare(const void *left, const void *right) {
   const defconfig_t *a = *(const defconfig_t *const *)left;
   const defconfig_t *b = *(const defconfig_t *const *)right;
   bool a_section = strchr(a->key, ':') != NULL;
   bool b_section = strchr(b->key, ':') != NULL;

   if (a_section != b_section) {
      return a_section ? 1 : -1;
   }

   return strcmp(a->key, b->key);
}

/* Native GtkListBox filtering/sorting keeps editor widgets in their rows. Cached casefolded text avoids repeatedly converting hundreds of keys. */
typedef struct {
   GtkWidget *list;
   char *query;
   char mode;
   guint pending;
} cfg_list_state_t;
/* The Config editor uses GtkListBoxRow, not cell renderers. Style the visible rows after each filter or sort so the stripes stay alternating. */
static void cfg_list_stripe(GtkListBox *list) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   guint index = 0;

   for (GList *l = rows; l; l = l->next) {
      GtkWidget *row = l->data;
      GtkStyleContext *style = gtk_widget_get_style_context(row);
      gtk_style_context_remove_class(style, "rr-zebra-odd");

      if (gtk_widget_get_child_visible(row) && (index++ & 1)) {
         gtk_style_context_add_class(style, "rr-zebra-odd");
      }
   }

   g_list_free(rows);
}

static void cfg_list_apply_stripe(GtkListBox *list) {
   gtk_widget_queue_draw(GTK_WIDGET(list));
   cfg_list_stripe(list);
}

static int cfg_sort_column = 0;
static gboolean cfg_sort_descending = FALSE;
static gboolean cfg_list_filter(GtkListBoxRow *row, gpointer data) {
   cfg_list_state_t *state = data;

   if (!state->query || !*state->query) {
      return TRUE;
   }
   const char *key = g_object_get_data(G_OBJECT(row), "cfg-key-fold");
   const char *help = g_object_get_data(G_OBJECT(row), "cfg-help-fold");

   if (state->mode == '^') {
      return key && g_str_has_prefix(key, state->query);
   }

   return (key && strstr(key, state->query)) || (state->mode != '=' && help && strstr(help, state->query));
}

static gint cfg_list_compare(GtkListBoxRow *left, GtkListBoxRow *right, gpointer unused) {
   (void)unused;
   const defconfig_t *a = g_object_get_data(G_OBJECT(left), "rr-cfg-definition");
   const defconfig_t *b = g_object_get_data(G_OBJECT(right), "rr-cfg-definition");

   if (!a || !b) {
      return 0;
   }
   const char *av = cfg_sort_column == 2 ? (a->help ? a->help : "") : cfg_sort_column == 1 ? cfg_get(a->key) : a->key;
   const char *bv = cfg_sort_column == 2 ? (b->help ? b->help : "") : cfg_sort_column == 1 ? cfg_get(b->key) : b->key;
   gint cmp = g_utf8_collate(av ? av : "", bv ? bv : "");

   if (!cmp) {
      cmp = g_strcmp0(a->key, b->key);
   }

   return cfg_sort_descending ? -cmp : cmp;
}

static void cfg_list_sort_clicked(GtkButton *button, gpointer list) {
   int column = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "cfg-sort-column"));

   if (column == cfg_sort_column) {
      cfg_sort_descending = !cfg_sort_descending;
   } else {
      cfg_sort_column = column;
      cfg_sort_descending = FALSE;
   }
   gtk_list_box_invalidate_sort(GTK_LIST_BOX(list));
   cfg_list_apply_stripe(GTK_LIST_BOX(list));
}

static gboolean cfg_list_filter_deferred(gpointer data) {
   cfg_list_state_t *state = data;
   state->pending = 0;
   gtk_list_box_invalidate_filter(GTK_LIST_BOX(state->list));
   cfg_list_apply_stripe(GTK_LIST_BOX(state->list));

   return G_SOURCE_REMOVE;
}

static void cfg_list_state_free(gpointer data) {
   cfg_list_state_t *state = data;

   if (state->pending) {
      g_source_remove(state->pending);
   }
   g_free(state->query);
   g_free(state);
}

static void cfg_editor_filter_changed(GtkEditable *search, gpointer user_data) {
   cfg_list_state_t *state = user_data;
   const char *query = gtk_entry_get_text(GTK_ENTRY(search));
   state->mode = (*query == '=' || *query == '^') ? *query++ : '\0';
   g_free(state->query);
   state->query = g_utf8_casefold(query, -1);

   if (state->pending) {
      g_source_remove(state->pending);
   }
   state->pending = g_timeout_add(100, cfg_list_filter_deferred, state);
}

/* These remain live configuration keys, but their values must be edited as
 * one device/graph selection in Audio Device Setup. Showing them independently
 * in Settings invites contradictory primary/secondary selections and bypasses
 * live device reconciliation. Keep custom-pipeline mode visible separately. */
static gboolean cfg_audio_managed_by_setup(const char *key) {
   static const char *const managed[] = {"audio.capture-device",   "audio.capture-devices", "audio.playback-device",
                                         "audio.playback-devices", "audio.capture-rate",    "audio.playback-rate"};
   for (guint i = 0; i < G_N_ELEMENTS(managed); i++) {
      if (!g_strcmp0(key, managed[i])) {
         return TRUE;
      }
   }
   return FALSE;
}

static GtkWidget *cfg_editor_panel(GtkWidget **list_out) {
   GtkWidget *container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(header), 3);
   const char *headings[] = {"Setting", "Value", "Description"};
   GtkWidget *list = gtk_list_box_new();
   *list_out = list;
   gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
   GtkCssProvider *stripe = gtk_css_provider_new();
   gtk_css_provider_load_from_data(stripe, "listbox row.rr-zebra-odd { background-color: alpha(currentColor, 0.085); }", -1, NULL);
   gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(list), GTK_STYLE_PROVIDER(stripe), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_unref(stripe);
   gtk_list_box_set_sort_func(GTK_LIST_BOX(list), cfg_list_compare, NULL, NULL);
   cfg_list_state_t *state = g_new0(cfg_list_state_t, 1);
   state->list = list;
   g_object_set_data_full(G_OBJECT(container), "cfg-list-state", state, cfg_list_state_free);
   gtk_list_box_set_filter_func(GTK_LIST_BOX(list), cfg_list_filter, state, NULL);

   for (int col = 0; col < 3; col++) {
      GtkWidget *button = gtk_button_new_with_label(headings[col]);
      g_object_set_data(G_OBJECT(button), "cfg-sort-column", GINT_TO_POINTER(col));

      if (col == 0) {
         gtk_widget_set_size_request(button, 155, -1);
      } else if (col == 1) {
         gtk_widget_set_size_request(button, 175, -1);
      } else {
         gtk_widget_set_hexpand(button, TRUE);
      }
      g_signal_connect(button, "clicked", G_CALLBACK(cfg_list_sort_clicked), list);
      gtk_box_pack_start(GTK_BOX(header), button, col == 2, col == 2, 0);
   }

   gtk_box_pack_start(GTK_BOX(container), header, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_container_add(GTK_CONTAINER(scroll), list);
   gtk_box_pack_start(GTK_BOX(container), scroll, TRUE, TRUE, 0);

   for (size_t i = 0; defcfg[i].key; i++) {
      const defconfig_t *def = &defcfg[i];

      /* Pipeline definitions are managed exclusively by Edit Pipelines. */
      if (g_str_has_prefix(def->key, "pipeline:") || cfg_audio_managed_by_setup(def->key)) {
         continue;
      }
      const char *value = cfg_get(def->key);
      cfg_editor_binding_t *binding = NULL;
      GtkWidget *editor = cfg_editor_widget(def, value ? value : def->val, &binding);

      if (!editor) {
         continue;
      }
      GtkWidget *row = gtk_list_box_row_new();
      GtkWidget *cells = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_container_set_border_width(GTK_CONTAINER(cells), 3);
      GtkWidget *label = gtk_label_new(def->key);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
      gtk_widget_set_size_request(label, 155, -1);
      gtk_widget_set_hexpand(label, FALSE);
      gtk_widget_set_tooltip_text(label, def->help && *def->help ? def->help : def->key);
      gtk_box_pack_start(GTK_BOX(cells), label, FALSE, FALSE, 0);
      gtk_widget_set_size_request(editor, 175, -1);
      gtk_widget_set_hexpand(editor, FALSE);
      gtk_box_pack_start(GTK_BOX(cells), editor, FALSE, FALSE, 0);
      GtkWidget *help = gtk_label_new(def->help ? def->help : "");
      gtk_label_set_xalign(GTK_LABEL(help), 0);
      gtk_label_set_ellipsize(GTK_LABEL(help), PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text(help, def->help ? def->help : "");
      gtk_widget_set_hexpand(help, TRUE);
      gtk_box_pack_start(GTK_BOX(cells), help, TRUE, TRUE, 0);
      gtk_container_add(GTK_CONTAINER(row), cells);
      g_object_set_data(G_OBJECT(row), "rr-cfg-definition", (gpointer)def);
      g_object_set_data_full(G_OBJECT(row), "cfg-key-fold", g_utf8_casefold(def->key, -1), g_free);
      g_object_set_data_full(G_OBJECT(row), "cfg-help-fold", g_utf8_casefold(def->help ? def->help : "", -1), g_free);
      gtk_container_add(GTK_CONTAINER(list), row);
   }

   cfg_list_apply_stripe(GTK_LIST_BOX(list));

   return container;
}

typedef struct {
   GtkWidget *window;
   RRFloatPanel *panel, *confirmation;
   GtkTextBuffer *buffer;
   GtkWidget *textview;
   gchar *filepath;
   gboolean modified;
   gboolean config_edit;
   gboolean syntax_rrs, syntax_cfg;
   guint syntax_timeout;
   unsigned diagnostic_line;
   GtkWidget *completion_popover, *completion_list;
   GtkWidget *syntax_status, *signature_status, *action_status;
   bool (*remote_save)(const char *, void *);
   void *remote_data;
   GDestroyNotify remote_destroy;
   GDestroyNotify close_notify;
   gpointer close_data;
   GtkWidget *save_as, *save_button;
   bool remote_pending, destroying;
   rr_event_token_t remote_token;
} EditorContext;
static EditorContext *active_editor;

#include "gtk.file-editor.syntax.inc"
#include "gtk.file-editor.completion.inc"
#include "gtk.file-editor.actions.inc"

/* Copy full, unellipsized diagnostics rather than the rendered status line.
 * Include the source path so pasted reports identify the script being edited. */
static void editor_copy_errors_clicked(GtkButton *button, gpointer user_data) {
   (void)button;
   EditorContext *ctx = user_data;
   if (!ctx || ctx->destroying) return;
   GString *text = g_string_new(ctx->filepath ? ctx->filepath : "(untitled)");
   GtkWidget *labels[] = {ctx->syntax_status, ctx->signature_status, ctx->action_status};
   for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
      if (!labels[i]) continue;
      const char *line = gtk_label_get_text(GTK_LABEL(labels[i]));
      if (line && *line) {
         g_string_append_c(text, '\n');
         g_string_append(text, line);
      }
   }
   GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
   gtk_clipboard_set_text(clipboard, text->str, -1);
   gtk_clipboard_store(clipboard);
   g_string_free(text, TRUE);
}

static void on_buffer_changed(GtkTextBuffer *buffer, gpointer user_data) {
   if (!user_data) {
      return;
   }

   ((EditorContext *)user_data)->modified = TRUE;
   EditorContext *ctx = user_data;
   editor_syntax_schedule(ctx);
   if (ctx->completion_popover && gtk_widget_get_visible(ctx->completion_popover)) {
      editor_completion_show(ctx, FALSE);
   }
}

static void apply_config(const char *filename) {
   if (!filename) {
      return;
   }

   rrclient_config_reload(filename);
}

static void destroy_editor(EditorContext *ctx) {
   if (!ctx) {
      return;
   }

   ctx->destroying = true;
   if (ctx->completion_popover) {
      gtk_widget_destroy(ctx->completion_popover);
      ctx->completion_popover = NULL;
      ctx->completion_list = NULL;
   }
   if (ctx->syntax_timeout) {
      g_source_remove(ctx->syntax_timeout);
      ctx->syntax_timeout = 0;
   }

   if (ctx->confirmation) {
      RRFloatPanel *p = ctx->confirmation;
      ctx->confirmation = NULL;
      rr_floating_panel_destroy(p);
   }

   if (active_editor == ctx) {
      active_editor = NULL;
   }

   if (ctx->panel) {
      RRFloatPanel *panel = ctx->panel;
      ctx->panel = NULL;
      ctx->window = NULL;
      rr_floating_panel_destroy(panel);
   }

   if (ctx->buffer) {
      g_signal_handlers_disconnect_by_data(ctx->buffer, ctx);
      g_object_unref(ctx->buffer);
      ctx->buffer = NULL;
   }

   if (ctx->remote_token) {
      event_off_token(ctx->remote_token);
   }

   if (ctx->remote_save) {
      unlink(ctx->filepath);
   }

   if (ctx->remote_destroy) {
      ctx->remote_destroy(ctx->remote_data);
   }
   if (ctx->close_notify) {
      ctx->close_notify(ctx->close_data);
   }
   g_free(ctx->filepath);
   g_free(ctx);
}

/* External window destruction must also release the remote event listener. */
static void editor_destroyed(GtkWidget *window, gpointer data) {
   EditorContext *ctx = data;
   ctx->window = NULL;

   if (!ctx->destroying) {
      destroy_editor(ctx);
   }
}

void gtk_file_editor_shutdown(void) {
   if (active_editor) {
      destroy_editor(active_editor);
   }
}

static bool save_editor(EditorContext *ctx, const char *filename) {
   if (!ctx || !filename) {
      return false;
   }

   GtkTextIter start, end;

   gtk_text_buffer_get_bounds(ctx->buffer, &start, &end);

   gchar *text = gtk_text_buffer_get_text(ctx->buffer, &start, &end, FALSE);

   if (!text) {
      Log(LOG_CRIT, "config", "Unable to get editor contents for %s", filename);

      return false;
   }

   FILE *fp = fopen(filename, "w");

   if (!fp) {
      Log(LOG_CRIT, "config", "Unable to open %s for writing: %s", filename, strerror(errno));
      g_free(text);

      return false;
   }

   size_t len = strlen(text);
   size_t written = fwrite(text, 1, len, fp);

   if (written != len) {
      Log(LOG_CRIT, "config", "Failed writing %s: %s", filename, strerror(errno));
      fclose(fp);
      g_free(text);

      return false;
   }

   if (fclose(fp) != 0) {
      Log(LOG_CRIT, "config", "Failed closing %s: %s", filename, strerror(errno));
      g_free(text);

      return false;
   }

   g_free(text);

   ctx->modified = FALSE;

   Log(LOG_DEBUG, "config", "Edits saved for %s", filename);

   return true;
}

typedef enum { FILE_DISCARD, FILE_RELOAD, FILE_APPLY } FileConfirmAction;
/* Save actions are also used by the unsaved-changes confirmation. */
static void on_save_clicked(GtkButton *btn, gpointer user_data);
static void on_save_other_clicked(GtkButton *btn, gpointer user_data);
static void file_confirm_response(RRFloatPanel *panel, gint response, gpointer data) {
   EditorContext *ctx = data;
   FileConfirmAction action = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(rr_floating_panel_widget(panel)), "action"));
   ctx->confirmation = NULL;
   rr_floating_panel_destroy(panel);

   if (action == FILE_DISCARD) {
      /* Cancel keeps unsaved work intact. Saving uses the same path as the
       * editor buttons (including remote-save and config reload behavior). */
      if (response == GTK_RESPONSE_ACCEPT) {
         on_save_clicked(NULL, ctx);
      } else if (response == GTK_RESPONSE_APPLY) {
         on_save_other_clicked(NULL, ctx);
      } else if (response == GTK_RESPONSE_NO) {
         destroy_editor(ctx);
      }
      return;
   }

   if (response == GTK_RESPONSE_YES) {
      apply_config(ctx->filepath);
   }
   if (action != FILE_APPLY) {
      destroy_editor(ctx);
   }
}

static void file_editor_confirm(EditorContext *ctx, FileConfirmAction action, const char *message) {
   if (!ctx || ctx->destroying || ctx->confirmation) {
      return;
   }
   GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;

   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   RRFloatPanel *panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "file-editor-confirm", "File Editor — Confirmation");

   if (!panel) {
      return;
   }
   ctx->confirmation = panel;
   g_object_set_data(G_OBJECT(rr_floating_panel_widget(panel)), "action", GINT_TO_POINTER(action));
   GtkWidget *body = rr_floating_panel_body(panel);
   GtkWidget *label = gtk_label_new(message);
   gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(label), 56);
   gtk_label_set_xalign(GTK_LABEL(label), 0);
   gtk_container_set_border_width(GTK_CONTAINER(body), 12);
   gtk_widget_set_size_request(body, 440, -1);
   gtk_box_pack_start(GTK_BOX(body), label, FALSE, FALSE, 8);
   GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(body), actions, FALSE, FALSE, 4);
   /* add_response packs at the end, so build in reverse visual order. */
   if (action == FILE_DISCARD) {
      rr_floating_panel_add_response(panel, actions, "Save", GTK_RESPONSE_ACCEPT);
      rr_floating_panel_add_response(panel, actions, "Save As", GTK_RESPONSE_APPLY);
      rr_floating_panel_add_response(panel, actions, "Discard", GTK_RESPONSE_NO);
   } else {
      rr_floating_panel_add_response(panel, actions, "Yes", GTK_RESPONSE_YES);
   }
   rr_floating_panel_add_response(panel, actions, "Cancel", GTK_RESPONSE_CANCEL);
   rr_floating_panel_set_response_callback(panel, file_confirm_response, ctx);
   rr_floating_panel_set_modal(panel, TRUE);
   rr_floating_panel_set_never_scroll(panel);
   rr_floating_panel_set_content_sized(panel);
   rr_floating_panel_fit_content(panel);
   rr_floating_panel_present(panel);
}

static void on_save_clicked(GtkButton *btn, gpointer user_data) {
   if (!user_data) {
      return;
   }

   EditorContext *ctx = user_data;

   if (ctx->remote_pending) {
      return;
   }

   if (!save_editor(ctx, ctx->filepath)) {
      return;
   }

   if (ctx->remote_save) {
      ctx->remote_pending = ctx->remote_save(ctx->filepath, ctx->remote_data);
      ctx->modified = !ctx->remote_pending;
      gtk_widget_set_sensitive(ctx->save_button, !ctx->remote_pending);

      return;
   }

   if (!ctx->config_edit) {
      destroy_editor(ctx);

      return;
   }
   char *message = g_strdup_printf("Reload configuration from \"%s\"?", ctx->filepath);
   file_editor_confirm(ctx, FILE_RELOAD, message);
   g_free(message);
}

static void on_save_other_clicked(GtkButton *btn, gpointer user_data) {
   EditorContext *ctx = user_data;

   if (!ctx) {
      return;
   }

   GtkWidget *dialog = gtk_file_chooser_dialog_new("Save As", GTK_WINDOW(main_window), GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL, "_Save",
                                                   GTK_RESPONSE_ACCEPT, NULL);

   gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), TRUE);
   gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), "config.cfg");

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));

      if (filename) {
         if (save_editor(ctx, filename)) {
            /*
             * Save As becomes the new file being edited.
             */
            g_free(ctx->filepath);
            ctx->filepath = g_strdup(filename);

            char *base = g_path_get_basename(ctx->filepath);
            char *new_title = g_strdup_printf("Edit: %s", base);
            g_free(base);
            rr_floating_panel_set_title(ctx->panel, new_title);
            g_free(new_title);

            if (ctx->config_edit) {
               char *message = g_strdup_printf("Apply configuration from \"%s\"?", filename);
               file_editor_confirm(ctx, FILE_APPLY, message);
               g_free(message);
            }
         }

         g_free(filename);
      }
   }

   gtk_widget_destroy(dialog);
}

static void on_discard_clicked(GtkButton *btn, gpointer user_data) {
   EditorContext *ctx = user_data;

   if (!ctx) {
      return;
   }

   if (ctx->modified) {
      file_editor_confirm(ctx, FILE_DISCARD, "You have unsaved changes. Discard them?");

      return;
   }

   Log(LOG_DEBUG, "config", "Edit config closed without saving for %s", ctx->filepath);

   destroy_editor(ctx);
}

static void file_editor_close(gpointer data) {
   on_discard_clicked(NULL, data);
}

static void on_reload_config_button(GtkButton *btn, gpointer user_data) {
   (void)user_data;
   GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(btn));
   GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Reload client configuration", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "Reload _rrclient.cfg", 1, "Reload _DB config", 2, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *explanation = gtk_label_new("rrclient.cfg supplies bootstrap defaults. Saved client.db config values\n"
                                          "normally override them when the client starts.\n\n"
                                          "Reload rrclient.cfg: use the system/user config files without DB\n"
                                          "configuration overrides (does not delete saved values).\n\n"
                                          "Reload DB config: rebuild from rrclient.cfg, then apply saved\n"
                                          "configuration overrides.\n\n"
                                          "Server profiles and themes are loaded from their separate DB tables\n"
                                          "in either case. For startup recovery use --ignore-db-config.");
   gtk_label_set_xalign(GTK_LABEL(explanation), 0);
   gtk_container_set_border_width(GTK_CONTAINER(area), 12);
   gtk_box_pack_start(GTK_BOX(area), explanation, TRUE, TRUE, 0);
   gtk_widget_show_all(area);
   gint choice = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);

   if (choice == 1 || choice == 2) {
      rrclient_config_reload_request_t request = {.from_db = choice == 2};
      rr_event_message_t message = {.name = RRCLIENT_CONFIG_RELOAD_REQUEST, .payload = &request, .length = sizeof(request)};
      event_emit_message(&message);
   }
}

void gui_file_editor_open(const char *filepath) {
   if (!filepath) {
      return;
   }

   if (active_editor) {
      rr_floating_panel_present(active_editor->panel);

      return;
   }
   GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;

   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }

   Log(LOG_DEBUG, "gtk.file-editor", "Opening %s for editing", filepath);

   EditorContext *ctx = g_malloc0(sizeof(EditorContext));
   active_editor = ctx;
   ctx->filepath = g_strdup(filepath);
   ctx->modified = FALSE;

   ctx->panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "file-editor", "File Editor");

   if (!ctx->panel) {
      active_editor = NULL;
      g_free(ctx->filepath);
      g_free(ctx);

      return;
   }
   rr_floating_panel_set_floating_only(ctx->panel);
   rr_floating_panel_enable_maximize(ctx->panel, TRUE);
   rr_floating_panel_set_initial_centered(ctx->panel, TRUE);
   rr_floating_panel_set_resizable(ctx->panel, TRUE);
   /* Size only on first use: saved geometry takes precedence. */
   gint view_w = gtk_widget_get_allocated_width(root);
   gint view_h = gtk_widget_get_allocated_height(root);
   GdkDisplay *display = gtk_widget_get_display(root);
   GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
   if (!monitor && display && gdk_display_get_n_monitors(display) > 0) {
      monitor = gdk_display_get_monitor(display, 0);
   }
   if (monitor && (view_w < 200 || view_h < 200)) {
      GdkRectangle workarea = {0};
      gdk_monitor_get_workarea(monitor, &workarea);
      if (view_w < 200) {
         view_w = workarea.width;
      }
      if (view_h < 200) {
         view_h = workarea.height;
      }
   }
   if (view_w < 200) {
      view_w = 1024;
   }
   if (view_h < 200) {
      view_h = 768;
   }
   rr_floating_panel_set_default_dimensions(ctx->panel, MAX(320, (view_w * 80) / 100), MAX(240, (view_h * 80) / 100));
   GtkWidget *window = rr_floating_panel_widget(ctx->panel);
   ctx->window = window;
   g_object_set_data(G_OBJECT(window), "rr-editor-context", ctx);
   g_signal_connect(window, "destroy", G_CALLBACK(editor_destroyed), ctx);
   rr_floating_panel_set_close_callback(ctx->panel, file_editor_close, ctx);
   char *basename = g_path_get_basename(filepath);
   char *panel_title = g_strdup_printf("Edit: %s", basename);
   g_free(basename);
   rr_floating_panel_set_title(ctx->panel, panel_title);
   g_free(panel_title);
   GtkWidget *vbox = rr_floating_panel_body(ctx->panel);
   gtk_widget_set_size_request(vbox, 320, 220);

   GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
   gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);

   GtkWidget *textview = gtk_text_view_new();
   ctx->textview = textview;
   gtk_container_add(GTK_CONTAINER(scrolled), textview);

   ctx->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textview));
   g_object_ref(ctx->buffer);
   g_signal_connect(ctx->buffer, "changed", G_CALLBACK(on_buffer_changed), ctx);
   editor_syntax_init(ctx);
   if (ctx->syntax_rrs) {
      ctx->syntax_status = gtk_label_new("Checking RustyScript structure…");
      rr_gtk_status_watch(ctx->syntax_status,"gtk.file-editor",LOG_CRAZY);
      gtk_label_set_xalign(GTK_LABEL(ctx->syntax_status), 0);
      gtk_label_set_selectable(GTK_LABEL(ctx->syntax_status), TRUE);
      gtk_box_pack_start(GTK_BOX(vbox), ctx->syntax_status, FALSE, FALSE, 2);
      ctx->signature_status = gtk_label_new("");
      rr_gtk_status_watch(ctx->signature_status,"gtk.file-editor",LOG_CRAZY);
      gtk_label_set_xalign(GTK_LABEL(ctx->signature_status), 0);
      gtk_label_set_selectable(GTK_LABEL(ctx->signature_status), TRUE);
      gtk_box_pack_start(GTK_BOX(vbox), ctx->signature_status, FALSE, FALSE, 2);
   }
   g_signal_connect(textview, "key-press-event", G_CALLBACK(editor_completion_key), ctx);
   g_signal_connect(textview, "key-press-event", G_CALLBACK(editor_action_indent_selection), ctx);
   g_signal_connect(textview, "key-release-event", G_CALLBACK(editor_completion_key_released), ctx);

   /*
    * Load the existing configuration.
    */
   FILE *fp = fopen(filepath, "r");

   if (fp) {
      if (fseek(fp, 0, SEEK_END) != 0) {
         Log(LOG_CRIT, "config.edit", "fseek() failed for %s: %s", filepath, strerror(errno));

         fclose(fp);
         destroy_editor(ctx);

         return;
      }

      long len = ftell(fp);

      if (len < 0) {
         Log(LOG_CRIT, "config.edit", "ftell() failed for %s: %s", filepath, strerror(errno));

         fclose(fp);
         destroy_editor(ctx);

         return;
      }

      rewind(fp);

      char *buf = malloc((size_t)len + 1);

      if (!buf) {
         fprintf(stderr, "OOM in gui_file_editor_open!\n");
         Log(LOG_CRIT, "config.edit", "OOM reading %s", filepath);
         //         abort();
         fclose(fp);
         destroy_editor(ctx);

         return;
      }

      size_t nread = fread(buf, 1, (size_t)len, fp);

      if (nread != (size_t)len) {
         if (ferror(fp)) {
            Log(LOG_CRIT, "config.edit", "fread() failed for %s: %s", filepath, strerror(errno));
         } else {
            Log(LOG_CRIT, "config.edit",
                "Unexpected EOF reading %s "
                "(%zu/%ld bytes)",
                filepath, nread, len);
         }

         free(buf);
         fclose(fp);
         destroy_editor(ctx);

         return;
      }

      buf[nread] = '\0';

      /*
       * Config files are limited to a reasonable size, so the gint conversion is safe here.
       */
      gtk_text_buffer_set_text(ctx->buffer, buf, (gint)nread);

      free(buf);
      fclose(fp);

      /*
       * gtk_text_buffer_set_text() emits "changed". Loading the file doesn't count as an edit.
       */
      ctx->modified = FALSE;
   }

   GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(vbox), hbox, FALSE, FALSE, 3);

   if (ctx->syntax_rrs || ctx->syntax_cfg) {
      GtkWidget *validate = gtk_button_new_with_label("Validate");
      gtk_widget_set_tooltip_text(validate, "Check syntax without executing or saving this file");
      gtk_box_pack_start(GTK_BOX(hbox), validate, FALSE, FALSE, 0);
      g_signal_connect(validate, "clicked", G_CALLBACK(editor_action_validate), ctx);
      GtkWidget *copy_errors = gtk_button_new_with_label("Copy Errors");
      gtk_widget_set_tooltip_text(copy_errors,
         "Copy the full script filename, validation status and diagnostics to the clipboard");
      gtk_box_pack_start(GTK_BOX(hbox), copy_errors, FALSE, FALSE, 0);
      g_signal_connect(copy_errors, "clicked", G_CALLBACK(editor_copy_errors_clicked), ctx);
      if (ctx->syntax_rrs) {
         GtkWidget *indent = gtk_button_new_with_label("Indent");
         gtk_widget_set_tooltip_text(indent, "Reindent RustyScript blocks using four spaces; select lines and press Tab/Shift+Tab for manual indent");
         gtk_box_pack_start(GTK_BOX(hbox), indent, FALSE, FALSE, 0);
         g_signal_connect(indent, "clicked", G_CALLBACK(editor_action_indent), ctx);
      }
   }

   GtkWidget *btn_save = gtk_button_new_with_label("Save");
   ctx->save_button = btn_save;
   GtkWidget *btn_save_as = gtk_button_new_with_label("Save As");
   ctx->save_as = btn_save_as;
   GtkWidget *btn_discard = gtk_button_new_with_label("Discard");

   gtk_box_pack_end(GTK_BOX(hbox), btn_discard, FALSE, FALSE, 0);
   gtk_box_pack_end(GTK_BOX(hbox), btn_save_as, FALSE, FALSE, 0);
   gtk_box_pack_end(GTK_BOX(hbox), btn_save, FALSE, FALSE, 0);

   g_signal_connect(btn_save, "clicked", G_CALLBACK(on_save_clicked), ctx);
   g_signal_connect(btn_save_as, "clicked", G_CALLBACK(on_save_other_clicked), ctx);
   g_signal_connect(btn_discard, "clicked", G_CALLBACK(on_discard_clicked), ctx);
   if (ctx->syntax_rrs || ctx->syntax_cfg) {
      ctx->action_status = gtk_label_new("");
      rr_gtk_status_watch(ctx->action_status,"gtk.file-editor",LOG_INFO);
      gtk_label_set_xalign(GTK_LABEL(ctx->action_status), 0);
      gtk_label_set_selectable(GTK_LABEL(ctx->action_status), TRUE);
      gtk_label_set_ellipsize(GTK_LABEL(ctx->action_status), PANGO_ELLIPSIZE_END);
      gtk_box_pack_start(GTK_BOX(vbox), ctx->action_status, FALSE, FALSE, 2);
   }
   rr_floating_panel_present(ctx->panel);
}

/* Attach a close hook only to a newly opened editor, never another file. */
bool gui_file_editor_open_notify(const char *filepath, GDestroyNotify notify, gpointer data) {
   if (active_editor) {
      rr_floating_panel_present(active_editor->panel);
      return false;
   }
   gui_file_editor_open(filepath);
   if (!active_editor) {
      return false;
   }
   active_editor->close_notify = notify;
   active_editor->close_data = data;
   return true;
}

void gui_file_editor_open_at(const char *filepath, unsigned line, unsigned column) {
   if (!filepath) {
      return;
   }
   gui_file_editor_open(filepath);
   /* Don't jump in an unrelated editor if a different file is being edited. */
   if (!active_editor || !active_editor->textview || g_strcmp0(active_editor->filepath, filepath)) {
      return;
   }
   if (!line) {
      return;
   }
   GtkTextBuffer *buffer = active_editor->buffer;
   gint last = gtk_text_buffer_get_line_count(buffer);
   GtkTextIter iter;
   gtk_text_buffer_get_iter_at_line(buffer, &iter, MIN((gint)line - 1, MAX(0, last - 1)));
   gint chars = gtk_text_iter_get_chars_in_line(&iter);
   if (column > 1) {
      gtk_text_iter_forward_chars(&iter, MIN((gint)column - 1, chars));
   }
   gtk_text_buffer_place_cursor(buffer, &iter);
   gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(active_editor->textview), &iter, 0.25, FALSE, 0, 0);
   gtk_widget_grab_focus(active_editor->textview);
}

void gui_file_editor_highlight_diagnostic(const char *filepath, unsigned line, unsigned column) {
   gui_file_editor_open_at(filepath, line, column);
   if (!active_editor || !active_editor->buffer || !line || g_strcmp0(active_editor->filepath, filepath)) {
      return;
   }
   active_editor->diagnostic_line = line;
   /* Re-render tags without invalidating the buffer or marking it modified. */
   if (active_editor->syntax_timeout) {
      g_source_remove(active_editor->syntax_timeout);
      active_editor->syntax_timeout = 0;
   }
   editor_syntax_refresh(active_editor);
}

void gui_file_editor_open_config(const char *filepath) {
   if (active_editor) {
      gui_file_editor_open(filepath);

      return;
   }
   gui_file_editor_open(filepath);

   if (active_editor) {
      active_editor->config_edit = TRUE;
   }
}

/////////////////////////////
// Config tab in tab strip //
/////////////////////////////
extern const char *config_file;

static void on_fullscreen_button(GtkButton *button, gpointer user_data) {
   (void)button;
   gui_fullscreen_toggle();
}

static GtkWidget *config_action_button(const gchar *label, const gchar *icon, const gchar *tooltip) {
   GtkWidget *button = gtk_button_new_with_label(label);
   gtk_button_set_image(GTK_BUTTON(button), rr_icon_new(!strcmp(icon, "document-save-symbolic")         ? "save"
                                                        : !strcmp(icon, "view-refresh-symbolic")        ? "refresh"
                                                        : !strcmp(icon, "document-properties-symbolic") ? "database"
                                                        : !strcmp(icon, "document-save-as-symbolic")    ? "backup"
                                                        : !strcmp(icon, "document-open-symbolic")       ? "open"
                                                        : !strcmp(icon, "view-list-symbolic")           ? "list"
                                                        : !strcmp(icon, "channels")                     ? "channels"
                                                        : !strcmp(icon, "view-fullscreen-symbolic")     ? "fullscreen"
                                                                                                        : "settings"));
   gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
   gtk_widget_set_tooltip_text(button, tooltip);

   return button;
}

gboolean gtk_pipeline_editor_apply_output(GtkWidget *parent, const gchar *output, gchar **error_message) {
   dict *edited = json2dict(output);

   if (!edited) {
      *error_message = g_strdup("The pipeline editor returned invalid JSON.");

      return FALSE;
   }
   int count = dict_get_int(edited, "pipelines.count", -1);

   if (count < 0 || count > 512) {
      *error_message = g_strdup("The pipeline editor returned an invalid pipeline count.");
      dict_free(edited);

      return FALSE;
   }
   GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   dict *updates = dict_new();
   gboolean ok = ids != NULL && updates != NULL;

   if (!ok) {
      *error_message = g_strdup("Cannot allocate pipeline configuration updates.");
   }

   for (int i = 0; ok && i < count; i++) {
      gchar *id_key = g_strdup_printf("pipelines.%d.id", i);
      gchar *launch_key = g_strdup_printf("pipelines.%d.launch", i);
      const gchar *id = dict_get(edited, id_key, NULL);
      const gchar *launch = dict_get(edited, launch_key, NULL);
      gboolean valid = id && *id && launch && *launch;

      for (const gchar *p = id; valid && *p; p++) {
         if (g_ascii_isspace(*p) || *p == '=' || *p == '[' || *p == ']' || *p == '\n' || *p == '\r') {
            valid = FALSE;
         }
      }

      if (!valid || g_hash_table_contains(ids, id)) {
         *error_message = g_strdup_printf("The pipeline editor returned an invalid or duplicate pipeline at entry %d.", i);
         ok = FALSE;
      } else {
         g_hash_table_add(ids, g_strdup(id));
         gchar *config_key = g_strdup_printf("pipeline:%s", id);

         if (!config_key || dict_add(updates, config_key, launch)) {
            *error_message = g_strdup_printf("Could not stage pipeline '%s' for client configuration.", id);
            ok = FALSE;
         }
         g_free(config_key);
      }
      g_free(id_key);
      g_free(launch_key);
   }

   if (ok && dict_merge(cfg, updates)) {
      *error_message = g_strdup("Could not apply pipeline updates to client configuration.");
      ok = FALSE;
   }

   if (ok) {
      rrclient_config_mark_dirty();
      GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(parent), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
                                                 "Pipelines updated. Click Save Config to persist the changes.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   }

   if (ids) {
      g_hash_table_unref(ids);
   }
   dict_free(updates);
   dict_free(edited);

   return ok;
}

static void on_save_config_button(GtkButton *button, gpointer user_data) {
   (void)user_data;
   GtkWindow *parent = GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(button)));

   if (!rrclient_config_save()) {
      GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "Unable to save configuration to client.db");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);

      return;
   }
   Log(LOG_INFO, "gtk.config", "Configuration saved to client.db");
}

/* Theme controls edit the active configuration, not a second shadow copy. */
typedef struct theme_field {
   const defconfig_t *definition;
   GtkWidget *value;
} theme_field_t;

static void theme_field_free(gpointer data) {
   g_free(data);
}

static void theme_field_changed(GtkEditable *editable, gpointer data) {
   theme_field_t *field = data;

   if (g_object_get_data(G_OBJECT(editable), "theme-refresh")) {
      return;
   }
   const char *value = gtk_entry_get_text(GTK_ENTRY(editable));

   if (!cfg_set_value(field->definition->key, value)) {
      return;
   }
   if (g_str_has_prefix(field->definition->key, "theme.map.")) {
      rr_gtk_map_theme_refresh();
   }
   if (g_str_has_prefix(field->definition->key, "theme.patchbay.") || g_str_has_prefix(field->definition->key, "theme.rackbay.")) {
      gtk_audio_routing_theme_refresh();
   }
   const char *selected = cfg_get("theme");

   if (selected && *selected && strcmp(selected, "Stock")) {
      char *key = g_strdup_printf("theme:%s.%s", selected, field->definition->key + strlen("theme."));
      dict_add(cfg, key, value);
      rrclient_database_theme_set(selected, field->definition->key + strlen("theme."), value);
      g_free(key);
   }
}

static void theme_field_reset(GtkButton *button, gpointer data) {
   (void)button;
   theme_field_t *field = data;
   gtk_entry_set_text(GTK_ENTRY(field->value),
                      g_str_has_prefix(field->definition->key, "theme.map.") ? "" : (field->definition->val ? field->definition->val : ""));
}

static void theme_field_pick(GtkButton *button, gpointer data) {
   theme_field_t *field = data;
   GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
   if (g_str_has_suffix(field->definition->key, ".label.font")) {
      GtkWidget *dialog = gtk_font_chooser_dialog_new("Choose label font", parent);
      const char *current = gtk_entry_get_text(GTK_ENTRY(field->value));
      if (current && *current) {
         gtk_font_chooser_set_font(GTK_FONT_CHOOSER(dialog), current);
      }
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
         char *font = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(dialog));
         if (font) {
            gtk_entry_set_text(GTK_ENTRY(field->value), font);
            g_free(font);
         }
      }
      gtk_widget_destroy(dialog);
      return;
   }
   GtkWidget *dialog = gtk_color_chooser_dialog_new("Theme color", parent);

   gboolean map_color = g_str_has_prefix(field->definition->key, "theme.map.") || g_str_has_suffix(field->definition->key, ".label.tape") ||
                        g_str_has_suffix(field->definition->key, ".label.ink");
   if (map_color) {
      GdkRGBA current;
      if (gdk_rgba_parse(&current, gtk_entry_get_text(GTK_ENTRY(field->value)))) {
         gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &current);
      }
   }
   /* Map controls use normal CSS hex; IRC fields retain their control prefix. */
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
      GdkRGBA chosen;
      gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &chosen);
      char encoded[12];
      snprintf(encoded, sizeof(encoded), map_color ? "#%02X%02X%02X" : "\\004%02X%02X%02X", (unsigned)(chosen.red * 255.0 + .5),
               (unsigned)(chosen.green * 255.0 + .5), (unsigned)(chosen.blue * 255.0 + .5));
      gtk_entry_set_text(GTK_ENTRY(field->value), encoded);
   }
   gtk_widget_destroy(dialog);
}

static void theme_selected(GtkComboBox *combo, gpointer data) {
   GtkWidget *list = GTK_WIDGET(data);
   const char *name = gtk_combo_box_get_active_id(combo);

   if (!name || !cfg_set_value("theme", name)) {
      return;
   }
   rrclient_theme_apply();
   rr_gtk_map_theme_refresh();
   gtk_audio_routing_theme_refresh();
   rrclient_config_mark_dirty();
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));

   for (GList *row = rows; row; row = row->next) {
      theme_field_t *field = g_object_get_data(G_OBJECT(row->data), "theme-field");

      if (!field) {
         continue;
      }
      const char *val = cfg_get(field->definition->key);
      g_object_set_data(G_OBJECT(field->value), "theme-refresh", GINT_TO_POINTER(1));
      gtk_entry_set_text(GTK_ENTRY(field->value), val ? val : "");
      g_object_set_data(G_OBJECT(field->value), "theme-refresh", NULL);
   }

   g_list_free(rows);
}

/* Save the visible active colors under an editable named theme. A changed name creates a new named theme rather than silently deleting the previous one. */
static void theme_save_clicked(GtkButton *button, gpointer user_data) {
   GtkWidget *chooser = GTK_WIDGET(user_data);
   const char *current = gtk_combo_box_get_active_id(GTK_COMBO_BOX(chooser));
   GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Save Theme", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                   "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
   gtk_entry_set_text(GTK_ENTRY(entry), current ? current : "Stock");
   gtk_widget_set_margin_start(entry, 12);
   gtk_widget_set_margin_end(entry, 12);
   gtk_widget_set_margin_top(entry, 12);
   gtk_widget_set_margin_bottom(entry, 12);
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry);
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
   gtk_widget_show(entry);

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *entered = gtk_entry_get_text(GTK_ENTRY(entry));
      char *name = g_strdup(entered);
      g_strstrip(name);

      if (!*name || !strcmp(name, "Stock") || strchr(name, '.') || strchr(name, ':') || strchr(name, '[') || strchr(name, ']') || strchr(name, '\n') ||
          strchr(name, '\r')) {
         GtkWidget *error = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                                   "Enter a theme name other than Stock, without dots, colons, brackets or line breaks.");
         gtk_dialog_run(GTK_DIALOG(error));
         gtk_widget_destroy(error);
      } else {
         gboolean ok = TRUE;

         for (const defconfig_t *def = defcfg; def->key; ++def) {
            if (!g_str_has_prefix(def->key, "theme.")) {
               continue;
            }
            const char *value = cfg_get(def->key);
            char *key = g_strdup_printf("theme:%s.%s", name, def->key + 6);

            if (dict_add(cfg, key, value ? value : "") != 0 || !rrclient_database_theme_set(name, def->key + 6, value ? value : "")) {
               ok = FALSE;
            }
            g_free(key);
         }

         if (ok) {
            cfg_set_value("theme", name);
            rrclient_config_mark_dirty();
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(chooser), name, name);
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(chooser), name);
         } else {
            GtkWidget *error = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                                      "Unable to save theme to the database.");
            gtk_dialog_run(GTK_DIALOG(error));
            gtk_widget_destroy(error);
         }
      }
      g_free(name);
   }
   gtk_widget_destroy(dialog);
}

static GtkWidget *cfg_theme_panel(void) {
   GtkWidget *container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(container), 8);
   GtkWidget *description = gtk_label_new("Live theme settings (stored in the active configuration). Save Config to persist changes.");
   gtk_label_set_xalign(GTK_LABEL(description), 0);
   gtk_box_pack_start(GTK_BOX(container), description, FALSE, FALSE, 0);
   GtkWidget *chooser_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(container), chooser_row, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(chooser_row), gtk_label_new("Theme:"), FALSE, FALSE, 0);
   GtkWidget *chooser = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(chooser), "Stock", "Stock");
   const char *key;
   char *value;
   int index = 0;
   GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   while ((index = dict_enumerate(cfg, index, &key, &value)) >= 0) {
      if (!g_str_has_prefix(key, "theme:")) {
         continue;
      }
      const char *start = key + strlen("theme:");
      const char *dot = strchr(start, '.');

      if (!dot || dot == start) {
         continue;
      }
      char *name = g_strndup(start, dot - start);

      if (g_hash_table_add(seen, name)) {
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(chooser), name, name);
      }
   }
   g_hash_table_destroy(seen);
   const char *selected = cfg_get("theme");

   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(chooser), selected ? selected : "Stock")) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(chooser), "Stock");
   }
   gtk_box_pack_start(GTK_BOX(chooser_row), chooser, FALSE, FALSE, 0);
   GtkWidget *save_theme = gtk_button_new_with_label("Save Theme…");
   g_signal_connect(save_theme, "clicked", G_CALLBACK(theme_save_clicked), chooser);
   gtk_box_pack_start(GTK_BOX(chooser_row), save_theme, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_box_pack_start(GTK_BOX(container), scroll, TRUE, TRUE, 0);
   GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_add(GTK_CONTAINER(scroll), list);
   g_signal_connect(chooser, "changed", G_CALLBACK(theme_selected), list);

   for (const defconfig_t *def = defcfg; def->key; ++def) {
      if (!g_str_has_prefix(def->key, "theme.")) {
         continue;
      }
      theme_field_t *field = g_new0(theme_field_t, 1);
      field->definition = def;
      GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      if (!strcmp(def->key, "theme.patchbay.label.font") || !strcmp(def->key, "theme.rackbay.label.font")) {
         GtkWidget *heading = gtk_label_new(!strcmp(def->key, "theme.patchbay.label.font") ? "PatchBay — Label Maker" : "RackBay — Label Maker");
         gtk_label_set_xalign(GTK_LABEL(heading), 0);
         gtk_widget_set_margin_top(heading, 12);
         gtk_box_pack_start(GTK_BOX(list), heading, FALSE, FALSE, 0);
      }
      if (!strcmp(def->key, "theme.map.light.water") || !strcmp(def->key, "theme.map.dark.water")) {
         gboolean is_dark = strstr(def->key, ".dark.") != NULL;
         GtkWidget *heading = gtk_label_new(is_dark ? "Map Colors — Dark" : "Map Colors — Light");
         gtk_label_set_xalign(GTK_LABEL(heading), 0);
         gtk_widget_set_margin_top(heading, 12);
         gtk_box_pack_start(GTK_BOX(list), heading, FALSE, FALSE, 0);
      }
      gtk_box_pack_start(GTK_BOX(list), row, FALSE, FALSE, 0);
      gboolean is_map = g_str_has_prefix(def->key, "theme.map.");
      const char *caption = def->key;
      char *map_caption = NULL;
      if (is_map) {
         const char *colon = strstr(def->help, ": ");
         map_caption = g_strdup(colon ? colon + 2 : def->key);
         char *suffix = strstr(map_caption, " (#RRGGBB");
         if (suffix) {
            *suffix = 0;
         }
         caption = map_caption;
      }
      GtkWidget *label = gtk_label_new(caption);
      g_free(map_caption);
      gtk_widget_set_size_request(label, 200, -1);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_widget_set_tooltip_text(label, def->help);
      gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
      field->value = gtk_entry_new();
      gtk_entry_set_text(GTK_ENTRY(field->value), cfg_get(def->key) ? cfg_get(def->key) : "");
      gtk_widget_set_hexpand(field->value, TRUE);
      gtk_box_pack_start(GTK_BOX(row), field->value, TRUE, TRUE, 0);
      g_object_set_data_full(G_OBJECT(row), "theme-field", field, theme_field_free);
      GtkWidget *pick = gtk_button_new_with_label(
         g_str_has_suffix(def->key, ".label.font")                                                                                           ? "Font…"
         : g_str_has_prefix(def->key, "theme.map.") || g_str_has_suffix(def->key, ".label.tape") || g_str_has_suffix(def->key, ".label.ink") ? "Choose…"
                                                                                                                                             : "Palette…");
      g_signal_connect(pick, "clicked", G_CALLBACK(theme_field_pick), field);
      gtk_box_pack_start(GTK_BOX(row), pick, FALSE, FALSE, 0);
      GtkWidget *reset = gtk_button_new_with_label(g_str_has_prefix(def->key, "theme.map.") ? "Auto" : "Reset");
      g_signal_connect(reset, "clicked", G_CALLBACK(theme_field_reset), field);
      gtk_box_pack_start(GTK_BOX(row), reset, FALSE, FALSE, 0);
      g_signal_connect(field->value, "changed", G_CALLBACK(theme_field_changed), field);
   }

   return container;
}

/* Backup requests are handled on the core event domain, never on GTK's thread. Neither the password nor decrypted database crosses back to GTK. */
static void gtk_backup_feedback(const rr_event_message_t *message, void *user) {
   (void)user;

   if (!message || !message->payload || message->length != sizeof(rrclient_backup_result_t)) {
      return;
   }
   const rrclient_backup_result_t *result = message->payload;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, result->ok ? GTK_MESSAGE_INFO : GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                              "%s", result->message);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}

static void gtk_backup_alert(const char *message) {
   GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE, "%s", message);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}

/* Compact directory/file picker for .rrbk files, sized to fit small screens.
 * Directory entry supports arbitrary paths; file entry supports pasted paths. */
typedef struct {
   GtkWidget *dialog, *folder, *filename, *list;
} backup_pick_t;
static void backup_pick_scan(backup_pick_t *p) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(p->list));
   for (GList *it = rows; it; it = it->next) {
      gtk_widget_destroy(GTK_WIDGET(it->data));
   }
   g_list_free(rows);
   const char *folder = gtk_entry_get_text(GTK_ENTRY(p->folder));
   GDir *dir = g_dir_open(folder, 0, NULL);
   if (!dir) {
      return;
   }
   const char *name;
   while ((name = g_dir_read_name(dir))) {
      if (!strcmp(name, ".") || !strcmp(name, "..")) {
         continue;
      }
      char *path = g_build_filename(folder, name, NULL);
      bool is_dir = g_file_test(path, G_FILE_TEST_IS_DIR);
      if (is_dir || (g_str_has_suffix(name, ".rrbk") && g_file_test(path, G_FILE_TEST_IS_REGULAR))) {
         GtkWidget *row = gtk_list_box_row_new();
         char *label = g_strdup_printf("%s %s", is_dir ? "[DIR]" : "     ", name);
         GtkWidget *text = gtk_label_new(label);
         gtk_label_set_xalign(GTK_LABEL(text), 0);
         gtk_widget_set_margin_start(text, 6);
         gtk_container_add(GTK_CONTAINER(row), text);
         g_object_set_data_full(G_OBJECT(row), "file-path", g_strdup(path), g_free);
         g_object_set_data(G_OBJECT(row), "is-dir", GINT_TO_POINTER(is_dir));
         gtk_container_add(GTK_CONTAINER(p->list), row);
         g_free(label);
      }
      g_free(path);
   }
   g_dir_close(dir);
   gtk_widget_show_all(p->list);
}
static void backup_pick_go(GtkWidget *entry, gpointer data) {
   (void)entry;
   backup_pick_scan(data);
}
static void backup_pick_up(GtkButton *button, gpointer data) {
   (void)button;
   backup_pick_t *p = data;
   char *parent = g_path_get_dirname(gtk_entry_get_text(GTK_ENTRY(p->folder)));
   gtk_entry_set_text(GTK_ENTRY(p->folder), parent);
   gtk_entry_set_text(GTK_ENTRY(p->filename), "");
   backup_pick_scan(p);
   g_free(parent);
}
static void backup_pick_select(GtkListBox *list, GtkListBoxRow *row, gpointer data) {
   (void)list;
   backup_pick_t *p = data;
   if (row && !GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "is-dir"))) {
      gtk_entry_set_text(GTK_ENTRY(p->filename), g_object_get_data(G_OBJECT(row), "file-path"));
   }
}
static void backup_pick_activate(GtkListBox *list, GtkListBoxRow *row, gpointer data) {
   (void)list;
   backup_pick_t *p = data;
   const char *path = g_object_get_data(G_OBJECT(row), "file-path");
   if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "is-dir"))) {
      gtk_entry_set_text(GTK_ENTRY(p->folder), path);
      gtk_entry_set_text(GTK_ENTRY(p->filename), "");
      backup_pick_scan(p);
   } else {
      gtk_entry_set_text(GTK_ENTRY(p->filename), path);
      gtk_dialog_response(GTK_DIALOG(p->dialog), GTK_RESPONSE_ACCEPT);
   }
}
static char *backup_choose_import_file(void) {
   backup_pick_t p = {0};
   p.dialog = gtk_dialog_new_with_buttons("Select Encrypted RustyRig Backup", GTK_WINDOW(main_window), GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL,
                                          "_Open", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(p.dialog));
   gtk_container_set_border_width(GTK_CONTAINER(box), 8);
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Folder:"), FALSE, FALSE, 0);
   p.folder = gtk_entry_new();
   const char *downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
   gtk_entry_set_text(GTK_ENTRY(p.folder), downloads ? downloads : g_get_home_dir());
   gtk_box_pack_start(GTK_BOX(row), p.folder, TRUE, TRUE, 0);
   GtkWidget *go = gtk_button_new_with_label("Go");
   gtk_box_pack_start(GTK_BOX(row), go, FALSE, FALSE, 0);
   GtkWidget *up = gtk_button_new_with_label("Up");
   gtk_box_pack_start(GTK_BOX(row), up, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 4);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   p.list = gtk_list_box_new();
   gtk_container_add(GTK_CONTAINER(scroll), p.list);
   gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 3);
   p.filename = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(p.filename), "Select or paste an absolute .rrbk path");
   gtk_box_pack_start(GTK_BOX(box), p.filename, FALSE, FALSE, 3);
   g_signal_connect(p.folder, "activate", G_CALLBACK(backup_pick_go), &p);
   g_signal_connect(go, "clicked", G_CALLBACK(backup_pick_go), &p);
   g_signal_connect(up, "clicked", G_CALLBACK(backup_pick_up), &p);
   g_signal_connect(p.list, "row-selected", G_CALLBACK(backup_pick_select), &p);
   g_signal_connect(p.list, "row-activated", G_CALLBACK(backup_pick_activate), &p);
   GdkDisplay *display = gtk_widget_get_display(p.dialog);
   GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
   GdkRectangle rect = {0, 0, 640, 480};
   if (monitor) {
      gdk_monitor_get_workarea(monitor, &rect);
   }
   gtk_window_set_default_size(GTK_WINDOW(p.dialog), MIN(520, MAX(290, rect.width - 50)), MIN(410, MAX(220, rect.height - 90)));
   backup_pick_scan(&p);
   gtk_widget_show_all(p.dialog);
   char *path = NULL;
   while (gtk_dialog_run(GTK_DIALOG(p.dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *name = gtk_entry_get_text(GTK_ENTRY(p.filename));
      if (g_path_is_absolute(name) && g_str_has_suffix(name, ".rrbk") && g_file_test(name, G_FILE_TEST_IS_REGULAR)) {
         path = g_strdup(name);
         break;
      }
      gtk_backup_alert("Select an existing .rrbk file or enter its full path.");
   }
   gtk_widget_destroy(p.dialog);
   return path;
}

/* Schema-versioned portable JSON only: no SQLite pages, private keys,
 * passwords, session state or raw config dump. Imports merge selected sections. */
typedef struct {
   char action;
   char value[1024], state[128];
   char sections;
} PortableDirectoryMutation;
static void gtk_portable_json_action(GtkButton *button, gpointer unused) {
   (void)unused;
   gboolean importing = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "portable-import")) != 0;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons(importing ? "Import Settings JSON" : "Export Settings JSON", GTK_WINDOW(main_window),
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Continue", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *items[4];
   const char *names[] = {"SDR Favorites", "Favorites folders and assignments", "Audio device selection and sample rates", "Theme preference"};
   for (guint i = 0; i < G_N_ELEMENTS(items); i++) {
      items[i] = gtk_check_button_new_with_label(names[i]);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(items[i]), i < 2);
      gtk_box_pack_start(GTK_BOX(box), items[i], FALSE, FALSE, 4);
   }
   GtkWidget *notice = gtk_label_new("Portable settings JSON: merges selected categories without replacing client.db. "
                                     "No private keys, passwords, or radio login credentials are exported. "
                                     "Audio devices and theme may require a restart after import.");
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   gtk_box_pack_start(GTK_BOX(box), notice, FALSE, FALSE, 8);
   gtk_widget_show_all(dialog);
   gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   unsigned sections = 0;
   if (accepted) {
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(items[0]))) {
         sections |= RR_SETTINGS_FAVORITES;
      }
      if ((sections & RR_SETTINGS_FAVORITES) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(items[1]))) {
         sections |= RR_SETTINGS_FAVORITE_GROUPS;
      }
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(items[2]))) {
         sections |= RR_SETTINGS_AUDIO_DEVICES;
      }
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(items[3]))) {
         sections |= RR_SETTINGS_THEME;
      }
   }
   gtk_widget_destroy(dialog);
   if (!accepted) {
      return;
   }
   if (!sections) {
      gtk_backup_alert("Select at least one category.");
      return;
   }
   GtkWidget *chooser = gtk_file_chooser_dialog_new(importing ? "Import RustyRig JSON Settings" : "Export RustyRig JSON Settings", GTK_WINDOW(main_window),
                                                    importing ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL,
                                                    importing ? "_Import" : "_Export", GTK_RESPONSE_ACCEPT, NULL);
   if (!importing) {
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), "rustyrig-settings.json");
      gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
   }
   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
      if (path && strlen(path) < sizeof(((PortableDirectoryMutation *)0)->value)) {
         PortableDirectoryMutation req = {0};
         req.action = importing ? 'J' : 'E';
         req.sections = (char)sections;
         g_strlcpy(req.value, path, sizeof(req.value));
         rr_event_message_t message = {.name = "client.receiver.directory.mutate", .payload = &req, .length = sizeof(req)};
         event_emit_message(&message);
      } else {
         gtk_backup_alert("JSON settings filename is too long.");
      }
      g_free(path);
   }
   gtk_widget_destroy(chooser);
}
static void gtk_portable_json_feedback(const char *event, const char *payload, rrconn_t *conn, void *unused) {
   (void)event;
   (void)conn;
   (void)unused;
   if (payload) {
      gtk_backup_alert(payload);
   }
}
static void gtk_backup_action(GtkButton *unused, gpointer user_data) {
   (void)unused;
   bool importing = GPOINTER_TO_INT(user_data) != 0;
   /* Import is a file operation first: choose a real OS file before asking for secrets or replacing any database state. */
   char *import_path = NULL;

   if (importing) {
      import_path = backup_choose_import_file();

      if (!import_path) {
         return;
      }
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons(importing ? "Import Encrypted Backup" : "Backup RustyRig", GTK_WINDOW(main_window), GTK_DIALOG_MODAL,
                                                   "_Cancel", GTK_RESPONSE_CANCEL, importing ? "_Import" : "_Continue", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *choice = gtk_combo_box_text_new();

   if (!importing) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(choice), "Database (SQL) only");
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(choice), "Database (SQL) + all private identities");
      gtk_combo_box_set_active(GTK_COMBO_BOX(choice), 1);
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Backup contents:"), FALSE, FALSE, 5);
      gtk_box_pack_start(GTK_BOX(box), choice, FALSE, FALSE, 5);
   } else {
      GtkWidget *warning =
         gtk_label_new("Import replaces the client database. Existing private key files will never be overwritten. Restart RustyRig after importing.");
      gtk_label_set_line_wrap(GTK_LABEL(warning), TRUE);
      gtk_box_pack_start(GTK_BOX(box), warning, FALSE, FALSE, 5);
   }
   GtkWidget *password = gtk_entry_new();
   gtk_entry_set_visibility(GTK_ENTRY(password), FALSE);
   gtk_entry_set_input_purpose(GTK_ENTRY(password), GTK_INPUT_PURPOSE_PASSWORD);
   gtk_entry_set_placeholder_text(GTK_ENTRY(password), "Backup password (required)");
   gtk_box_pack_start(GTK_BOX(box), password, FALSE, FALSE, 5);
   GtkWidget *confirm = NULL;

   if (!importing) {
      confirm = gtk_entry_new();
      gtk_entry_set_visibility(GTK_ENTRY(confirm), FALSE);
      gtk_entry_set_input_purpose(GTK_ENTRY(confirm), GTK_INPUT_PURPOSE_PASSWORD);
      gtk_entry_set_placeholder_text(GTK_ENTRY(confirm), "Confirm backup password");
      gtk_box_pack_start(GTK_BOX(box), confirm, FALSE, FALSE, 5);
   }
   gtk_widget_show_all(dialog);
   int response = gtk_dialog_run(GTK_DIALOG(dialog));
   rrclient_backup_request_t request = {0};
   bool ready = false;

   if (response == GTK_RESPONSE_ACCEPT) {
      const char *value = gtk_entry_get_text(GTK_ENTRY(password));
      const char *again = confirm ? gtk_entry_get_text(GTK_ENTRY(confirm)) : value;

      if (!value[0] || strcmp(value, again) || strlen(value) >= sizeof(request.password)) {
         gtk_backup_alert("Enter a matching nonempty password.");
      } else {
         g_strlcpy(request.password, value, sizeof(request.password));
         request.action = importing ? RR_BACKUP_IMPORT : (gtk_combo_box_get_active(GTK_COMBO_BOX(choice)) == 0 ? RR_BACKUP_SQL : RR_BACKUP_ALL);
         ready = true;
      }
   }
   gtk_entry_set_text(GTK_ENTRY(password), "");

   if (confirm) {
      gtk_entry_set_text(GTK_ENTRY(confirm), "");
   }
   gtk_widget_destroy(dialog);

   if (!ready) {
      g_free(import_path);

      return;
   }

   if (importing && strlen(import_path) < sizeof(request.path)) {
      g_strlcpy(request.path, import_path, sizeof(request.path));
      GtkWidget *verify = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_YES_NO,
                                                 "Replace the current RustyRig client database with this backup? "
                                                 "Existing private keys are not overwritten. Restart afterwards.");
      bool approved = gtk_dialog_run(GTK_DIALOG(verify)) == GTK_RESPONSE_YES;
      gtk_widget_destroy(verify);

      if (approved) {
         rr_event_message_t message = {.name = RRCLIENT_BACKUP_REQUEST, .payload = &request, .length = sizeof(request)};
         event_emit_message(&message);
      }
      goto backup_finished;
   }

   if (importing) {
      gtk_backup_alert("Backup filename is too long.");
      goto backup_finished;
   }
   GtkFileChooserAction action = importing ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SAVE;
   GtkWidget *chooser = gtk_file_chooser_dialog_new(importing ? "Select Encrypted RustyRig Backup" : "Save Encrypted RustyRig Backup", GTK_WINDOW(main_window),
                                                    action, "_Cancel", GTK_RESPONSE_CANCEL, importing ? "_Open" : "_Save", GTK_RESPONSE_ACCEPT, NULL);

   if (!importing) {
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), "rustyrig-backup.rrbk");
      /* Existing files are refused by the core; no accidental overwrite. */
   }

   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));

      if (filename && strlen(filename) < sizeof(request.path)) {
         g_strlcpy(request.path, filename, sizeof(request.path));
         bool approved = true;

         if (importing) {
            GtkWidget *verify = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_YES_NO,
                                                       "Replace the current RustyRig client database with this backup? "
                                                       "Connected sessions may need to be closed; restart immediately afterwards.");
            approved = gtk_dialog_run(GTK_DIALOG(verify)) == GTK_RESPONSE_YES;
            gtk_widget_destroy(verify);
         }

         if (approved) {
            rr_event_message_t message = {.name = RRCLIENT_BACKUP_REQUEST, .payload = &request, .length = sizeof(request)};
            event_emit_message(&message);
         }
      } else {
         gtk_backup_alert("Backup filename is too long.");
      }
      g_free(filename);
   }
   gtk_widget_destroy(chooser);
backup_finished:;
   g_free(import_path);
   volatile char *wipe = request.password;

   for (size_t i = 0; i < sizeof(request.password); i++) {
      wipe[i] = 0;
   }
}

/* Client-local callsign watch list; SQLite owns the persisted rules. No decoder or QSO-log matching occurs until contact logging is added. */
enum { WATCH_ID, WATCH_CALL, WATCH_MODE, WATCH_BAND, WATCH_AUTO, WATCH_WORKED, WATCH_TYPE, WATCH_CQ, WATCH_COMMENT, WATCH_COLUMNS };
static void watched_global_cq_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   rrclient_database_setting_set("watch.cq-only", gtk_toggle_button_get_active(button) ? "true" : "false");
}
static void watched_calls_row(const rrclient_watched_call_t *entry, void *user) {
   GtkListStore *store = user;
   GtkTreeIter row;
   gtk_list_store_append(store, &row);
   gtk_list_store_set(store, &row, WATCH_ID, entry->id, WATCH_CALL, entry->callsign, WATCH_MODE, entry->mode, WATCH_BAND, entry->band, WATCH_AUTO,
                      entry->auto_mark_worked, WATCH_WORKED, entry->worked, WATCH_TYPE, entry->match_type, WATCH_CQ, entry->cq_only, WATCH_COMMENT,
                      entry->comment, -1);
}

static void watched_calls_reload(GtkWidget *tree) {
   GtkTreeModelFilter *filter = GTK_TREE_MODEL_FILTER(gtk_tree_view_get_model(GTK_TREE_VIEW(tree)));
   GtkListStore *store = GTK_LIST_STORE(gtk_tree_model_filter_get_model(filter));
   gtk_list_store_clear(store);
   rrclient_database_watched_calls_foreach(watched_calls_row, store);
}

static void watched_calls_error(GtkWidget *parent, const char *message) {
   GtkWidget *dlg = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                           GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", message);
   gtk_dialog_run(GTK_DIALOG(dlg));
   gtk_widget_destroy(dlg);
}

static gboolean watched_calls_selected(GtkWidget *tree, GtkTreeIter *row) {
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));

   return gtk_tree_selection_get_selected(selection, NULL, row);
}

static GtkWidget *watched_calls_option(const char *const *items, const char *chosen) {
   GtkWidget *combo = gtk_combo_box_text_new_with_entry();

   for (unsigned i = 0; items[i]; i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), items[i]);
   }

   gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);

   if (chosen && *chosen) {
      gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(combo))), chosen);
   }

   return combo;
}

static void watched_calls_edit(GtkWidget *button, gpointer user) {
   GtkWidget *tree = user;
   gboolean editing = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "watch-edit")) != 0;
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
   GtkTreeIter selected;

   if (editing && !watched_calls_selected(tree, &selected)) {
      return;
   }
   gint id = 0;
   gchar *old_call = NULL, *old_mode = NULL, *old_band = NULL, *old_type = NULL, *old_comment = NULL;
   gboolean old_auto = FALSE, old_worked = FALSE, old_cq = FALSE;

   if (editing) {
      gtk_tree_model_get(model, &selected, WATCH_ID, &id, WATCH_CALL, &old_call, WATCH_MODE, &old_mode, WATCH_BAND, &old_band, WATCH_AUTO, &old_auto,
                         WATCH_WORKED, &old_worked, WATCH_TYPE, &old_type, WATCH_CQ, &old_cq, WATCH_COMMENT, &old_comment, -1);
   }
   GtkWidget *parent = gtk_widget_get_toplevel(tree);
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons(editing ? "Edit Watched Call" : "Watch Callsign", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL,
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
   gtk_box_pack_start(GTK_BOX(area), grid, TRUE, TRUE, 0);
   GtkWidget *call = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(call), 256);
   gtk_entry_set_placeholder_text(GTK_ENTRY(call), "K1ABC, VP9*, ^VP9.*$ or Bermuda");

   if (old_call) {
      gtk_entry_set_text(GTK_ENTRY(call), old_call);
   }
   static const char *const modes[] = {"Any", "FT8", "FT4", "PSK31", "Olivia", "RTTY", "CW", "SSB", "USB", "LSB", "AM", "FM", "JS8", NULL};
   static const char *const bands[] = {"Any", "2200m", "630m", "160m", "80m", "60m",   "40m",  "30m",  "20m",  "17m",
                                       "15m", "12m",   "10m",  "6m",   "2m",  "1.25m", "70cm", "33cm", "23cm", NULL};
   GtkWidget *mode = watched_calls_option(modes, old_mode);
   GtkWidget *band = watched_calls_option(bands, old_band);
   GtkWidget *auto_mark = gtk_check_button_new_with_label("Mark worked when a matching QSO is logged (future)");
   GtkWidget *worked = gtk_check_button_new_with_label("Already worked");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_mark), old_auto);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(worked), old_worked);
   GtkWidget *fields[] = {call, mode, band};
   const char *titles[] = {"Callsign", "Mode", "Band"};

   for (unsigned i = 0; i < 3; i++) {
      GtkWidget *label = gtk_label_new(titles[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_END);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_widget_set_hexpand(fields[i], TRUE);
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }

   GtkWidget *type = gtk_combo_box_text_new();
   const char *types[] = {"Exact", "Wildcard", "Regex", "Country", "Continent", "CQ zone", "ITU zone", "Grid"};
   for (unsigned i = 0; i < G_N_ELEMENTS(types); i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(type), types[i], types[i]);
   }
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(type), old_type ? old_type : "Exact");
   GtkWidget *cq = gtk_check_button_new_with_label("CQ only");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cq), old_cq);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Match type"), 0, 3, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), type, 1, 3, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), cq, 1, 4, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), auto_mark, 1, 5, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), worked, 1, 6, 1, 1);
   GtkWidget *comment = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(comment), 1024);
   gtk_entry_set_text(GTK_ENTRY(comment), old_comment ? old_comment : "");
   gtk_entry_set_placeholder_text(GTK_ENTRY(comment), "Optional notes");
   gtk_widget_set_hexpand(comment, TRUE);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Comment"), 0, 7, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), comment, 1, 7, 1, 1);
   gtk_widget_show_all(dialog);
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      gchar *raw = g_strdup(gtk_entry_get_text(GTK_ENTRY(call)));
      g_strstrip(raw);
      const char *kind = gtk_combo_box_get_active_id(GTK_COMBO_BOX(type));
      gchar *normalized = g_strdup(raw);
      g_free(raw);
      const gchar *m = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(mode))));
      const gchar *b = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(band))));
      gboolean valid = *normalized && *m && *b && kind;
      if (valid && !strcmp(kind, "Regex")) {
         GRegex *regex = g_regex_new(normalized, G_REGEX_CASELESS, 0, NULL);
         valid = regex != NULL;
         if (regex) {
            g_regex_unref(regex);
         }
      } else if (valid && !strcmp(kind, "Exact")) {
         gboolean digit = FALSE;
         for (const char *p = normalized; *p; p++) {
            digit |= g_ascii_isdigit(*p);
            if (!g_ascii_isalnum(*p) && *p != '/') {
               valid = FALSE;
            }
         }
         valid = valid && digit && strlen(normalized) <= 24;
      }
      if (!valid) {
         watched_calls_error(GTK_WIDGET(dialog), "Enter a valid match, mode and band (regex must compile).");
      } else if (rrclient_database_watched_call_save_comment(id, normalized, m, b, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(auto_mark)),
                                                             gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(worked)), kind,
                                                             gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(cq)), gtk_entry_get_text(GTK_ENTRY(comment)))) {
         g_free(normalized);
         watched_calls_reload(tree);
         break;
      } else {
         watched_calls_error(GTK_WIDGET(dialog), "Unable to save the watch. Check for a duplicate callsign/mode/band combination or an SQLite error.");
      }
      g_free(normalized);
   }
   gtk_widget_destroy(dialog);
   g_free(old_call);
   g_free(old_mode);
   g_free(old_band);
   g_free(old_type);
   g_free(old_comment);
}

static void watched_calls_remove(GtkButton *button, gpointer user) {
   (void)button;
   GtkWidget *tree = user;
   GtkTreeIter row;

   if (!watched_calls_selected(tree, &row)) {
      return;
   }
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
   gint id = 0;
   gchar *call = NULL;
   gtk_tree_model_get(model, &row, WATCH_ID, &id, WATCH_CALL, &call, -1);
   GtkWidget *parent = gtk_widget_get_toplevel(tree);
   GtkWidget *dlg = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                           GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Remove watch for %s?", call ? call : "");
   gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_ACCEPT, NULL);

   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      if (rrclient_database_watched_call_delete(id)) {
         watched_calls_reload(tree);
      } else {
         watched_calls_error(parent, "Unable to remove watched call.");
      }
   }
   gtk_widget_destroy(dlg);
   g_free(call);
}

static void watched_calls_selection_changed(GtkTreeSelection *selection, gpointer user) {
   GtkWidget **buttons = user;
   gboolean chosen = gtk_tree_selection_count_selected_rows(selection) > 0;
   gtk_widget_set_sensitive(buttons[0], chosen);
   gtk_widget_set_sensitive(buttons[1], chosen);
}

static void watched_calls_row_activated(GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column, gpointer button) {
   (void)view;
   (void)path;
   (void)column;
   watched_calls_edit(GTK_WIDGET(button), g_object_get_data(G_OBJECT(button), "watch-tree"));
}

static gboolean watched_filter_visible(GtkTreeModel *model, GtkTreeIter *row, gpointer data) {
   const char *needle = data ? g_object_get_data(G_OBJECT(data), "watch-filter-text") : NULL;
   if (!needle || !*needle) {
      return TRUE;
   }
   const int columns[] = {WATCH_CALL, WATCH_MODE, WATCH_BAND, WATCH_TYPE, WATCH_COMMENT};
   for (unsigned i = 0; i < G_N_ELEMENTS(columns); i++) {
      char *value = NULL;
      gtk_tree_model_get(model, row, columns[i], &value, -1);
      char *fold = g_utf8_casefold(value ? value : "", -1);
      bool match = fold && strstr(fold, needle);
      g_free(fold);
      g_free(value);
      if (match) {
         return TRUE;
      }
   }
   return FALSE;
}
static void watched_filter_changed(GtkEditable *entry, gpointer data) {
   GtkTreeModelFilter *filter = data;
   g_object_set_data_full(G_OBJECT(filter), "watch-filter-text", g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(entry)), -1), g_free);
   gtk_tree_model_filter_refilter(filter);
}
static GtkWidget *watched_calls_panel(void) {
   GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(panel), 10);
   GtkWidget *note = gtk_label_new("Watch callsigns on specific modes/bands or Any. Automatic worked status will be enabled when QSO logging is implemented.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_widget_set_halign(note, GTK_ALIGN_START);
   gtk_box_pack_start(GTK_BOX(panel), note, FALSE, FALSE, 0);
   GtkListStore *store = gtk_list_store_new(WATCH_COLUMNS, G_TYPE_INT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN,
                                            G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_STRING);
   GtkTreeModel *filter = gtk_tree_model_filter_new(GTK_TREE_MODEL(store), NULL);
   gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(filter), watched_filter_visible, filter, NULL);
   GtkWidget *tree = gtk_tree_view_new_with_model(filter);
   GtkWidget *search = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Filter calls, mode, band, type or comment");
   gtk_box_pack_start(GTK_BOX(panel), search, FALSE, FALSE, 0);
   g_signal_connect_object(search, "changed", G_CALLBACK(watched_filter_changed), filter, 0);
   g_object_unref(filter);
   g_object_unref(store);
   const char *headers[] = {"Match", "Mode", "Band", "Type", "CQ only", "Auto", "Worked", "Comment"};
   const int columns[] = {WATCH_CALL, WATCH_MODE, WATCH_BAND, WATCH_TYPE, WATCH_CQ, WATCH_AUTO, WATCH_WORKED, WATCH_COMMENT};

   for (unsigned i = 0; i < G_N_ELEMENTS(columns); i++) {
      bool toggle = columns[i] == WATCH_CQ || columns[i] == WATCH_AUTO || columns[i] == WATCH_WORKED;
      GtkCellRenderer *renderer = toggle ? gtk_cell_renderer_toggle_new() : gtk_cell_renderer_text_new();
      GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(headers[i], renderer, toggle ? "active" : "text", columns[i], NULL);
      if (toggle) {
         gtk_tree_view_column_set_sizing(col, GTK_TREE_VIEW_COLUMN_FIXED);
         gtk_tree_view_column_set_fixed_width(col, columns[i] == WATCH_CQ ? 72 : 64);
         gtk_tree_view_column_set_expand(col, FALSE);
         gtk_tree_view_column_set_alignment(col, 0.5);
         g_object_set(renderer, "xalign", 0.5f, "activatable", FALSE, NULL);
      } else {
         gtk_tree_view_column_set_resizable(col, TRUE);
         if (columns[i] == WATCH_COMMENT) {
            gtk_tree_view_column_set_expand(col, TRUE);
            gtk_tree_view_column_set_min_width(col, 120);
            g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
         }
      }
      gtk_tree_view_append_column(GTK_TREE_VIEW(tree), col);
   }

   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_container_add(GTK_CONTAINER(scroll), tree);
   gtk_box_pack_start(GTK_BOX(panel), scroll, TRUE, TRUE, 0);
   GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(panel), toolbar, FALSE, FALSE, 0);
   GtkWidget *add = gtk_button_new_with_label("Add…");
   GtkWidget *edit = gtk_button_new_with_label("Edit…");
   GtkWidget *remove = gtk_button_new_with_label("Remove");
   gtk_box_pack_start(GTK_BOX(toolbar), add, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(toolbar), edit, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(toolbar), remove, FALSE, FALSE, 0);
   GtkWidget *global_cq = gtk_check_button_new_with_label("Global CQ only");
   char *saved_cq = rrclient_database_setting_get("watch.cq-only");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(global_cq), !g_strcmp0(saved_cq, "true"));
   g_free(saved_cq);
   g_signal_connect(global_cq, "toggled", G_CALLBACK(watched_global_cq_changed), NULL);
   gtk_box_pack_end(GTK_BOX(toolbar), global_cq, FALSE, FALSE, 0);

   g_object_set_data(G_OBJECT(edit), "watch-edit", GINT_TO_POINTER(1));
   g_object_set_data(G_OBJECT(edit), "watch-tree", tree);
   g_signal_connect(add, "clicked", G_CALLBACK(watched_calls_edit), tree);
   g_signal_connect(edit, "clicked", G_CALLBACK(watched_calls_edit), tree);
   g_signal_connect(remove, "clicked", G_CALLBACK(watched_calls_remove), tree);
   g_signal_connect(tree, "row-activated", G_CALLBACK(watched_calls_row_activated), edit);
   GtkWidget **buttons = g_new(GtkWidget *, 2);
   buttons[0] = edit;
   buttons[1] = remove;
   g_object_set_data_full(G_OBJECT(panel), "watch-buttons", buttons, g_free);
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
   g_signal_connect(selection, "changed", G_CALLBACK(watched_calls_selection_changed), buttons);
   watched_calls_selection_changed(selection, buttons);
   watched_calls_reload(tree);

   return panel;
}

/* Native PulseAudio/PipeWire-Pulse device discovery; the lists contain
 * stable PA names, never card indexes which change when devices hotplug. */
typedef struct {
   GtkWidget *capture, *playback, *capture_rate, *playback_rate, *status;
   rr_event_token_t result_token;
   guint inventory_timer;
   uint64_t inventory_revision;
} client_audio_setup_t;
typedef struct {
   char *name, *active;
   GPtrArray *profiles; /* pa profile name|description labels, stable names */
} client_audio_card_t;
static void client_audio_card_free(gpointer value) {
   client_audio_card_t *card = value;
   if (!card) {
      return;
   }
   g_free(card->name);
   g_free(card->active);
   if (card->profiles) {
      g_ptr_array_unref(card->profiles);
   }
   g_free(card);
}
typedef struct {
   char *name, *label;
} client_audio_profile_t;
static void client_audio_profile_free(gpointer value) {
   client_audio_profile_t *profile = value;
   if (!profile) {
      return;
   }
   g_free(profile->name);
   g_free(profile->label);
   g_free(profile);
}
typedef struct {
   GtkWidget *capture, *playback;
   GHashTable *cards; /* stable physical card name -> profile metadata */
   char *default_source, *default_sink;
   unsigned pulse_inputs, pulse_outputs, alsa_inputs, alsa_outputs;
} client_audio_scan_t;
static void client_audio_setup_free(gpointer data) {
   client_audio_setup_t *ui = data;
   if (ui && ui->inventory_timer) {
      g_source_remove(ui->inventory_timer);
      ui->inventory_timer = 0;
   }
   if (ui && ui->result_token) {
      event_off_token(ui->result_token);
   }
   g_free(ui);
}
static void client_audio_applied(const rr_event_message_t *message, void *userdata) {
   client_audio_setup_t *ui = userdata;
   if (!ui || !ui->status || !message || !message->payload || message->length != sizeof(rr_audio_devices_result_t)) {
      return;
   }
   const rr_audio_devices_result_t *result = message->payload;
   if (result->applied) {
      if (rrclient_config_save()) {
         char status[256];
         g_snprintf(status, sizeof(status), "%s. Saved to client.db.", result->status);
         gtk_label_set_text(GTK_LABEL(ui->status), status);
      } else {
         gtk_label_set_text(GTK_LABEL(ui->status), "Audio devices applied, but saving to client.db failed. Use Save Config to retry.");
      }
   } else {
      gtk_label_set_text(GTK_LABEL(ui->status), result->status);
   }
}
static const char *client_audio_rate_value(GtkWidget *combo) {
   const char *rate = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
   return rate ? rate : "auto";
}
static GtkWidget *client_audio_row_check(GtkWidget *row) {
   return g_object_get_data(G_OBJECT(row), "pa-check");
}
static gboolean client_audio_name_present(GtkWidget *list, const char *name) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   gboolean found = FALSE;
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *check = client_audio_row_check(GTK_WIDGET(it->data));
      if (!g_strcmp0(g_object_get_data(G_OBJECT(check), "pa-name"), name)) {
         found = TRUE;
         break;
      }
   }
   g_list_free(rows);
   return found;
}
static gboolean client_audio_saved_has(const char *saved, const char *name) {
   if (!saved || !*saved || !name) {
      return FALSE;
   }
   gchar **names = g_strsplit(saved, ";", -1);
   gboolean found = FALSE;
   for (unsigned i = 0; names[i]; i++) {
      if (!strcmp(names[i], name)) {
         found = TRUE;
         break;
      }
   }
   g_strfreev(names);
   return found;
}
static void client_audio_choice_changed(GtkToggleButton *button, gpointer userdata) {
   GtkWidget *list = userdata;
   GList *mode_rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = mode_rows; it; it = it->next) {
      GtkWidget *check = client_audio_row_check(GTK_WIDGET(it->data));
      if (check == GTK_WIDGET(button)) {
         GtkWidget *combo = g_object_get_data(G_OBJECT(it->data), "pa-mode");
         if (combo) {
            gtk_widget_set_sensitive(combo, gtk_toggle_button_get_active(button));
         }
         break;
      }
   }
   g_list_free(mode_rows);
   if (!gtk_toggle_button_get_active(button)) {
      return;
   }
   const char *selected = g_object_get_data(G_OBJECT(button), "pa-name");
   gboolean none = !g_strcmp0(selected, "none");
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *other = client_audio_row_check(GTK_WIDGET(it->data));
      const char *name = g_object_get_data(G_OBJECT(other), "pa-name");
      if (other == GTK_WIDGET(button)) {
         continue;
      }
      if (none || !g_strcmp0(name, "none")) {
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(other), FALSE);
      }
   }
   g_list_free(rows);
}
static void client_audio_add(GtkWidget *list, const char *name, const char *description, const char *saved, gboolean selected) {
   if (!name || !*name || client_audio_name_present(list, name)) {
      return;
   }
   GtkWidget *check = gtk_check_button_new_with_label(description && *description ? description : name);
   gtk_widget_set_tooltip_text(check, name);
   g_object_set_data_full(G_OBJECT(check), "pa-name", g_strdup(name), g_free);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), client_audio_saved_has(saved, name) || (!saved && selected));
   GtkWidget *row = gtk_list_box_row_new();
   GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_widget_set_hexpand(check, TRUE);
   gtk_box_pack_start(GTK_BOX(inner), check, TRUE, TRUE, 0);
   gtk_container_add(GTK_CONTAINER(row), inner);
   g_object_set_data(G_OBJECT(row), "pa-check", check);
   g_object_set_data(G_OBJECT(row), "pa-box", inner);
   gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
   g_signal_connect(check, "toggled", G_CALLBACK(client_audio_choice_changed), list);
   gtk_widget_show_all(row);
}
static void client_audio_set_checked(GtkWidget *list, const char *name) {
   if (!name) {
      return;
   }
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *check = client_audio_row_check(GTK_WIDGET(it->data));
      if (!g_strcmp0(g_object_get_data(G_OBJECT(check), "pa-name"), name)) {
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), TRUE);
         break;
      }
   }
   g_list_free(rows);
}
static void client_audio_clear(GtkWidget *list) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      gtk_widget_destroy(GTK_WIDGET(it->data));
   }
   g_list_free(rows);
}
static gchar *client_audio_collect(GtkWidget *list) {
   GString *selection = g_string_new("");
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *check = client_audio_row_check(GTK_WIDGET(it->data));
      if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check))) {
         continue;
      }
      const char *name = g_object_get_data(G_OBJECT(check), "pa-name");
      if (!name) {
         continue;
      }
      if (selection->len) {
         g_string_append_c(selection, ';');
      }
      g_string_append(selection, name);
   }
   g_list_free(rows);
   return g_string_free(selection, FALSE);
}
static void client_audio_profile_info(const rr_audio_host_profile_t *info, void *userdata) {
   client_audio_scan_t *scan = userdata;
   if (!info || !info->card[0] || !info->name[0]) {
      return;
   }
   client_audio_card_t *card = g_hash_table_lookup(scan->cards, info->card);
   if (!card) {
      card = g_new0(client_audio_card_t, 1);
      card->name = g_strdup(info->card);
      card->active = g_strdup("");
      card->profiles = g_ptr_array_new_with_free_func(client_audio_profile_free);
      g_hash_table_insert(scan->cards, g_strdup(info->card), card);
   }
   if (info->active) {
      g_free(card->active);
      card->active = g_strdup(info->name);
   }
   if (!strcmp(info->name, "off")) {
      return;
   }
   client_audio_profile_t *choice = g_new0(client_audio_profile_t, 1);
   choice->name = g_strdup(info->name);
   choice->label = g_strdup(info->description[0] ? info->description : info->name);
   g_ptr_array_add(card->profiles, choice);
}
static void client_audio_set_card(GtkWidget *list, const char *device, const char *card_name) {
   if (!card_name || !*card_name) {
      return;
   }
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *check = client_audio_row_check(GTK_WIDGET(it->data));
      if (!g_strcmp0(g_object_get_data(G_OBJECT(check), "pa-name"), device)) {
         g_object_set_data_full(G_OBJECT(it->data), "pa-card-name", g_strdup(card_name), g_free);
         break;
      }
   }
   g_list_free(rows);
}
static void client_audio_mode_changed(GtkComboBox *combo, gpointer userdata) {
   client_audio_setup_t *ui = userdata;
   const char *card = g_object_get_data(G_OBJECT(combo), "pa-card-name");
   const char *profile = gtk_combo_box_get_active_id(combo);
   if (!ui || !card || !profile) {
      return;
   }
   GtkWidget *lists[] = {ui->capture, ui->playback};
   for (guint i = 0; i < G_N_ELEMENTS(lists); i++) {
      GList *rows = gtk_container_get_children(GTK_CONTAINER(lists[i]));
      for (GList *it = rows; it; it = it->next) {
         GtkWidget *peer = g_object_get_data(G_OBJECT(it->data), "pa-mode");
         if (!peer || peer == GTK_WIDGET(combo) || g_strcmp0(card, g_object_get_data(G_OBJECT(peer), "pa-card-name"))) {
            continue;
         }
         if (g_strcmp0(profile, gtk_combo_box_get_active_id(GTK_COMBO_BOX(peer)))) {
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(peer), profile);
         }
      }
      g_list_free(rows);
   }
}
static void client_audio_install_modes(GtkWidget *list, client_audio_scan_t *scan, client_audio_setup_t *ui) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *row = GTK_WIDGET(it->data);
      GtkWidget *check = client_audio_row_check(row);
      const char *card_name = g_object_get_data(G_OBJECT(row), "pa-card-name");
      client_audio_card_t *card = card_name ? g_hash_table_lookup(scan->cards, card_name) : NULL;
      if (!card || !card->name || !card->profiles->len) {
         continue;
      }
      GtkWidget *combo = gtk_combo_box_text_new();
      for (guint i = 0; i < card->profiles->len; i++) {
         const client_audio_profile_t *profile = g_ptr_array_index(card->profiles, i);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), profile->name, profile->label);
      }
      char *key = rr_audio_route_card_profile_key(card->name);
      const char *saved = key ? cfg_get(key) : NULL;
      if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), saved && *saved ? saved : card->active)) {
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), card->active);
      }
      g_object_set_data_full(G_OBJECT(combo), "pa-card-name", g_strdup(card->name), g_free);
      g_object_set_data(G_OBJECT(row), "pa-mode", combo);
      gtk_widget_set_tooltip_text(combo, "Pulse card profile; changing one direction may reconfigure "
                                         "the inputs and outputs on the same physical card");
      gtk_widget_set_sensitive(combo, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check)));
      GtkWidget *box = g_object_get_data(G_OBJECT(row), "pa-box");
      gtk_box_pack_end(GTK_BOX(box), combo, FALSE, FALSE, 0);
      g_signal_connect(combo, "changed", G_CALLBACK(client_audio_mode_changed), ui);
      gtk_widget_show(combo);
      g_free(key);
   }
   g_list_free(rows);
}
static void client_audio_device_info(const rr_audio_host_device_t *device, void *userdata) {
   client_audio_scan_t *scan = userdata;
   if (!device || !device->name[0] || !device->direction[0]) {
      return;
   }
   bool capture = !strcmp(device->direction, "capture");
   bool playback = !strcmp(device->direction, "playback");
   if (!capture && !playback) {
      return;
   }
   if (!strcmp(device->backend, "pulse")) {
      if (capture) {
         scan->pulse_inputs++;
      } else {
         scan->pulse_outputs++;
      }
   } else if (!strcmp(device->backend, "alsa")) {
      if (capture) {
         scan->alsa_inputs++;
      } else {
         scan->alsa_outputs++;
      }
   }
   /* Existing Pulse names remain unchanged in saved profiles. ALSA devices
    * carry a prefix to prevent clashing with Pulse device names. */
   char *id = !strcmp(device->backend, "alsa") ? g_strdup_printf("alsa:%s", device->name) : g_strdup(device->name);
   GtkWidget *list = capture ? scan->capture : scan->playback;
   const char *saved = cfg_get(capture ? "audio.capture-devices" : "audio.playback-devices");
   const char *selected = cfg_get(capture ? "audio.capture-device" : "audio.playback-device");
   char *label = g_strdup_printf("%s [%s: %s]", device->description[0] ? device->description : device->name, device->backend, device->name);
   client_audio_add(list, id, label, saved, !g_strcmp0(id, selected));
   if (device->card[0] && !strcmp(device->backend, "pulse")) {
      client_audio_set_card(list, id, device->card);
   }
   if (capture && !scan->default_source) {
      scan->default_source = g_strdup(id);
   }
   if (playback && !scan->default_sink) {
      scan->default_sink = g_strdup(id);
   }
   g_free(label);
   g_free(id);
}
static void client_audio_keep_missing(GtkWidget *list, const char *saved) {
   if (!saved || !*saved) {
      return;
   }
   gchar **names = g_strsplit(saved, ";", -1);
   for (unsigned i = 0; names[i]; i++) {
      if (!*names[i] || client_audio_name_present(list, names[i])) {
         continue;
      }
      gchar *label = g_strdup_printf("%s (unavailable)", names[i]);
      client_audio_add(list, names[i], label, saved, FALSE);
      g_free(label);
   }
   g_strfreev(names);
}
static void client_audio_setup_render(client_audio_setup_t *ui) {
   gchar *prior_capture = client_audio_collect(ui->capture);
   gchar *prior_playback = client_audio_collect(ui->playback);
   const char *saved_cap = *prior_capture ? prior_capture : cfg_get("audio.capture-devices");
   const char *saved_play = *prior_playback ? prior_playback : cfg_get("audio.playback-devices");
   client_audio_clear(ui->capture);
   client_audio_clear(ui->playback);
   client_audio_add(ui->capture, "none", "None (no microphone opened)", saved_cap, FALSE);
   client_audio_add(ui->capture, "src.pink", "Pink noise (src.pink)", saved_cap, FALSE);
   client_audio_add(ui->capture, "src.tone", "600 Hz tone (src.tone)", saved_cap, FALSE);
   client_audio_add(ui->capture, "src.tone660", "660 Hz tone (src.tone660)", saved_cap, FALSE);
   client_audio_add(ui->playback, "none", "None (no speaker opened)", saved_play, FALSE);
   client_audio_scan_t scan = {.capture = ui->capture, .playback = ui->playback};
   scan.cards = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, client_audio_card_free);
   bool ready = rr_audio_host_available("pulse") || rr_audio_host_available("alsa");
   rr_audio_host_inventory_profiles(client_audio_profile_info, &scan);
   rr_audio_host_inventory_foreach(client_audio_device_info, &scan);
   client_audio_keep_missing(ui->capture, saved_cap);
   client_audio_keep_missing(ui->playback, saved_play);
   client_audio_install_modes(ui->capture, &scan, ui);
   client_audio_install_modes(ui->playback, &scan, ui);
   g_hash_table_unref(scan.cards);
   if (!saved_cap || !*saved_cap) {
      /* Legacy configurations had a default microphone even if no device
       * was explicitly chosen. Do not silently re-enable it on upgrade. */
      client_audio_set_checked(ui->capture, "none");
   }
   if (!saved_play || !*saved_play) {
      const char *previous = cfg_get("audio.playback-device");
      if (previous && *previous && strcmp(previous, "default") && strcmp(previous, "none")) {
         client_audio_set_checked(ui->playback, previous);
      } else if (!g_strcmp0(previous, "none")) {
         client_audio_set_checked(ui->playback, "none");
      } else {
         client_audio_set_checked(ui->playback, scan.default_sink);
      }
   }
   g_free(scan.default_source);
   g_free(scan.default_sink);
   if (!ready) {
      gtk_label_set_text(GTK_LABEL(ui->status), "No audio discovery backend loaded. Install librustyaxe-pulseaudio "
                                                "or librustyaxe-alsa and restart rrclient. Previously saved "
                                                "devices appear as unavailable.");
   } else {
      char status[512];
      const char *capture_hint = !scan.default_source ? "No microphone detected. " : "Select microphone and Apply. ";
      const char *playback_hint = "";
      if (!scan.pulse_outputs && scan.alsa_outputs && !g_strcmp0(cfg_get("audio.playback-device"), "default")) {
         playback_hint = "Saved 'default' uses Pulse/PipeWire, but Pulse has no playback sink. Select an ALSA output or restore a Pulse/PipeWire sink.";
      } else if (!scan.pulse_outputs && !scan.alsa_outputs) {
         playback_hint = "No playback devices detected; select None or connect a speaker.";
      } else if (rr_audio_host_available("pulse") && !scan.pulse_inputs && !scan.pulse_outputs) {
         playback_hint = "Pulse backend loaded but returned no endpoints; check pactl info/list sources.";
      }
      g_snprintf(status, sizeof(status),
                 "Discovery: Pulse %u inputs / %u outputs; ALSA %u inputs / %u outputs. %s%s",
                 scan.pulse_inputs, scan.pulse_outputs, scan.alsa_inputs, scan.alsa_outputs, capture_hint, playback_hint);
      gtk_label_set_text(GTK_LABEL(ui->status), status);
   }
   g_free(prior_capture);
   g_free(prior_playback);
}
/* The UI only paints cached results. RustyAxe owns the blocking probes,
 * coalescing and worker lifetime, so device refresh never stalls GTK. */
static gboolean client_audio_inventory_tick(gpointer userdata) {
   client_audio_setup_t *ui = userdata;
   (void)rr_audio_host_inventory_poll();
   if (rr_audio_host_inventory_revision() == ui->inventory_revision) {
      return G_SOURCE_CONTINUE;
   }
   ui->inventory_timer = 0;
   client_audio_setup_render(ui);
   return G_SOURCE_REMOVE;
}
static void client_audio_setup_refresh(GtkButton *button, gpointer userdata) {
   (void)button;
   client_audio_setup_t *ui = userdata;
   if (!ui) {
      return;
   }
   client_audio_setup_render(ui);
   ui->inventory_revision = rr_audio_host_inventory_revision();
   if (!rr_audio_host_inventory_request()) {
      gtk_label_set_text(GTK_LABEL(ui->status), "Audio discovery could not start; inspect audio.device logs.");
      return;
   }
   if (!ui->inventory_timer) {
      ui->inventory_timer = g_timeout_add(100, client_audio_inventory_tick, ui);
   }
   gtk_label_set_text(GTK_LABEL(ui->status), "Refreshing host audio devices in RustyAxe (nonblocking)…");
}
static void client_audio_store_modes(GtkWidget *list) {
   GList *rows = gtk_container_get_children(GTK_CONTAINER(list));
   for (GList *it = rows; it; it = it->next) {
      GtkWidget *row = GTK_WIDGET(it->data);
      GtkWidget *check = client_audio_row_check(row);
      GtkWidget *combo = g_object_get_data(G_OBJECT(row), "pa-mode");
      if (!combo || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check))) {
         continue;
      }
      const char *card = g_object_get_data(G_OBJECT(combo), "pa-card-name");
      const char *profile = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
      if (!card || !profile) {
         continue;
      }
      char *key = rr_audio_route_card_profile_key(card);
      if (key) {
         cfg_set_value(key, profile);
         if (rr_audio_host_available("pulse")) {
            rr_audio_host_set_profile("pulse", card, profile);
         }
         g_free(key);
      }
   }
   g_list_free(rows);
}
static void client_audio_setup_apply(GtkButton *button, gpointer userdata) {
   client_audio_setup_t *ui = userdata;
   gchar *captures = client_audio_collect(ui->capture);
   gchar *playbacks = client_audio_collect(ui->playback);
   gchar **cap = g_strsplit(captures, ";", -1);
   gchar **play = g_strsplit(playbacks, ";", -1);
   const char *primary_capture = cap[0] && *cap[0] ? cap[0] : "none";
   /* The picker selects a discovered default sink when one exists. An empty
    * selection means the user has no output chosen; do not silently retry
    * Pulse's "default" on a headless VM or an unconfigured desktop. */
   const char *primary_playback = play[0] && *play[0] ? play[0] : "none";
   cfg_set_value("audio.capture-devices", captures);
   cfg_set_value("audio.playback-devices", playbacks);
   cfg_set_value("audio.capture-device", primary_capture);
   cfg_set_value("audio.playback-device", primary_playback);
   cfg_set_value("audio.pipeline-mode", "generated");
   cfg_set_value("audio.capture-rate", client_audio_rate_value(ui->capture_rate));
   cfg_set_value("audio.playback-rate", client_audio_rate_value(ui->playback_rate));
   client_audio_store_modes(ui->capture);
   client_audio_store_modes(ui->playback);
   rrclient_config_mark_dirty();
   (void)button;
   gtk_label_set_text(GTK_LABEL(ui->status), "Applying and saving audio device selections…");
   audio_request_devices_apply();
   g_strfreev(cap);
   g_strfreev(play);
   g_free(captures);
   g_free(playbacks);
}
static GtkWidget *client_audio_setup_panel(void) {
   GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(page), 12);
   GtkWidget *intro = gtk_label_new("Choose microphones and speakers to use. Select None to disable a device. "
                                    "Click Apply to save your choices and update Routing.");
   gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
   gtk_label_set_xalign(GTK_LABEL(intro), 0);
   gtk_box_pack_start(GTK_BOX(page), intro, FALSE, FALSE, 0);
   client_audio_setup_t *ui = g_new0(client_audio_setup_t, 1);
   g_object_set_data_full(G_OBJECT(page), "rr-audio-setup", ui, client_audio_setup_free);
   GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
   gtk_box_pack_start(GTK_BOX(page), columns, TRUE, TRUE, 0);
   GtkWidget *lists[] = {gtk_list_box_new(), gtk_list_box_new()};
   ui->capture = lists[0];
   ui->playback = lists[1];
   for (int i = 0; i < 2; i++) {
      GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
      gtk_box_pack_start(GTK_BOX(columns), column, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(column), gtk_label_new(i ? "Speakers / outputs" : "Microphones / inputs"), FALSE, FALSE, 0);
      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
      gtk_widget_set_size_request(scroll, 160, 170);
      gtk_widget_set_vexpand(scroll, TRUE);
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
      gtk_container_add(GTK_CONTAINER(scroll), lists[i]);
      gtk_box_pack_start(GTK_BOX(column), scroll, TRUE, TRUE, 0);
   }
   GtkWidget *rates_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rates_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(rates_scroll), 1);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(rates_scroll), FALSE);
   GtkWidget *rates = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_container_add(GTK_CONTAINER(rates_scroll), rates);
   gtk_box_pack_start(GTK_BOX(page), rates_scroll, FALSE, FALSE, 0);
   ui->capture_rate = gtk_combo_box_text_new();
   ui->playback_rate = gtk_combo_box_text_new();
   GtkWidget *rate_widgets[] = {ui->capture_rate, ui->playback_rate};
   const char *rate_keys[] = {"audio.capture-rate", "audio.playback-rate"};
   for (int i = 0; i < 2; i++) {
      gtk_box_pack_start(GTK_BOX(rates), gtk_label_new(i ? "Speaker rate" : "Microphone rate"), FALSE, FALSE, 0);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate_widgets[i]), "auto", "Auto (48 kHz)");
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate_widgets[i]), "44100", "44.1 kHz");
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate_widgets[i]), "48000", "48 kHz");
      const char *rate = cfg_get(rate_keys[i]);
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate_widgets[i]), rate && !strcmp(rate, "44100") ? "44100" : rate && !strcmp(rate, "48000") ? "48000" : "auto");
      gtk_box_pack_start(GTK_BOX(rates), rate_widgets[i], FALSE, FALSE, 0);
   }
   ui->status = gtk_label_new("");
   rr_gtk_status_watch(ui->status,"gtk.audio-devices",LOG_INFO);
   ui->result_token = event_on_message_domain_token(RRCLIENT_AUDIO_DEVICES_RESULT, client_audio_applied, ui, "gtk");
   gtk_label_set_xalign(GTK_LABEL(ui->status), 0);
   gtk_label_set_line_wrap(GTK_LABEL(ui->status), TRUE);
   gtk_box_pack_start(GTK_BOX(page), ui->status, FALSE, FALSE, 0);
   GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *refresh = gtk_button_new_with_label("Refresh devices");
   GtkWidget *apply = gtk_button_new_with_label("Apply selections");
   gtk_box_pack_start(GTK_BOX(buttons), refresh, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(buttons), apply, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(page), buttons, FALSE, FALSE, 0);
   g_signal_connect(refresh, "clicked", G_CALLBACK(client_audio_setup_refresh), ui);
   g_signal_connect(apply, "clicked", G_CALLBACK(client_audio_setup_apply), ui);
   client_audio_setup_refresh(NULL, ui);
   return page;
}

/* The Routing device picker belongs inside RustyRig, just like Scripts
 * and the Server Picker. Keep the Config tab's own Audio Devices page
 * separate; each instance owns its device-list event subscription. */
static RRFloatPanel *client_audio_picker;
void gtk_client_audio_setup_open(void) {
   if (client_audio_picker) {
      rr_floating_panel_present(client_audio_picker);
      return;
   }
   GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   client_audio_picker = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "pulse-pipewire-devices", "PulseAudio / PipeWire Devices");
   if (!client_audio_picker) {
      return;
   }
   rr_floating_panel_set_floating_only(client_audio_picker);
   rr_floating_panel_set_initial_centered(client_audio_picker, TRUE);
   rr_floating_panel_set_resizable(client_audio_picker, TRUE);
   rr_floating_panel_set_closable(client_audio_picker, TRUE);
   rr_floating_panel_set_dimensions(client_audio_picker, 720, 440);
   GtkWidget *page = client_audio_setup_panel();
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(client_audio_picker)), page, TRUE, TRUE, 0);
   gtk_widget_show_all(page);
   rr_floating_panel_present(client_audio_picker);
}

typedef struct {
   GtkWidget *checks[6];
} compact_db_choices_t;
static void compact_db_toggle_all(GtkButton *button, gpointer userdata) {
   compact_db_choices_t *choices = userdata;
   gboolean selected = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "rr-select"));
   for (unsigned i = 0; i < G_N_ELEMENTS(choices->checks); i++) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(choices->checks[i]), selected);
   }
}
static void compact_db_category(GtkWidget *parent, const char *name, compact_db_choices_t *choices, unsigned offset, const char *const *labels,
                                unsigned count) {
   GtkWidget *frame = gtk_frame_new(name);
   GtkWidget *contents = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
   gtk_container_set_border_width(GTK_CONTAINER(contents), 8);
   gtk_container_add(GTK_CONTAINER(frame), contents);
   for (unsigned i = 0; i < count; i++) {
      GtkWidget *check = gtk_check_button_new_with_label(labels[i]);
      choices->checks[offset + i] = check;
      gtk_box_pack_start(GTK_BOX(contents), check, FALSE, FALSE, 0);
   }
   gtk_box_pack_start(GTK_BOX(parent), frame, FALSE, FALSE, 4);
}
/* Saved-window editor. IDs match the persistent window_states primary key;
 * staged edits survive regex filtering until Save/Cancel. */
enum {
   WC_DELETE,
   WC_ID,
   WC_NAME,
   WC_X,
   WC_Y,
   WC_W,
   WC_H,
   WC_ZOOM,
   WC_OPACITY,
   WC_ROLLED,
   WC_MINIMIZED,
   WC_HIDDEN,
   WC_PINNED,
   WC_RESIZABLE,
   WC_CLOSABLE,
   WC_MINIMIZABLE,
   WC_FLOATING,
   WC_SHRINKWRAP,
   WC_SCROLLBARS,
   WC_OPEN,
   WC_RESIZABLE_DEFAULT,
   WC_CLOSABLE_DEFAULT,
   WC_MINIMIZABLE_DEFAULT,
   WC_FLOATING_DEFAULT,
   WC_SHRINKWRAP_DEFAULT,
   WC_SCROLLBARS_DEFAULT,
   WC_COUNT
};
/* Capability columns are editable operator overrides. Existing windows
 * without an override inherit their current program-defined defaults. */
static unsigned window_editor_flag(int col) {
   switch (col) {
      case WC_RESIZABLE:
         return RR_WINDOW_FLAG_RESIZABLE;
      case WC_CLOSABLE:
         return RR_WINDOW_FLAG_CLOSABLE;
      case WC_MINIMIZABLE:
         return RR_WINDOW_FLAG_MINIMIZABLE;
      case WC_FLOATING:
         return RR_WINDOW_FLAG_FLOATING;
      case WC_SHRINKWRAP:
         return RR_WINDOW_FLAG_SHRINKWRAP;
      case WC_SCROLLBARS:
         return RR_WINDOW_FLAG_SCROLLBARS;
      default:
         return 0;
   }
}
typedef struct {
   GtkListStore *store;
   GtkWidget *regex_entry, *status, *open_only, *mark_button;
   GHashTable *titles, *open_ids, *listed_ids, *staged, *delete_ids, *visibility_edits;
} WindowStateEditor;
static void window_editor_title(const char *id, const char *title, gboolean visible, const char *location, gpointer user) {
   (void)visible;
   (void)location;
   WindowStateEditor *ui = user;
   if (id && *id) {
      g_hash_table_add(ui->open_ids, g_strdup(id));
      if (title && *title) {
         g_hash_table_replace(ui->titles, g_strdup(id), g_strdup(title));
      }
   }
}
static void window_editor_append(const char *id, const rrclient_window_state_t *saved, void *user) {
   WindowStateEditor *ui = user;
   const char *pattern = gtk_entry_get_text(GTK_ENTRY(ui->regex_entry));
   GRegex *regex = g_object_get_data(G_OBJECT(ui->regex_entry), "rr-window-regex");
   const char *name = g_hash_table_lookup(ui->titles, id);
   if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui->open_only)) && !g_hash_table_contains(ui->open_ids, id)) {
      return;
   }
   if (*pattern && (!regex || (!g_regex_match(regex, id, 0, NULL) && (!name || !g_regex_match(regex, name, 0, NULL))))) {
      return;
   }
   rrclient_window_state_t *edit = g_hash_table_lookup(ui->staged, id);
   const rrclient_window_state_t *s = edit ? edit : saved;
   unsigned live = 0;
   gboolean has_live = rr_floating_panel_capabilities(id, &live);
   unsigned effective = has_live ? ((live & ~s->flag_mask) | (s->flag_values & s->flag_mask)) : s->flag_values;
   GtkTreeIter iter;
   g_hash_table_add(ui->listed_ids, g_strdup(id));
   gtk_list_store_append(ui->store, &iter);
   gtk_list_store_set(ui->store, &iter, WC_DELETE, g_hash_table_contains(ui->delete_ids, id), WC_ID, id, WC_NAME, name ? name : id, WC_X, s->x, WC_Y, s->y,
                      WC_W, s->width, WC_H, s->height, WC_ZOOM, 100 + s->zoom, WC_OPACITY, s->opacity, WC_ROLLED, s->rolled, WC_MINIMIZED, s->minimized,
                      WC_HIDDEN, s->hidden, WC_PINNED, s->pinned, WC_RESIZABLE, (effective & RR_WINDOW_FLAG_RESIZABLE) != 0, WC_CLOSABLE,
                      (effective & RR_WINDOW_FLAG_CLOSABLE) != 0, WC_MINIMIZABLE, (effective & RR_WINDOW_FLAG_MINIMIZABLE) != 0, WC_FLOATING,
                      (effective & RR_WINDOW_FLAG_FLOATING) != 0, WC_SHRINKWRAP, (effective & RR_WINDOW_FLAG_SHRINKWRAP) != 0, WC_SCROLLBARS,
                      (effective & RR_WINDOW_FLAG_SCROLLBARS) != 0, WC_OPEN, g_hash_table_contains(ui->open_ids, id), WC_RESIZABLE_DEFAULT,
                      !(s->flag_mask & RR_WINDOW_FLAG_RESIZABLE), WC_CLOSABLE_DEFAULT, !(s->flag_mask & RR_WINDOW_FLAG_CLOSABLE), WC_MINIMIZABLE_DEFAULT,
                      !(s->flag_mask & RR_WINDOW_FLAG_MINIMIZABLE), WC_FLOATING_DEFAULT, !(s->flag_mask & RR_WINDOW_FLAG_FLOATING), WC_SHRINKWRAP_DEFAULT,
                      !(s->flag_mask & RR_WINDOW_FLAG_SHRINKWRAP), WC_SCROLLBARS_DEFAULT, !(s->flag_mask & RR_WINDOW_FLAG_SCROLLBARS), -1);
}
/* Show instantiated panels even before their first geometry save. They
 * have no persistent record yet, so only their identity/open status is shown. */
static void window_editor_live(const char *id, const char *title, gboolean visible, const char *location, gpointer user) {
   (void)visible;
   (void)location;
   WindowStateEditor *ui = user;
   if (!id || g_hash_table_contains(ui->listed_ids, id)) {
      return;
   }
   const char *pattern = gtk_entry_get_text(GTK_ENTRY(ui->regex_entry));
   GRegex *regex = g_object_get_data(G_OBJECT(ui->regex_entry), "rr-window-regex");
   if (*pattern && (!regex || (!g_regex_match(regex, id, 0, NULL) && (!title || !g_regex_match(regex, title, 0, NULL))))) {
      return;
   }
   GtkTreeIter row;
   unsigned flags = 0;
   rr_floating_panel_capabilities(id, &flags);
   gtk_list_store_append(ui->store, &row);
   gtk_list_store_set(ui->store, &row, WC_ID, id, WC_NAME, title && *title ? title : id, WC_OPEN, TRUE, WC_ZOOM, 100, WC_OPACITY, 100, WC_RESIZABLE,
                      (flags & RR_WINDOW_FLAG_RESIZABLE) != 0, WC_CLOSABLE, (flags & RR_WINDOW_FLAG_CLOSABLE) != 0, WC_MINIMIZABLE,
                      (flags & RR_WINDOW_FLAG_MINIMIZABLE) != 0, WC_FLOATING, (flags & RR_WINDOW_FLAG_FLOATING) != 0, WC_SHRINKWRAP,
                      (flags & RR_WINDOW_FLAG_SHRINKWRAP) != 0, WC_SCROLLBARS, (flags & RR_WINDOW_FLAG_SCROLLBARS) != 0, WC_RESIZABLE_DEFAULT, TRUE,
                      WC_CLOSABLE_DEFAULT, TRUE, WC_MINIMIZABLE_DEFAULT, TRUE, WC_FLOATING_DEFAULT, TRUE, WC_SHRINKWRAP_DEFAULT, TRUE, WC_SCROLLBARS_DEFAULT,
                      TRUE, -1);
}
static void window_editor_refresh_mark_label(WindowStateEditor *ui);
static void window_editor_refresh(GtkEditable *unused, gpointer user) {
   (void)unused;
   WindowStateEditor *ui = user;
   const char *pattern = gtk_entry_get_text(GTK_ENTRY(ui->regex_entry));
   GError *error = NULL;
   GRegex *regex = *pattern ? g_regex_new(pattern, G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, &error) : NULL;
   if (error) {
      gtk_label_set_text(GTK_LABEL(ui->status), error->message);
      g_error_free(error);
      return;
   }
   if (regex) {
      g_object_set_data_full(G_OBJECT(ui->regex_entry), "rr-window-regex", regex, (GDestroyNotify)g_regex_unref);
   } else {
      g_object_set_data(G_OBJECT(ui->regex_entry), "rr-window-regex", NULL);
   }
   gtk_list_store_clear(ui->store);
   g_hash_table_remove_all(ui->open_ids);
   g_hash_table_remove_all(ui->listed_ids);
   rr_floating_panel_foreach(window_editor_title, ui);
   rrclient_database_window_foreach(window_editor_append, ui);
   rr_floating_panel_foreach(window_editor_live, ui);
   window_editor_refresh_mark_label(ui);
   gint count = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(ui->store), NULL);
   char *msg = g_strdup_printf("%d visible records. Click Save Changes to apply.", count);
   gtk_label_set_text(GTK_LABEL(ui->status), msg);
   g_free(msg);
}
static void window_editor_refresh_clicked(GtkButton *button, gpointer user) {
   (void)button;
   window_editor_refresh(NULL, user);
}
static gboolean window_editor_row(WindowStateEditor *ui, const char *path, GtkTreeIter *iter, char **id) {
   if (!gtk_tree_model_get_iter_from_string(GTK_TREE_MODEL(ui->store), iter, path)) {
      return FALSE;
   }
   gtk_tree_model_get(GTK_TREE_MODEL(ui->store), iter, WC_ID, id, -1);
   return *id != NULL;
}
static rrclient_window_state_t *window_editor_edit(WindowStateEditor *ui, const char *id, GtkTreeIter *iter) {
   rrclient_window_state_t *s = g_hash_table_lookup(ui->staged, id);
   if (!s) {
      s = g_new0(rrclient_window_state_t, 1);
      gboolean rolled = FALSE, minimized = FALSE, hidden = FALSE, pinned = FALSE;
      gtk_tree_model_get(GTK_TREE_MODEL(ui->store), iter, WC_X, &s->x, WC_Y, &s->y, WC_W, &s->width, WC_H, &s->height, WC_ZOOM, &s->zoom, WC_OPACITY,
                         &s->opacity, WC_ROLLED, &rolled, WC_MINIMIZED, &minimized, WC_HIDDEN, &hidden, WC_PINNED, &pinned, -1);
      rrclient_window_state_t saved = {0};
      if (rrclient_database_window_load(id, &saved)) {
         s->flag_mask = saved.flag_mask;
         s->flag_values = saved.flag_values;
      }
      s->zoom -= 100; /* Model is human-readable percent, DB uses offset. */
      s->rolled = rolled;
      s->minimized = minimized;
      s->hidden = hidden;
      s->pinned = pinned;
      g_hash_table_insert(ui->staged, g_strdup(id), s);
   }
   return s;
}
static void window_editor_refresh_mark_label(WindowStateEditor *ui) {
   if (!ui->mark_button) {
      return;
   }
   GtkTreeIter iter;
   GtkTreeModel *model = GTK_TREE_MODEL(ui->store);
   gboolean any = FALSE;
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid; valid = gtk_tree_model_iter_next(model, &iter)) {
      gboolean marked = FALSE;
      gtk_tree_model_get(model, &iter, WC_DELETE, &marked, -1);
      if (marked) {
         any = TRUE;
         break;
      }
   }
   gtk_button_set_label(GTK_BUTTON(ui->mark_button), any ? "Unmark" : "Mark");
}
static void window_editor_toggle(GtkCellRendererToggle *cell, char *path, gpointer user) {
   WindowStateEditor *ui = user;
   GtkTreeIter iter;
   char *id = NULL;
   if (!window_editor_row(ui, path, &iter, &id)) {
      return;
   }
   int col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cell), "rr-col"));
   gboolean checked = FALSE;
   gtk_tree_model_get(GTK_TREE_MODEL(ui->store), &iter, col, &checked, -1);
   /* Snapshot original values before repainting the row: first-time
    * flag edits otherwise initialize staged state with the toggled value. */
   if (col == WC_OPEN) {
      g_free(id);
      return;
   } /* Informational only. */
   rrclient_window_state_t *state = col == WC_DELETE ? NULL : window_editor_edit(ui, id, &iter);
   gtk_list_store_set(ui->store, &iter, col, !checked, -1);
   if (col == WC_DELETE) {
      if (checked) {
         g_hash_table_remove(ui->delete_ids, id);
      } else {
         g_hash_table_add(ui->delete_ids, g_strdup(id));
      }
   } else {
      if (col == WC_ROLLED) {
         state->rolled = !checked;
      }
      if (col == WC_MINIMIZED) {
         state->minimized = !checked;
      }
      if (col == WC_HIDDEN) {
         state->hidden = !checked;
         g_hash_table_add(ui->visibility_edits, g_strdup(id));
      }
      if (col == WC_PINNED) {
         state->pinned = !checked;
      }
      unsigned flag = window_editor_flag(col);
      if (flag) {
         /* Each capability cycles: Default -> On -> Off -> Default.
          * GtkCellRendererToggle's inconsistent property makes inheritance
          * visually distinct from an explicit disabled preference. */
         int default_col = WC_RESIZABLE_DEFAULT + (col - WC_RESIZABLE);
         gboolean inherited = !(state->flag_mask & flag);
         if (inherited) {
            state->flag_mask |= flag;
            state->flag_values |= flag;
            gtk_list_store_set(ui->store, &iter, col, TRUE, default_col, FALSE, -1);
         } else if (state->flag_values & flag) {
            state->flag_values &= ~flag;
            gtk_list_store_set(ui->store, &iter, col, FALSE, default_col, FALSE, -1);
         } else {
            state->flag_mask &= ~flag;
            state->flag_values &= ~flag;
            unsigned live = 0;
            gboolean present = rr_floating_panel_capabilities(id, &live);
            gtk_list_store_set(ui->store, &iter, col, present ? (live & flag) != 0 : FALSE, default_col, TRUE, -1);
         }
      }
   }
   if (col == WC_DELETE) {
      window_editor_refresh_mark_label(ui);
   }
   g_free(id);
}
static void window_editor_number(GtkCellRendererText *cell, char *path, char *value, gpointer user) {
   WindowStateEditor *ui = user;
   GtkTreeIter iter;
   char *id = NULL;
   if (!window_editor_row(ui, path, &iter, &id)) {
      return;
   }
   int col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cell), "rr-col"));
   char *end = NULL;
   gint64 v = g_ascii_strtoll(value, &end, 10);
   int low = col == WC_ZOOM ? 0 : col == WC_OPACITY ? 30 : col == WC_W || col == WC_H ? 0 : -32768;
   int high = col == WC_ZOOM ? 300 : col == WC_OPACITY ? 100 : 32768;
   if (!*value || !end || *end || v < low || v > high) {
      gchar *msg = g_strdup_printf("Invalid value: expected %d to %d", low, high);
      gtk_label_set_text(GTK_LABEL(ui->status), msg);
      g_free(msg);
      g_free(id);
      return;
   }
   rrclient_window_state_t *s = window_editor_edit(ui, id, &iter);
   switch (col) {
      case WC_X:
         s->x = (int)v;
         break;
      case WC_Y:
         s->y = (int)v;
         break;
      case WC_W:
         s->width = (int)v;
         break;
      case WC_H:
         s->height = (int)v;
         break;
      case WC_ZOOM:
         s->zoom = (int)v - 100;
         break;
      case WC_OPACITY:
         s->opacity = (int)v;
         break;
      default:
         break;
   }
   gtk_list_store_set(ui->store, &iter, col, (int)v, -1);
   g_free(id);
}
static void window_editor_mark(GtkButton *button, gpointer user) {
   WindowStateEditor *ui = user;
   (void)button;
   gboolean any = FALSE;
   GtkTreeIter probe;
   GtkTreeModel *model = GTK_TREE_MODEL(ui->store);
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &probe); valid; valid = gtk_tree_model_iter_next(model, &probe)) {
      gboolean marked = FALSE;
      gtk_tree_model_get(model, &probe, WC_DELETE, &marked, -1);
      if (marked) {
         any = TRUE;
         break;
      }
   }
   gboolean value = !any;
   GtkTreeIter iter;
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid; valid = gtk_tree_model_iter_next(model, &iter)) {
      char *id = NULL;
      gtk_tree_model_get(model, &iter, WC_ID, &id, -1);
      if (id) {
         if (value) {
            g_hash_table_add(ui->delete_ids, g_strdup(id));
         } else {
            g_hash_table_remove(ui->delete_ids, id);
         }
         gtk_list_store_set(ui->store, &iter, WC_DELETE, value, -1);
      }
      g_free(id);
   }
   window_editor_refresh_mark_label(ui);
}
static void window_editor_message(GtkWindow *parent, GtkMessageType kind, const char *message) {
   GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, kind, GTK_BUTTONS_CLOSE, "%s", message);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}
/* The editor owns its staging state for as long as the Config page lives.
 * Switching tabs or using the top-right Window Tools shortcut preserves edits. */
static GtkWidget *config_sections, *config_window_page;
void gtk_config_show_window_state(void) {
   extern GtkWidget *main_notebook;
   if (!GTK_IS_NOTEBOOK(main_notebook) || !config_tab || !GTK_IS_NOTEBOOK(config_sections) || !config_window_page) {
      return;
   }
   gint outer = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), config_tab);
   gint inner = gtk_notebook_page_num(GTK_NOTEBOOK(config_sections), config_window_page);
   if (outer >= 0) {
      gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), outer);
   }
   if (inner >= 0) {
      gtk_notebook_set_current_page(GTK_NOTEBOOK(config_sections), inner);
   }
}
static void window_editor_free(GtkWidget *widget, gpointer data) {
   (void)widget;
   WindowStateEditor *ui = data;
   g_object_unref(ui->store);
   g_hash_table_destroy(ui->titles);
   g_hash_table_destroy(ui->open_ids);
   g_hash_table_destroy(ui->listed_ids);
   g_hash_table_destroy(ui->staged);
   g_hash_table_destroy(ui->delete_ids);
   g_hash_table_destroy(ui->visibility_edits);
   g_free(ui);
}
static void window_editor_save(GtkButton *button, gpointer data) {
   WindowStateEditor *ui = data;
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
   GArray *values = g_array_new(FALSE, FALSE, sizeof(rrclient_window_state_t));
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, ui->staged);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      g_ptr_array_add(ids, g_strdup(key));
      g_array_append_val(values, *(rrclient_window_state_t *)value);
   }
   char *error = NULL;
   if (rrclient_database_window_update_selected((const char *const *)ids->pdata, (const rrclient_window_state_t *)values->data, ids->len, &error)) {
      /* Hidden is a recovery control. Apply it to instantiated panels now;
       * geometry still takes effect on restart. Do not change visibility for
       * rows where the user only edited coordinates or dimensions. */
      for (guint i = 0; i < ids->len; i++) {
         const char *id = g_ptr_array_index(ids, i);
         if (g_hash_table_contains(ui->visibility_edits, id)) {
            rrclient_window_state_t *state = &g_array_index(values, rrclient_window_state_t, i);
            rr_floating_panel_set_visible_named(id, !state->hidden);
         }
         rrclient_window_state_t *state = &g_array_index(values, rrclient_window_state_t, i);
         /* Save-then-apply: this is a recovery editor, not merely a
          * configuration view for the next process launch. */
         rr_floating_panel_apply_capabilities(id, state->flag_mask, state->flag_values);
      }
      g_hash_table_remove_all(ui->visibility_edits);
      g_hash_table_remove_all(ui->staged);
      window_editor_refresh(NULL, ui);
      gtk_label_set_text(GTK_LABEL(ui->status), "Saved. Open panels updated immediately; geometry applies on restart.");
   } else {
      GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(button));
      window_editor_message(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_MESSAGE_ERROR, error ? error : "Unable to save window states");
   }
   g_free(error);
   g_array_unref(values);
   g_ptr_array_unref(ids);
}
static void window_editor_delete(GtkButton *button, gpointer data) {
   WindowStateEditor *ui = data;
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
   GHashTableIter iter;
   gpointer key;
   g_hash_table_iter_init(&iter, ui->delete_ids);
   while (g_hash_table_iter_next(&iter, &key, NULL)) {
      g_ptr_array_add(ids, g_strdup(key));
   }
   if (ids->len) {
      GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(button));
      GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
      GtkWidget *confirm = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                                  "Permanently clear %u saved window records? This cannot be undone.", ids->len);
      gtk_dialog_add_buttons(GTK_DIALOG(confirm), "_Cancel", GTK_RESPONSE_CANCEL, "_Clear saved state", GTK_RESPONSE_ACCEPT, NULL);
      gboolean accepted = gtk_dialog_run(GTK_DIALOG(confirm)) == GTK_RESPONSE_ACCEPT;
      gtk_widget_destroy(confirm);
      if (accepted) {
         char *error = NULL;
         if (rrclient_database_window_delete_selected((const char *const *)ids->pdata, ids->len, &error)) {
            g_hash_table_remove_all(ui->delete_ids);
            for (guint i = 0; i < ids->len; i++) {
               g_hash_table_remove(ui->staged, g_ptr_array_index(ids, i));
            }
            window_editor_refresh(NULL, ui);
         } else {
            window_editor_message(parent, GTK_MESSAGE_ERROR, error ? error : "Unable to delete window states");
         }
         g_free(error);
      }
   }
   g_ptr_array_unref(ids);
}
static void window_editor_discard(GtkButton *button, gpointer data) {
   (void)button;
   WindowStateEditor *ui = data;
   g_hash_table_remove_all(ui->staged);
   g_hash_table_remove_all(ui->delete_ids);
   g_hash_table_remove_all(ui->visibility_edits);
   window_editor_refresh(NULL, ui);
}
static GtkWidget *window_state_editor_page(void) {
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(box), 6);
   GtkWidget *note = gtk_label_new(
      "Saved windows and instantiated panels are listed; use Open only to filter. Open is read-only. "
      "Edit saved geometry and window properties (double-click numbers or toggle checkboxes). "
      "Capability cells cycle Default (dash) → On (checked) → Off (empty). "
      "Capability flags override each panel's defaults after Save Changes; modal grabs and temporary visibility remain system-managed. "
      "Zoom and opacity are percentages. Save Changes applies capabilities and visibility to open panels immediately; geometry applies on restart.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_label_set_xalign(GTK_LABEL(note), 0);
   gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 6);
   WindowStateEditor *ui = g_new0(WindowStateEditor, 1);
   ui->titles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   ui->staged = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   ui->delete_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   ui->visibility_edits = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   ui->open_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   ui->listed_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   ui->store = gtk_list_store_new(WC_COUNT, G_TYPE_BOOLEAN, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT,
                                  G_TYPE_INT, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN,
                                  G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN,
                                  G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
   GtkWidget *filter = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(filter), gtk_label_new("Regex (ID/name):"), FALSE, FALSE, 0);
   ui->regex_entry = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(ui->regex_entry), "All windows (empty), or e.g. ^sdr|spectrum");
   gtk_box_pack_start(GTK_BOX(filter), ui->regex_entry, TRUE, TRUE, 0);
   ui->open_only = gtk_check_button_new_with_label("Open only");
   gtk_box_pack_start(GTK_BOX(filter), ui->open_only, FALSE, FALSE, 0);
   g_signal_connect(ui->open_only, "toggled", G_CALLBACK(window_editor_refresh), ui);
   gtk_box_pack_start(GTK_BOX(box), filter, FALSE, FALSE, 4);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   GtkWidget *tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui->store));
   gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(tree), TRUE);
   /* Trailing DEFAULT columns only drive tri-state renderer styling. */
   for (int col = 0; col <= WC_OPEN; col++) {
      const char *labels[] = {"Delete",    "Window ID", "Name", "X",      "Y",     "W",    "H",         "Zoom %", "Opacity %",  "Rolled",
                              "Minimized", "Hide",      "Pin",  "Resize", "Close", "Min.", "FloatOnly", "Wrap",   "Scrollable", "Open"};
      GtkCellRenderer *renderer;
      if (col == WC_DELETE || col >= WC_ROLLED) {
         renderer = gtk_cell_renderer_toggle_new();
         g_object_set_data(G_OBJECT(renderer), "rr-col", GINT_TO_POINTER(col));
         if (col == WC_OPEN) {
            g_object_set(renderer, "activatable", FALSE, NULL);
         } else {
            g_signal_connect(renderer, "toggled", G_CALLBACK(window_editor_toggle), ui);
         }

      } else {
         renderer = gtk_cell_renderer_text_new();
         if (col >= WC_X) {
            g_object_set(renderer, "editable", TRUE, NULL);
            g_object_set_data(G_OBJECT(renderer), "rr-col", GINT_TO_POINTER(col));
            g_signal_connect(renderer, "edited", G_CALLBACK(window_editor_number), ui);
         }
      }
      GtkTreeViewColumn *column =
         gtk_tree_view_column_new_with_attributes(labels[col], renderer, col == WC_DELETE || col >= WC_ROLLED ? "active" : "text", col, NULL);
      if (window_editor_flag(col)) {
         gtk_tree_view_column_add_attribute(column, renderer, "inconsistent", WC_RESIZABLE_DEFAULT + (col - WC_RESIZABLE));
      }
      /* Autosize Window ID to its longest visible value and keep checkbox
       * columns as narrow as their labels. Name takes remaining width. */
      if (col == WC_NAME) {
         gtk_tree_view_column_set_min_width(column, 180);
         gtk_tree_view_column_set_expand(column, TRUE);
         g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
      } else {
         gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_AUTOSIZE);
         gtk_tree_view_column_set_expand(column, FALSE);
      }
      gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);
   }
   gtk_container_add(GTK_CONTAINER(scroll), tree);
   gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
   ui->status = gtk_label_new("");
   rr_gtk_status_watch(ui->status,"gtk.audio-devices",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(ui->status), 0);
   gtk_box_pack_start(GTK_BOX(box), ui->status, FALSE, FALSE, 4);
   g_signal_connect(ui->regex_entry, "changed", G_CALLBACK(window_editor_refresh), ui);
   window_editor_refresh(NULL, ui);
   GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   GtkWidget *refresh = gtk_button_new_with_label("Refresh");
   ui->mark_button = gtk_button_new_with_label("Mark");
   GtkWidget *save = gtk_button_new_with_label("Save Changes");
   GtkWidget *discard = gtk_button_new_with_label("Discard Changes");
   GtkWidget *del = gtk_button_new_with_label("Delete");
   gtk_widget_set_tooltip_text(del, "Delete marked saved window records (confirmation required)");
   g_signal_connect(refresh, "clicked", G_CALLBACK(window_editor_refresh_clicked), ui);
   g_signal_connect(ui->mark_button, "clicked", G_CALLBACK(window_editor_mark), ui);
   g_signal_connect(save, "clicked", G_CALLBACK(window_editor_save), ui);
   g_signal_connect(discard, "clicked", G_CALLBACK(window_editor_discard), ui);
   g_signal_connect(del, "clicked", G_CALLBACK(window_editor_delete), ui);
   gtk_box_pack_start(GTK_BOX(actions), refresh, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(actions), ui->mark_button, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(actions), save, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(actions), discard, FALSE, FALSE, 0);
   GtkWidget *gap = gtk_label_new("");
   gtk_box_pack_start(GTK_BOX(actions), gap, TRUE, TRUE, 0);
   gtk_box_pack_end(GTK_BOX(actions), del, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), actions, FALSE, FALSE, 0);
   window_editor_refresh_mark_label(ui);
   g_signal_connect(box, "destroy", G_CALLBACK(window_editor_free), ui);
   return box;
}

static void on_compact_db_button(GtkButton *button, gpointer userdata) {
   (void)userdata;
   GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Compact client database", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Compact DB", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 480, 420);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 4);
   GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(body), 10);
   gtk_container_add(GTK_CONTAINER(scroll), body);
   GtkWidget *description = gtk_label_new("VACUUM always reclaims free SQLite pages. Check any records you also want "
                                          "to expire. All boxes start unchecked; temporary offline devices and their "
                                          "connections are never deleted automatically. Restart rrclient after "
                                          "removing saved audio routes or UI state to clear active in-memory state.");
   gtk_label_set_xalign(GTK_LABEL(description), 0);
   gtk_label_set_line_wrap(GTK_LABEL(description), TRUE);
   gtk_box_pack_start(GTK_BOX(body), description, FALSE, FALSE, 4);
   compact_db_choices_t choices = {0};
   const char *ui_labels[] = {"All saved window positions, sizes, and zoom", "Saved patchbay block positions (not connections)"};
   compact_db_category(body, "UI State", &choices, 0, ui_labels, G_N_ELEMENTS(ui_labels));
   const char *audio_labels[] = {"All named audio routing presets", "All secondary audio-device mixers and saved connections"};
   compact_db_category(body, "Audio", &choices, 2, audio_labels, G_N_ELEMENTS(audio_labels));
   const char *sdr_labels[] = {"Unreachable/unknown SDR status older than 90 days", "SDR connection history older than 180 days (favorites preserved)"};
   compact_db_category(body, "SDR", &choices, 4, sdr_labels, G_N_ELEMENTS(sdr_labels));
   GtkWidget *bulk = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   GtkWidget *all = gtk_button_new_with_label("+ All");
   GtkWidget *none = gtk_button_new_with_label("− All");
   g_object_set_data(G_OBJECT(all), "rr-select", GINT_TO_POINTER(1));
   g_signal_connect(all, "clicked", G_CALLBACK(compact_db_toggle_all), &choices);
   g_signal_connect(none, "clicked", G_CALLBACK(compact_db_toggle_all), &choices);
   gtk_box_pack_start(GTK_BOX(bulk), all, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(bulk), none, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(body), bulk, FALSE, FALSE, 6);
   gtk_widget_show_all(dialog);
   gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   unsigned flags = 0;
   const unsigned bits[] = {RR_DB_CLEAN_UI_WINDOWS,   RR_DB_CLEAN_UI_LAYOUT,  RR_DB_CLEAN_AUDIO_PRESETS,
                            RR_DB_CLEAN_AUDIO_ROUTES, RR_DB_CLEAN_SDR_STATUS, RR_DB_CLEAN_SDR_HISTORY};
   if (accepted) {
      for (unsigned i = 0; i < G_N_ELEMENTS(bits); i++) {
         if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(choices.checks[i]))) {
            flags |= bits[i];
         }
      }
   }
   gtk_widget_destroy(dialog);
   if (!accepted) {
      return;
   }
   if (flags) {
      GtkWidget *confirm = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                                  "Delete selected saved records and compact the database? This cannot be undone without a backup.");
      gtk_dialog_add_buttons(GTK_DIALOG(confirm), "_Cancel", GTK_RESPONSE_CANCEL, "_Delete selected records", GTK_RESPONSE_ACCEPT, NULL);
      accepted = gtk_dialog_run(GTK_DIALOG(confirm)) == GTK_RESPONSE_ACCEPT;
      gtk_widget_destroy(confirm);
      if (!accepted) {
         return;
      }
   }
   gint64 before = 0, after = 0;
   char *reason = NULL;
   gboolean ok = rrclient_database_compact_selected(flags, &before, &after, &reason);
   gchar *message = ok ? g_strdup_printf("Database compacted: %" G_GINT64_FORMAT " KiB to %" G_GINT64_FORMAT " KiB.", before / 1024, after / 1024)
                       : g_strdup_printf("Unable to compact client.db: %s", reason ? reason : "Unknown error");
   GtkWidget *done = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, ok ? GTK_MESSAGE_INFO : GTK_MESSAGE_ERROR,
                                            GTK_BUTTONS_CLOSE, "%s", message);
   gtk_dialog_run(GTK_DIALOG(done));
   gtk_widget_destroy(done);
   g_free(message);
   g_free(reason);
}

/* A compact, fresh projection of the same typed global configuration.
 * Match complete debug components, not arbitrary substrings like debugger. */
static gboolean cfg_debug_key(const char *key) {
   if (g_str_has_prefix(key, "debug.") || g_str_has_prefix(key, "profiling.")) return TRUE;
   for (const char *p = strstr(key, ".debug"); p; p = strstr(p + 6, ".debug"))
      if (!p[6] || p[6] == '.') return TRUE;
   return FALSE;
}

static void debug_current_refresh(GtkWidget *widget, gpointer data) {
   (void)widget;
   GtkWidget *label = data;
   const defconfig_t *def = g_object_get_data(G_OBJECT(label), "rr-debug-definition");
   const char *value = cfg_get(def->key);
   gtk_label_set_text(GTK_LABEL(label), def->type == DEFCONFIG_PASSWORD ? "********" : value ? value : def->val ? def->val : "");
}

static void debug_open_script_debugger(GtkButton *button, gpointer user) {
   (void)button;
   gtk_popover_popdown(GTK_POPOVER(user));
   gtk_scripts_debug_open();
}
static void debug_open_log_settings(GtkButton *button, gpointer user) {
   (void)button;
   gtk_popover_popdown(GTK_POPOVER(user));
   gtk_log_settings_open();
}

/* Bug reports deliberately include a previewable text log, not the configuration
 * database. Every artifact is staged in a private temporary directory. */
static gchar *bug_report_redact(const gchar *source) {
   gchar *result = g_strdup(source ? source : "");
   const gchar *home = g_get_home_dir();
   const gchar *user = g_get_user_name();
   if (home && *home) {
      gchar **parts = g_strsplit(result, home, -1);
      g_free(result);
      result = g_strjoinv("$HOME", parts);
      g_strfreev(parts);
   }
   if (user && strlen(user) > 2) {
      gchar *quoted = g_regex_escape_string(user, -1);
      gchar *pattern = g_strdup_printf("(?<![A-Za-z0-9_])%s(?![A-Za-z0-9_])", quoted);
      GRegex *regex = g_regex_new(pattern, 0, 0, NULL);
      if (regex) {
         gchar *next = g_regex_replace_literal(regex, result, -1, 0, "$USER", 0, NULL);
         if (next) { g_free(result); result = next; }
         g_regex_unref(regex);
      }
      g_free(pattern);
      g_free(quoted);
   }
   const struct { const gchar *pattern, *replacement; } rules[] = {
      {"(?i)\\b[A-R]{2}[0-9]{2}[A-X]{2}(?:[0-9]{2})?\\b", "$GRID"},
      {"(?i)\\b[[:alnum:]._%+-]+@[[:alnum:].-]+\\.[A-Za-z]{2,}\\b", "$EMAIL"},
      {"(?i)(password|passwd|token|secret|authorization)([ \t]*[:=][ \t]*)([^ \t\r\n,;]+)", "\\1\\2$REDACTED"}
   };
   for (guint i = 0; i < G_N_ELEMENTS(rules); i++) {
      GError *error = NULL;
      GRegex *regex = g_regex_new(rules[i].pattern, G_REGEX_OPTIMIZE, 0, &error);
      if (regex) {
         gchar *next = g_regex_replace(regex, result, -1, 0, rules[i].replacement, 0, &error);
         if (next) { g_free(result); result = next; }
         g_regex_unref(regex);
      }
      if (error) g_error_free(error);
   }
   return result;
}

static gchar *bug_report_log_path(void) {
   const gchar *configured = cfg_get("log.file");
   if (!configured || !*configured || !strcmp(configured, "-")) return NULL;
   if (!strcmp(configured, "~")) return g_strdup(g_get_home_dir());
   if (g_str_has_prefix(configured, "~/"))
      return g_build_filename(g_get_home_dir(), configured + 2, NULL);
   if (g_path_is_absolute(configured)) return g_strdup(configured);
   return g_build_filename(g_get_current_dir(), configured, NULL);
}

static void bug_report_error(GtkWindow *parent, const gchar *error) {
   GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "Could not save bug report");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", error ? error : "Unknown error");
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}

static gboolean bug_report_capture(const gchar *filename, GError **error) {
   if (!GTK_IS_WIDGET(main_window) || !gtk_widget_get_window(main_window)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Main window is not available for screenshot");
      return FALSE;
   }
   GdkWindow *window = gtk_widget_get_window(main_window);
   gint width = gdk_window_get_width(window), height = gdk_window_get_height(window);
   GdkPixbuf *pixbuf = gdk_pixbuf_get_from_window(window, 0, 0, width, height);
   if (!pixbuf) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not capture main window");
      return FALSE;
   }
   gboolean success = gdk_pixbuf_save(pixbuf, filename, "png", error, NULL);
   g_object_unref(pixbuf);
   return success;
}

static void debug_open_bug_report(GtkButton *button, gpointer popover) {
   (void)button;
   gtk_popover_popdown(GTK_POPOVER(popover));
   GtkWindow *parent = GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Create Bug Report", parent,
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      "_Cancel", GTK_RESPONSE_CANCEL, "_Save Report", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 760, 540);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(area), 12);
   gtk_box_set_spacing(GTK_BOX(area), 9);
   GtkWidget *intro = gtk_label_new("Review the diagnostic log before saving. The archive remains on your computer until you share it.");
   gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
   gtk_label_set_xalign(GTK_LABEL(intro), 0);
   gtk_box_pack_start(GTK_BOX(area), intro, FALSE, FALSE, 0);
   GtkWidget *redact = gtk_check_button_new_with_label("Redact usernames, home paths, grid squares and common secrets");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(redact), TRUE);
   gtk_box_pack_start(GTK_BOX(area), redact, FALSE, FALSE, 0);
   GtkWidget *screenshot = gtk_check_button_new_with_label("Include screenshot of entire client window");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(screenshot), TRUE);
   gtk_box_pack_start(GTK_BOX(area), screenshot, FALSE, FALSE, 0);
   GtkWidget *warning = gtk_label_new("Redaction is best-effort. SQL traces and screenshots may contain sensitive information; inspect before sharing.");
   gtk_label_set_line_wrap(GTK_LABEL(warning), TRUE);
   gtk_label_set_xalign(GTK_LABEL(warning), 0);
   gtk_box_pack_start(GTK_BOX(area), warning, FALSE, FALSE, 0);
   GtkWidget *loglabel = gtk_label_new("Log preview (editable — remove any lines you do not wish to share):");
   gtk_label_set_xalign(GTK_LABEL(loglabel), 0);
   gtk_box_pack_start(GTK_BOX(area), loglabel, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   GtkWidget *view = gtk_text_view_new();
   gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_NONE);
   gtk_container_add(GTK_CONTAINER(scroll), view);
   gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
   gchar *logfile = bug_report_log_path();
   gchar *contents = NULL;
   gsize length = 0;
   GError *read_error = NULL;
   if (logfile && g_file_get_contents(logfile, &contents, &length, &read_error)) {
      /* Bound the dialog and archive size to the tail of the active log. */
      if (length > 4 * 1024 * 1024) {
         gchar *tail = g_strdup(contents + length - 4 * 1024 * 1024);
         g_free(contents);
         contents = tail;
      }
      if (!g_utf8_validate(contents, -1, NULL)) {
         gchar *valid = g_utf8_make_valid(contents, -1);
         g_free(contents);
         contents = valid;
      }
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), contents, -1);
   } else {
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
         "Runtime log file unavailable. Add details here before saving.\n", -1);
   }
   g_clear_error(&read_error);
   g_free(contents);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) != GTK_RESPONSE_ACCEPT) {
      gtk_widget_destroy(dialog);
      g_free(logfile);
      return;
   }
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
   GtkTextIter begin, end;
   gtk_text_buffer_get_bounds(buffer, &begin, &end);
   gchar *edited = gtk_text_buffer_get_text(buffer, &begin, &end, FALSE);
   gboolean do_redact = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(redact));
   gboolean do_screenshot = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(screenshot));
   gchar *safe = do_redact ? bug_report_redact(edited) : g_strdup(edited);
   g_free(edited);

   GError *error = NULL;
   gchar *root = g_build_filename(g_get_user_data_dir(), "rustyrig", "bug-reports", NULL);
   gchar *work = NULL, *archive = NULL, *log_output = NULL, *meta = NULL, *png = NULL;
   gboolean ok = (g_mkdir_with_parents(root, 0700) == 0);
   if (!ok) g_set_error(&error, G_IO_ERROR, g_io_error_from_errno(errno), "Cannot create %s: %s", root, g_strerror(errno));
   if (ok) {
      work = g_dir_make_tmp("rustyrig-bug-report-XXXXXX", &error);
      ok = work != NULL;
   }
   if (ok) {
      log_output = g_build_filename(work, "rrclient.log", NULL);
      ok = g_file_set_contents(log_output, safe, -1, &error);
   }
   if (ok) {
      meta = g_build_filename(work, "report.txt", NULL);
      gchar *details = g_strdup_printf("RustyRig client bug report\nRedaction: %s\nScreenshot: %s\nSource log: %s\n",
         do_redact ? "enabled" : "disabled", do_screenshot ? "included" : "not included",
         do_redact ? "$LOGFILE" : (logfile ? logfile : "(unavailable)"));
      ok = g_file_set_contents(meta, details, -1, &error);
      g_free(details);
   }
   if (ok && do_screenshot) {
      png = g_build_filename(work, "rrclient-main.png", NULL);
      gtk_widget_hide(dialog);
      while (gtk_events_pending()) gtk_main_iteration();
      ok = bug_report_capture(png, &error);
   }
   if (ok) {
      GDateTime *now = g_date_time_new_now_local();
      gchar *stamp = g_date_time_format(now, "%Y-%m-%d_%H-%M-%S");
#ifdef PACKAGE_VERSION
      const gchar *version = PACKAGE_VERSION;
#else
      const gchar *version = "unknown";
#endif
      gchar *filename = g_strdup_printf("%s rrclient %s.tgz", stamp, version);
      archive = g_build_filename(root, filename, NULL);
      const gchar *argv[] = {"tar", "-czf", archive, "-C", work, ".", NULL};
      gint exit_status = 0;
      gchar *stderr_text = NULL;
      ok = g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &stderr_text, &exit_status, &error);
      if (ok) ok = g_spawn_check_wait_status(exit_status, &error);
      if (!ok && error == NULL) g_set_error(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "tar failed: %s", stderr_text ? stderr_text : "unknown error");
      g_free(stderr_text);
      g_free(filename);
      g_free(stamp);
      g_date_time_unref(now);
   }
   gtk_widget_destroy(dialog);
   if (work) {
      if (png) g_unlink(png);
      if (log_output) g_unlink(log_output);
      if (meta) g_unlink(meta);
      g_rmdir(work);
   }
   if (ok) {
      /* The path is only presented after tar has returned successfully. */
      gtk_bug_report_saved(archive);
   } else {
      if (archive) g_unlink(archive);
      bug_report_error(parent, error ? error->message : "Unable to create archive");
   }
   g_clear_error(&error);
   g_free(png);
   g_free(meta);
   g_free(log_output);
   g_free(work);
   g_free(root);
   g_free(archive);
   g_free(logfile);
   g_free(safe);
}

static void debug_popover_refresh(GtkWidget *popover, gpointer unused) {
   (void)unused;
   GtkWidget *old = gtk_bin_get_child(GTK_BIN(popover));
   if (old) gtk_widget_destroy(old);
   GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(body), 8);
   GtkWidget *debugger = gtk_button_new_with_label("Script Debugger");
   gtk_widget_set_halign(debugger, GTK_ALIGN_START);
   gtk_widget_set_tooltip_text(debugger, "Open the RustyScript debugger");
   g_signal_connect(debugger, "clicked", G_CALLBACK(debug_open_script_debugger), popover);
   GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(actions), debugger, FALSE, FALSE, 0);
   GtkWidget *logs = rr_icon_button("settings");
   gtk_button_set_label(GTK_BUTTON(logs), "Log Settings");
   gtk_widget_set_tooltip_text(logs, "Open the Log tab's Logger Settings dialog");
   g_signal_connect(logs, "clicked", G_CALLBACK(debug_open_log_settings), popover);
   gtk_box_pack_start(GTK_BOX(actions), logs, FALSE, FALSE, 0);
   GtkWidget *report = gtk_button_new_with_label("Bug Report");
   gtk_widget_set_tooltip_text(report, "Review logs, redact sensitive text and save a diagnostic archive");
   g_signal_connect(report, "clicked", G_CALLBACK(debug_open_bug_report), popover);
   gtk_box_pack_start(GTK_BOX(actions), report, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(body), actions, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroll, 720, 320);
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   const char *head[] = {"Setting", "Default", "Current", "Edit", "Description"};
   for (int c = 0; c < 5; c++) {
      GtkWidget *label = gtk_label_new(head[c]);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_grid_attach(GTK_GRID(grid), label, c, 0, 1, 1);
   }
   int row = 1;
   for (const defconfig_t *def = defcfg; def->key; ++def) {
      if (!cfg_debug_key(def->key)) continue;
      const char *value = cfg_get(def->key);
      GtkWidget *editor = cfg_editor_widget(def, value ? value : def->val, NULL);
      if (!editor) continue;
      GtkWidget *name = gtk_label_new(def->key);
      GtkWidget *initial = gtk_label_new(def->type == DEFCONFIG_PASSWORD ? "********" : def->val ? def->val : "");
      GtkWidget *current = gtk_label_new("");
      GtkWidget *help = gtk_label_new(def->help ? def->help : "");
      gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
      gtk_label_set_max_width_chars(GTK_LABEL(help), 40);
      gtk_label_set_xalign(GTK_LABEL(help), 0);
      gtk_label_set_xalign(GTK_LABEL(name), 0);
      gtk_label_set_xalign(GTK_LABEL(initial), 0);
      gtk_label_set_xalign(GTK_LABEL(current), 0);
      g_object_set_data(G_OBJECT(current), "rr-debug-definition", (gpointer)def);
      debug_current_refresh(NULL, current);
      if (GTK_IS_ENTRY(editor) || GTK_IS_COMBO_BOX(editor))
         g_signal_connect_object(editor, "changed", G_CALLBACK(debug_current_refresh), current, 0);
      else if (GTK_IS_TOGGLE_BUTTON(editor))
         g_signal_connect_object(editor, "toggled", G_CALLBACK(debug_current_refresh), current, 0);
      else if (GTK_IS_BOX(editor)) {
         GList *children = gtk_container_get_children(GTK_CONTAINER(editor));
         for (GList *it = children; it; it = it->next)
            if (GTK_IS_TOGGLE_BUTTON(it->data))
               g_signal_connect_object(it->data, "toggled", G_CALLBACK(debug_current_refresh), current, 0);
         g_list_free(children);
      }
      gtk_grid_attach(GTK_GRID(grid), name, 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), initial, 1, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), current, 2, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), editor, 3, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), help, 4, row++, 1, 1);
   }
   gtk_container_add(GTK_CONTAINER(scroll), grid);
   gtk_box_pack_start(GTK_BOX(body), scroll, TRUE, TRUE, 0);
   GtkWidget *save = gtk_button_new_with_label("Save Config");
   g_signal_connect(save, "clicked", G_CALLBACK(on_save_config_button), NULL);
   gtk_box_pack_start(GTK_BOX(body), save, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(popover), body);
   gtk_widget_show_all(body);
}

GtkWidget *gtk_debug_menu_button_new(void);
GtkWidget *gtk_debug_menu_button_new(void) {
   GtkWidget *button = gtk_menu_button_new();
   gtk_button_set_image(GTK_BUTTON(button), rr_icon_new("script-debugger"));
   gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
   gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
   gtk_widget_set_tooltip_text(button, "Debug: Script Debugger, Log Settings and profiling");
   atk_object_set_name(gtk_widget_get_accessible(button), "Debug");
   GtkWidget *popover = gtk_popover_new(button);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
   g_signal_connect(popover, "show", G_CALLBACK(debug_popover_refresh), NULL);
   return button;
}

GtkWidget *init_config_tab(void) {
   GtkWidget *nw = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

   GtkWidget *settings = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(header), 6);
   gtk_box_pack_start(GTK_BOX(settings), header, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(header), gtk_label_new("Filter:"), FALSE, FALSE, 0);
   GtkWidget *search = gtk_search_entry_new();
   gtk_entry_set_width_chars(GTK_ENTRY(search), 14);
   gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Filter config… (=key, ^prefix)");
   gtk_widget_set_tooltip_text(
      search, "Filter keys and descriptions (case-insensitive). =audio: keys containing audio; ^debug: keys starting with debug. Clear to show all fields.");
   gtk_box_pack_start(GTK_BOX(header), search, FALSE, FALSE, 0);
   GtkWidget *config_label = gtk_label_new("Click Save Config to apply changes.");
   gtk_label_set_ellipsize(GTK_LABEL(config_label), PANGO_ELLIPSIZE_END);
   gtk_widget_set_hexpand(config_label, TRUE);
   gtk_box_pack_start(GTK_BOX(header), config_label, FALSE, FALSE, 0);

   GtkWidget *cfg_list;
   GtkWidget *cfg_panel = cfg_editor_panel(&cfg_list);
   cfg_list_state_t *filter_state = g_object_get_data(G_OBJECT(cfg_panel), "cfg-list-state");
   g_signal_connect(search, "changed", G_CALLBACK(cfg_editor_filter_changed), filter_state);
   gtk_widget_set_vexpand(cfg_panel, TRUE);
   gtk_box_pack_start(GTK_BOX(settings), cfg_panel, TRUE, TRUE, 0);
   GtkWidget *sections = gtk_notebook_new();
   config_sections = sections;
   gtk_notebook_set_scrollable(GTK_NOTEBOOK(sections), TRUE);
   /* The notebook's minimum height is the maximum of every page, even an
    * inactive page. At >100% zoom it used to push the bottom action bar
    * outside the main pane. Bound the content with its own viewport so
    * only the content scrolls, never the Save/Reload toolbar. */
   GtkWidget *content_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(content_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(content_scroll), 1);
   gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(content_scroll), 1);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(content_scroll), FALSE);
   gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(content_scroll), FALSE);
   gtk_widget_set_hexpand(content_scroll, TRUE);
   gtk_widget_set_vexpand(content_scroll, TRUE);
   gtk_container_add(GTK_CONTAINER(content_scroll), sections);
   gtk_box_pack_start(GTK_BOX(nw), content_scroll, TRUE, TRUE, 0);
   gtk_notebook_append_page(GTK_NOTEBOOK(sections), settings, gtk_label_new("Settings"));
   gtk_notebook_append_page(GTK_NOTEBOOK(sections), cfg_theme_panel(), gtk_label_new("Theme"));
   gtk_notebook_append_page(GTK_NOTEBOOK(sections), client_audio_setup_panel(), gtk_label_new("Audio Devices"));
   gtk_notebook_append_page(GTK_NOTEBOOK(sections), watched_calls_panel(), gtk_label_new("Watched Calls"));
   config_window_page = window_state_editor_page();
   gtk_notebook_append_page(GTK_NOTEBOOK(sections), config_window_page, gtk_label_new("Window State"));

   /* The complete action row must not set the notebook's minimum width.
    * At narrow dock widths, scroll the actions instead of hiding the
    * rightmost controls or forcing the main workspace offscreen. */
   GtkWidget *action_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(action_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(action_scroll), 1);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(action_scroll), FALSE);
   gtk_widget_set_hexpand(action_scroll, TRUE);
   GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(buttons), 6);
   gtk_widget_set_halign(buttons, GTK_ALIGN_START);
   gtk_container_add(GTK_CONTAINER(action_scroll), buttons);
   gtk_box_pack_start(GTK_BOX(nw), action_scroll, FALSE, FALSE, 0);

   GtkWidget *btn_savecfg = config_action_button("Save Config", "document-save-symbolic", "Save client configuration to client.db");
   g_signal_connect(btn_savecfg, "clicked", G_CALLBACK(on_save_config_button), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), btn_savecfg, FALSE, FALSE, 0);

   GtkWidget *btn_reloadcfg =
      config_action_button("Reload", "view-refresh-symbolic", "Choose whether to reload file bootstrap or saved database configuration");
   g_signal_connect(btn_reloadcfg, "clicked", G_CALLBACK(on_reload_config_button), (gpointer)config_file);
   gtk_box_pack_start(GTK_BOX(buttons), btn_reloadcfg, FALSE, FALSE, 0);

   event_on_message_domain_token(RRCLIENT_BACKUP_RESULT, gtk_backup_feedback, NULL, "gtk");
   GtkWidget *btn_compact =
      config_action_button("Compact DB", "document-properties-symbolic", "VACUUM client.db to reclaim free pages; saved device routes remain intact");
   g_signal_connect(btn_compact, "clicked", G_CALLBACK(on_compact_db_button), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), btn_compact, FALSE, FALSE, 0);
   GtkWidget *btn_backup = config_action_button("Backup", "document-save-as-symbolic", "Export encrypted SQL or SQL + private identity keys");
   g_signal_connect(btn_backup, "clicked", G_CALLBACK(gtk_backup_action), GINT_TO_POINTER(0));
   gtk_box_pack_start(GTK_BOX(buttons), btn_backup, FALSE, FALSE, 0);
   GtkWidget *btn_import = config_action_button("Import", "document-open-symbolic", "Restore a password-protected RustyRig backup; restart afterwards");
   g_signal_connect(btn_import, "clicked", G_CALLBACK(gtk_backup_action), GINT_TO_POINTER(1));
   gtk_box_pack_start(GTK_BOX(buttons), btn_import, FALSE, FALSE, 0);
   GtkWidget *json_export = config_action_button("Export JSON", "document-save-as-symbolic", "Export chosen settings without a database dump");
   GtkWidget *json_import = config_action_button("Import JSON", "document-open-symbolic", "Merge chosen settings from portable JSON");
   g_object_set_data(G_OBJECT(json_import), "portable-import", GINT_TO_POINTER(1));
   g_signal_connect(json_export, "clicked", G_CALLBACK(gtk_portable_json_action), NULL);
   g_signal_connect(json_import, "clicked", G_CALLBACK(gtk_portable_json_action), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), json_export, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(buttons), json_import, FALSE, FALSE, 0);
   static gboolean portable_feedback_registered = FALSE;
   if (!portable_feedback_registered) {
      rr_event_token_t token = event_on_domain_token("client.receiver-directory.favorites-transfer", gtk_portable_json_feedback, NULL, "gtk");
      if (token) {
         extern bool rr_module_token_add(rr_event_token_t token);
         rr_module_token_add(token);
         portable_feedback_registered = TRUE;
      }
   }

   GtkWidget *btn_station =
      config_action_button("Station Location", "mark-location-symbolic", "Edit station callsign and Maidenhead grid; an empty grid follows the active rig");
   g_signal_connect_swapped(btn_station, "clicked", G_CALLBACK(rr_gtk_map_station_settings_show), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), btn_station, FALSE, FALSE, 0);

   GtkWidget *btn_certificates = gtk_certificates_button_new();
   gtk_box_pack_start(GTK_BOX(buttons), btn_certificates, FALSE, FALSE, 0);

   GtkWidget *btn_fullscreen = config_action_button("Toggle Fullscreen", "view-fullscreen-symbolic", "Toggle fullscreen mode");
   g_signal_connect(btn_fullscreen, "clicked", G_CALLBACK(on_fullscreen_button), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), btn_fullscreen, FALSE, FALSE, 0);

   /* One empty text row separates destructive/config actions from main tabs. */
   GtkWidget *spacer = gtk_label_new(" ");
   gtk_widget_set_sensitive(spacer, FALSE);
   gtk_box_pack_start(GTK_BOX(nw), spacer, FALSE, FALSE, 0);

   return nw;
}

static void remote_edit_complete(const char *event, const char *text, rrconn_t *client, void *data) {
   EditorContext *ctx = data;
   dict *d = json2dict(text);

   if (!d) {
      return;
   }

   if (!strcmp(dict_get(d, "file.local", ""), ctx->filepath)) {
      ctx->remote_pending = false;
      gtk_widget_set_sensitive(ctx->save_button, TRUE);
      const char *error = dict_get(d, "file.error", "");

      if (*error) {
         ctx->modified = TRUE;
         GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                                    "Remote save failed: %s", error);
         g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
         gtk_widget_show(dialog);
      }
   }
   dict_free(d);
}

/* Reuse the text editor, but saving publishes to the remote share and never applies that configuration to the local client. Caller owns data on failure. */
bool gui_file_editor_open_remote(const char *local, const char *title, bool (*save)(const char *, void *), void *data, GDestroyNotify destroy) {
   if (active_editor) {
      return false;
   }
   struct stat st;

   if (stat(local, &st) || !S_ISREG(st.st_mode) || st.st_size > 1048576) {
      return false;
   }
   gchar *text = NULL;
   gsize size;

   if (!g_file_get_contents(local, &text, &size, NULL)) {
      return false;
   }
   bool valid = g_utf8_validate(text, size, NULL) && !memchr(text, 0, size);
   g_free(text);

   if (!valid) {
      return false;
   }
   gui_file_editor_open(local);
   EditorContext *ctx = active_editor;

   if (!ctx) {
      return false;
   }
   ctx->remote_save = save;
   ctx->remote_data = data;
   ctx->remote_destroy = destroy;
   ctx->remote_token = event_on_domain_token("client.files.complete", remote_edit_complete, ctx, "gtk");
   gtk_widget_hide(ctx->save_as);
   char *remote_base = g_path_get_basename(title && *title ? title : local);
   char *remote_title = g_strdup_printf("Edit: %s", remote_base);
   g_free(remote_base);
   rr_floating_panel_set_title(ctx->panel, remote_title);
   g_free(remote_title);

   return true;
}
