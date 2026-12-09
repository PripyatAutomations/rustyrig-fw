#include <rrclient/gtk.status-log.h>
// GTK main window construction, layout, fullscreen and confirmation dialogs.
// Part of rustyrig-fw.
// SPDX-License-Identifier: GPL-2.0-only
#include "gtk.toolbar-icons.h"
#include "gtk.note.h"
#include "gtk.window.h"
#include "gtk.profile.h"
#include "gtk.core.h"
#include "gtk.screensaver.h"
#include "gtk.freqentry.h"
#include "gtk.floating-panel.h"
#include "gtk.map.h"
#include "gtk.scripts.h"
#include "gtk.help.h"
#include "gtk.fm-mode.h"
#include "gtk.channel-presets.h"
#include "gtk.serverpick.h"
#include "gtk.chat.h"
#include "gtk.tabs.h"
#include "gtk.winmgr.h"
#include "gtk.hotkey.h"
#include <rrclient/gtk/gtk.file-editor.h>
#include <rrclient/gtk/gtk.resources.h>
#include <rrclient/gtk/gtk.audio-routing.h>
#include <rrclient/gtk/gtk.serial.h>
#include <rrclient/database.h>
#include <rrclient/connman.h>
#include <librustyaxe/event-bus.h>
#include <rrclient/gtk/gtk.receiver-directory.h>
#include <rrclient/ui.h>
#include <rrclient/gtk/gtk.connect-button.h>
#include <rrclient/sdr.local.h>
#include <rrclient/audio.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <gtk/gtk.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern GtkWidget *main_window, *main_notebook, *rr_main_toolbar, *status_tab, *log_tab, *host_log_tab;
extern time_t now;
extern GtkWidget *admin_tab, *config_tab, *chat_entry;
extern GtkWidget *init_admin_tab(void);
extern GtkWidget *init_log_tab(void);
extern bool chat_init(void);
extern bool cfg_fullscreen;

/* Labels are separate widgets so the icon and hit target remain intact when the toolbar is compacted. The scroll viewport provides the usable width. */
#define RR_TOOLBAR_ACTIONS 12
static GtkWidget *toolbar_action_labels[RR_TOOLBAR_ACTIONS];
static unsigned toolbar_action_count;
static bool toolbar_titles_visible;
static GtkWidget *toolbar_action_viewport;
static GtkWidget *panels_button;
extern void gtk_webcam_show(bool show);

static void toolbar_titles_update(int available) {
   if (!GTK_IS_WIDGET(rr_main_toolbar) || available <= 0) {
      return;
   }
   bool show = !cfg_get_bool("ui.status.collapse-buttons", true);

   if (show) {
      int minimum = 0, natural = 0;
      gtk_widget_get_preferred_width(rr_main_toolbar, &minimum, &natural);

      /* In compact mode, calculate the extra width of all labels; while expanded, the preferred width already includes them. */
      if (!toolbar_titles_visible) {
         for (unsigned i = 0; i < toolbar_action_count; ++i) {
            GtkWidget *label = toolbar_action_labels[i];

            if (!label) {
               continue;
            }
            PangoLayout *layout = gtk_widget_create_pango_layout(label, gtk_label_get_text(GTK_LABEL(label)));
            int width = 0;
            pango_layout_get_pixel_size(layout, &width, NULL);
            g_object_unref(layout);
            natural += width + 6;
         }
      }
      show = available >= natural + 8;
   }

   if (show == toolbar_titles_visible) {
      return;
   }
   toolbar_titles_visible = show;

   for (unsigned i = 0; i < toolbar_action_count; ++i) {
      GtkWidget *label = toolbar_action_labels[i];

      if (label) {
         if (show) {
            gtk_widget_show(label);
         } else {
            gtk_widget_hide(label);
         }
      }
   }
}

static void toolbar_viewport_size_allocate(GtkWidget *widget, GtkAllocation *allocation, gpointer unused) {
   (void)widget;
   (void)unused;
   toolbar_titles_update(allocation->width);
}

static int cfg_ui_gtk_main_tabstrip = GTK_POS_BOTTOM; // module-local
/* Ignore transient WM state notifications while the initial fullscreen
 * request and window placement are being negotiated. */
static gboolean fullscreen_startup_settled;
static gboolean fullscreen_request_pending;
static gboolean fullscreen_window_state(GtkWidget *widget, GdkEventWindowState *event, gpointer unused);
extern bool cfg_ui_gtk_vfo_on_top; // Defined by the rrclient host.
extern bool cfg_fullscreen;

void frontend_gtk_config_refresh(const char *key) {
   (void)key;
   cfg_fullscreen = cfg_get_bool("ui.full-screen", false);

   if (toolbar_action_viewport) {
      toolbar_titles_update(gtk_widget_get_allocated_width(toolbar_action_viewport));
   }
   g_log("RustyRig-GTK", G_LOG_LEVEL_MESSAGE, "Effective startup setting ui.full-screen=%s (raw=%s)", cfg_fullscreen ? "true" : "false",
         cfg_get("ui.full-screen") ? cfg_get("ui.full-screen") : "(absent)");
   cfg_ui_gtk_vfo_on_top = cfg_get_bool("ui.gtk.vfo-on-top", true);
   const char *tabstrip = cfg_get("ui.gtk.main-tabstrip");

   if (tabstrip && strcasecmp(tabstrip, "left") == 0) {
      cfg_ui_gtk_main_tabstrip = GTK_POS_LEFT;
   } else if (tabstrip && strcasecmp(tabstrip, "right") == 0) {
      cfg_ui_gtk_main_tabstrip = GTK_POS_RIGHT;
   } else if (tabstrip && strcasecmp(tabstrip, "top") == 0) {
      cfg_ui_gtk_main_tabstrip = GTK_POS_TOP;
   } else {
      cfg_ui_gtk_main_tabstrip = GTK_POS_BOTTOM;
   }
}

bool frontend_gtk_config_refresh_cb(const char *key) {
   gboolean previous = cfg_fullscreen;
   frontend_gtk_config_refresh(key);

   if (GTK_IS_WINDOW(main_window)) {
      if (previous != cfg_fullscreen) {
         /* Don't let a late WM event overwrite this newly requested value. */
         fullscreen_request_pending = TRUE;
         if (cfg_fullscreen) {
            gtk_window_fullscreen(GTK_WINDOW(main_window));
         } else {
            gtk_window_unfullscreen(GTK_WINDOW(main_window));
         }
      }
      gtk_css_apply_cfg();
      gtk_ui_zoom_recheck();
   }

   return true;
}

void set_combo_box_text_active_by_string(GtkComboBoxText *combo, const char *text) {
   if (!combo || !text) {
      return;
   }
   GtkTreeModel *model = gtk_combo_box_get_model(GTK_COMBO_BOX(combo));
   GtkTreeIter iter;
   int index = 0;

   if (gtk_tree_model_get_iter_first(model, &iter)) {
      do {
         gchar *str = NULL;
         gtk_tree_model_get(model, &iter, 0, &str, -1);

         if (str && strcasecmp(str, text) == 0) {
            gtk_combo_box_set_active(GTK_COMBO_BOX(combo), index);
            g_free(str);

            return;
         }
         g_free(str);
         index++;
      } while (gtk_tree_model_iter_next(model, &iter));
   }
}

void update_connection_button(int connected, GtkWidget *btn) {
   if (!btn) {
      return;
   }
   GtkStyleContext *ctx = gtk_widget_get_style_context(btn);

   if (!ctx) {
      return;
   }

   if (connected == 1) {
      gtk_button_set_label(GTK_BUTTON(btn), "Online");
      gtk_style_context_remove_class(ctx, "conn-idle");
      gtk_style_context_remove_class(ctx, "conn-pending");
      gtk_style_context_add_class(ctx, "conn-active");
   } else if (connected == 0) {
      gtk_button_set_label(GTK_BUTTON(btn), "Offline");
      gtk_style_context_add_class(ctx, "conn-idle");
      gtk_style_context_remove_class(ctx, "conn-active");
      gtk_style_context_remove_class(ctx, "conn-pending");
   } else if (connected == -1) {
      gtk_button_set_label(GTK_BUTTON(btn), "WAIT");
      gtk_style_context_add_class(ctx, "conn-pending");
      gtk_style_context_remove_class(ctx, "conn-active");
      gtk_style_context_remove_class(ctx, "conn-idle");
   }
}

static gboolean fullscreen_later(gpointer data) {
   (void)data;

   /* cfg_fullscreen is already the requested initial state; toggling here used to unfullscreen the window and flip the setting to false. */
   if (main_window && cfg_fullscreen) {
      gtk_window_fullscreen(GTK_WINDOW(main_window));
      gtk_ui_zoom_recheck();
   }

   return G_SOURCE_REMOVE;
}

/* Report the state the window manager actually applied, not just our fullscreen request. Run once after startup for release diagnostics. */
static gboolean fullscreen_startup_check(gpointer unused) {
   (void)unused;

   if (!main_window || !gtk_widget_get_window(main_window)) {
      return G_SOURCE_REMOVE;
   }
   GdkWindowState state = gdk_window_get_state(gtk_widget_get_window(main_window));
   bool actual = (state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
   g_log("RustyRig-GTK", cfg_fullscreen && !actual ? G_LOG_LEVEL_WARNING : G_LOG_LEVEL_MESSAGE,
         "Startup window state: requested_fullscreen=%s actual_fullscreen=%s maximized=%s", cfg_fullscreen ? "yes" : "no", actual ? "yes" : "no",
         (state & GDK_WINDOW_STATE_MAXIMIZED) ? "yes" : "no");
   fullscreen_startup_settled = TRUE;
   return G_SOURCE_REMOVE;
}

static gboolean on_focus_in(GtkWidget *widget, GdkEventFocus *event, gpointer user_data) {
   if (!widget) {
      return FALSE;
   }
   gtk_window_set_urgency_hint(GTK_WINDOW(widget), FALSE);
   /* A lightweight marker lets user-submitted profiling logs correlate
    * compositor focus changes with audio underruns and W/F reconnects. */
   Log(LOG_DEBUG, "profiling.gtk", "window-focus in");
   if (cfg_get_bool("profiling.gtk.window-focus", false)) {
      rr_gtk_profile_metric("window-focus", "in");
   }

   return FALSE;
}

static gboolean on_focus_out(GtkWidget *widget, GdkEventFocus *event, gpointer unused) {
   (void)widget;
   (void)event;
   (void)unused;
   Log(LOG_DEBUG, "profiling.gtk", "window-focus out");
   if (cfg_get_bool("profiling.gtk.window-focus", false)) {
      rr_gtk_profile_metric("window-focus", "out");
   }
   return FALSE;
}

// Map plain Y/N (and y/n) keys to the dialog's Yes/No responses
static gboolean on_confirm_dialog_key(GtkWidget *widget, GdkEventKey *ev, gpointer data) {
   if (!widget || !ev) {
      return FALSE;
   }

   switch (ev->keyval) {
      case 'y':
      case 'Y': {
         gtk_dialog_response(GTK_DIALOG(widget), GTK_RESPONSE_YES);

         return TRUE;
      }

      case 'n':
      case 'N': {
         gtk_dialog_response(GTK_DIALOG(widget), GTK_RESPONSE_NO);

         return TRUE;
      }
   }

   return FALSE;
}

bool ui_confirm_dialog(GtkWindow *parent, const char *message) {
   if (!message) {
      return false;
   }

   GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO, "%s", message);
   /* Keep confirmation prompts in the middle of the display even when the parent is a tab or a partially off-screen window. */
   gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER);
   /* Quit confirmation must remain accessible even if another utility dialog has an always-on-top hint. Transient/modal alone cannot guarantee that. */
   gtk_window_set_keep_above(GTK_WINDOW(dialog), TRUE);
   gtk_window_set_type_hint(GTK_WINDOW(dialog), GDK_WINDOW_TYPE_HINT_DIALOG);
   /* Keep the confirmation above independent always-on-top floating windows. Some WMs do not rank two keep-above windows according to transient order.
    * Temporarily suspend those hints for the lifetime of the modal prompt. */
   GList *top_windows = gtk_window_list_toplevels();
   GList *demoted = NULL;

   for (GList *it = top_windows; it; it = it->next) {
      GtkWidget *window = it->data;
      GdkWindow *gdk_window = GTK_IS_WINDOW(window) ? gtk_widget_get_window(window) : NULL;

      if (window != dialog && gdk_window && gtk_widget_get_visible(window) && (gdk_window_get_state(gdk_window) & GDK_WINDOW_STATE_ABOVE)) {
         gtk_window_set_keep_above(GTK_WINDOW(window), FALSE);
         demoted = g_list_prepend(demoted, g_object_ref(window));
      }
   }

   g_list_free(top_windows);
   g_signal_connect(dialog, "key-press-event", G_CALLBACK(on_confirm_dialog_key), NULL);
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_YES);
   gtk_widget_show(dialog);
   gtk_window_present(GTK_WINDOW(dialog));
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_YES;
   gtk_widget_destroy(dialog);

   for (GList *it = demoted; it; it = it->next) {
      GtkWidget *window = it->data;

      if (GTK_IS_WINDOW(window)) {
         gtk_window_set_keep_above(GTK_WINDOW(window), TRUE);
      }
      g_object_unref(window);
   }

   g_list_free(demoted);

   return confirmed;
}

static gboolean on_window_delete(GtkWidget *widget, GdkEvent *event, gpointer data) {
   (void)widget;
   (void)event;
   (void)data;
   event_emit("client.quit.request", NULL, NULL);

   return TRUE; // core handles shutdown after GTK confirmation
}

static GtkWidget *rr_client_overlay;
/* Keep this independent of panel close/minimize state: manual hiding survives leaving Status/Log until the operator toggles it back. */
/* The right-hand Panels button is a live registry, not a global hide
 * switch. Build it on each opening so script-created and closed panels
 * are represented without stale GtkWidget pointers. */
typedef struct {
   char *id, *title, *location;
   gboolean visible;
} MainPanelEntry;
static void main_panel_entry_free(gpointer value) {
   MainPanelEntry *entry = value;
   g_free(entry->id);
   g_free(entry->title);
   g_free(entry->location);
   g_free(entry);
}
static void main_panel_collect(const char *id, const char *title, gboolean visible, const char *location, gpointer user) {
   GPtrArray *panels = user;
   MainPanelEntry *entry = g_new0(MainPanelEntry, 1);
   entry->id = g_strdup(id);
   entry->title = g_strdup(title && *title ? title : id);
   entry->location = g_strdup(location);
   entry->visible = visible;
   g_ptr_array_add(panels, entry);
}
static gint main_panel_compare(gconstpointer a, gconstpointer b) {
   const MainPanelEntry *left = *(MainPanelEntry *const *)a;
   const MainPanelEntry *right = *(MainPanelEntry *const *)b;
   return g_utf8_collate(left->title, right->title);
}
static unsigned main_panel_category(const char *id) {
   if (g_str_has_prefix(id, "soundboard") || g_str_has_prefix(id, "audio") || !g_strcmp0(id, "volume") || g_str_has_prefix(id, "volume-") ||
       g_str_has_prefix(id, "af-") || g_str_has_prefix(id, "rf-") || g_str_has_prefix(id, "rig-") || g_str_has_prefix(id, "fm-") ||
       g_str_has_prefix(id, "kiwi") || !strcmp(id, "channel-memories")) {
      return 0;
   }
   if (g_str_has_prefix(id, "script")) {
      return 1;
   }
   if (g_str_has_prefix(id, "server") || g_str_has_prefix(id, "tls-") || g_str_has_prefix(id, "connecting") || g_str_has_prefix(id, "supervision")) {
      return 2;
   }
   if (g_str_has_prefix(id, "client-") || g_str_has_prefix(id, "remote-") || g_str_has_prefix(id, "file-")) {
      return 3;
   }
   return 5; /* Other Panels; index 4 is reserved for Window Tools. */
}
static GtkWidget *main_panel_action(GtkWidget *menu, const char *label, GCallback callback, const char *id, const char *location) {
   GtkWidget *item = gtk_menu_item_new_with_label(label);
   if (id) {
      g_object_set_data_full(G_OBJECT(item), "rr-panel-id", g_strdup(id), g_free);
   }
   if (location) {
      g_object_set_data(G_OBJECT(item), "rr-panel-location", (gpointer)location);
   }
   g_signal_connect(item, "activate", callback, NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   return item;
}
static void main_panel_visibility(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rr-panel-id");
   if (id) {
      rr_floating_panel_set_visible_named(id, !rr_floating_panel_visible_named(id));
   }
}
static void main_panel_view_visibility(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rr-panel-id");
   if (id) {
      rr_floating_panel_set_visible_in_view(id, gtk_check_menu_item_get_active(item));
   }
}
static void main_panel_move(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rr-panel-id");
   const char *where = g_object_get_data(G_OBJECT(item), "rr-panel-location");
   if (id && where) {
      rr_floating_panel_set_visible_named(id, TRUE);
      rr_floating_panel_move_named(id, where, -1, -1);
   }
}
static void main_panel_open_tool(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *action = g_object_get_data(G_OBJECT(item), "rr-panel-id");
   if (!action) {
      return;
   }
   if (!strcmp(action, "new-vfo")) {
      gtk_vfo_instance_add();
   } else if (!strcmp(action, "new-rf")) {
      gtk_rf_instance_add();
   } else if (!strcmp(action, "new-af")) {
      gtk_af_instance_add();
   } else if (!strcmp(action, "new-sticky-note")) {
      gtk_note_new_dialog();
   } else if (!strcmp(action, "client-help")) {
      gtk_help_show();
   } else if (!strcmp(action, "window-state")) {
      gtk_config_show_window_state();
   } else if (!strcmp(action, "scripts")) {
      gtk_scripts_open();
   } else if (!strcmp(action, "scripts-debugger")) {
      gtk_scripts_debug_open();
   } else if (!strcmp(action, "server-setup") || !strcmp(action, "client-setup")) {
      dict *request = dict_new();
      if (request) {
         dict_add(request, "scope", !strcmp(action, "server-setup") ? "server" : "client");
         dict_add(request, "profile", "");
         event_emit_dict("client.setup.wizard.open", NULL, request);
         dict_free(request);
      }
   } else if (!strcmp(action, "serverpick")) {
      gtk_show_server_chooser();
   } else if (!strcmp(action, "fm-mode")) {
      fm_dialog_show();
   } else if (!strcmp(action, "channel-memories")) {
      gtk_channel_presets_show();
   } else if (!strcmp(action, "webcam")) {
      gtk_webcam_show(true);
   } else if (!strcmp(action, "explorer")) {
      event_emit("client.resources.open", NULL, NULL);
   } else if (!strcmp(action, "sdr-directory")) {
      event_emit("client.receiver-directory.show", NULL, NULL);
   } else if (!strcmp(action, "client-recordings")) {
      event_emit("client.recordings.open", NULL, NULL);
   } else if (!strcmp(action, "remote-files")) {
      event_emit("client.files.open", NULL, NULL);
   } else if (!strcmp(action, "audio")) {
      gtk_audio_graph_present();
   }
}
static void main_panels_popup(GtkButton *button, gpointer unused) {
   (void)unused;
   static const char *groups[] = {"Radio & Audio", "Scripting", "Connections", "Resources", "Window Tools", "Other Panels"};
   static const struct {
      const char *id, *label;
      unsigned group;
   } launchers[] = {{"new-vfo", "Add VFO widget", 0},
                    {"new-rf", "Add RF waterfall", 0},
                    {"new-af", "Add AF waterfall", 0},
                    {"audio", "Routing / Patchbay", 0},
                    {"fm-mode", "FM Settings", 0},
                    {"channel-memories", "Channel Memories", 0},
                    {"webcam", "Webcam", 0},
                    {"scripts", "Scripts Manager", 1},
                    {"scripts-debugger", "Script Console", 1},
                    {"serverpick", "Server Picker", 2},
                    {"server-setup", "Server Configuration Wizard", 2},
                    {"client-setup", "Client Configuration Wizard", 2},
                    {"explorer", "Explorer", 3},
                    {"sdr-directory", "Receiver Directory", 3},
                    {"client-recordings", "Recordings", 3},
                    {"remote-files", "Remote Files", 3},
                    {"window-state", "Saved Window States", 4},
                    {"client-help", "Help", 5},
                    {"new-sticky-note", "New Sticky Note", 5}};
   GPtrArray *panels = g_ptr_array_new_with_free_func(main_panel_entry_free);
   rr_floating_panel_foreach(main_panel_collect, panels);
   g_ptr_array_sort(panels, main_panel_compare);
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *sections[G_N_ELEMENTS(groups)];
   for (guint group = 0; group < G_N_ELEMENTS(groups); group++) {
      GtkWidget *item = gtk_menu_item_new_with_label(groups[group]);
      sections[group] = gtk_menu_new();
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), sections[group]);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   for (guint i = 0; i < panels->len; i++) {
      const MainPanelEntry *panel = g_ptr_array_index(panels, i);
      GtkWidget *submenu = gtk_menu_new();
      char *label = g_strdup_printf("%s  [%s]", panel->title, panel->visible ? "Shown" : "Hidden");
      GtkWidget *entry = gtk_menu_item_new_with_label(label);
      g_free(label);
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(entry), submenu);
      gtk_menu_shell_append(GTK_MENU_SHELL(sections[main_panel_category(panel->id)]), entry);
      main_panel_action(submenu, panel->visible ? "Hide" : "Show", G_CALLBACK(main_panel_visibility), panel->id, NULL);
      GtkWidget *this_view = gtk_check_menu_item_new_with_label("Visible in this view");
      g_object_set_data_full(G_OBJECT(this_view), "rr-panel-id", g_strdup(panel->id), g_free);
      gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(this_view), rr_floating_panel_visible_in_view(panel->id));
      g_signal_connect(this_view, "toggled", G_CALLBACK(main_panel_view_visibility), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(submenu), this_view);
      /* Connection progress panels are floating-only; don't advertise
       * dock moves that the panel deliberately rejects. */
      if (!g_str_has_prefix(panel->id, "connecting-")) {
         GtkWidget *move = gtk_menu_item_new_with_label("Move to");
         GtkWidget *places = gtk_menu_new();
         gtk_menu_item_set_submenu(GTK_MENU_ITEM(move), places);
         gtk_menu_shell_append(GTK_MENU_SHELL(submenu), move);
         static const char *labels[] = {"Floating", "Left dock", "Right dock", "Top dock", "Bottom dock", "Top center"};
         static const char *locations[] = {"M", "W", "E", "N", "S", "T"};
         for (guint j = 0; j < G_N_ELEMENTS(labels); j++) {
            main_panel_action(places, labels[j], G_CALLBACK(main_panel_move), panel->id, locations[j]);
         }
      }
   }
   for (guint i = 0; i < G_N_ELEMENTS(launchers); i++) {
      gboolean exists = FALSE;
      for (guint j = 0; j < panels->len; j++) {
         MainPanelEntry *p = g_ptr_array_index(panels, j);
         if (!strcmp(p->id, launchers[i].id)) {
            exists = TRUE;
            break;
         }
      }
      if (!exists) {
         char *label = (!strcmp(launchers[i].id, "window-state") || g_str_has_prefix(launchers[i].id, "new-") || g_str_has_suffix(launchers[i].id, "-setup")) ? g_strdup(launchers[i].label) : g_strdup_printf("%s  [Not opened]", launchers[i].label);
         main_panel_action(sections[launchers[i].group], label, G_CALLBACK(main_panel_open_tool), launchers[i].id, NULL);
         g_free(label);
      }
   }
   gtk_widget_show_all(menu);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(button), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, NULL);
   g_ptr_array_unref(panels);
}

static void main_panels_page_switched(GtkNotebook *book, GtkWidget *page, guint number, gpointer unused) {
   (void)book;
   (void)number;
   (void)unused;
   /* Only explicitly designated utility pages maximize the main region.
    * All other pages keep the shared auxiliary workspace. */
   gboolean zoom = page && (page == status_tab || page == log_tab || g_object_get_data(G_OBJECT(page), "rr-main-zoom"));
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, zoom);
   rr_floating_panel_chat_activate(page);
   rr_floating_panels_view_changed(page);
}

/* Standalone client USB SDRs use rrsdr directly, not rrbridge or a server.
 * Keep this entry point next to the remote SDR directory in the main toolbar. */
static void local_sdr_gain_changed(GtkRange *range, gpointer unused) {
   (void)unused;
   /* Identical trim on each output leg of the mono SDR source. */
   double db = gtk_range_get_value(range);
   audio_request_rx_input_gain("local.sdr.0", 0, db);
   audio_request_rx_input_gain("local.sdr.0", 1, db);
}
static void local_sdr_dialog(void) {
   const char *server = rrclient_sdr_local_server_profile();
   if (rrclient_sdr_local_server_running()) {
      /* Server process ownership is independent of rrclient connection. */
      GtkWidget *notice = gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "RTL-SDRs on this computer are managed by the local rrserver.");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(notice), server ? "Open Remote SDRs → Cluster SDRs and Request Slice. "
                                                                                    "The local server supplies the RX stream."
                                                                                  : "Connect to the local rrserver and use Remote SDRs → "
                                                                                    "Cluster SDRs → Request Slice. Direct USB access is disabled.");
      gtk_dialog_run(GTK_DIALOG(notice));
      gtk_widget_destroy(notice);
      event_emit("client.receiver-directory.show", NULL, NULL);
      return;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Local RTL-SDR", GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CANCEL, "_Disconnect",
                                                   GTK_RESPONSE_REJECT, "_Connect", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 480, -1);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_box_pack_start(GTK_BOX(area), grid, TRUE, TRUE, 0);
   GtkWidget *devices = gtk_combo_box_text_new();
   const char *binary = g_file_test("bin/rrsdr", G_FILE_TEST_IS_EXECUTABLE) ? "bin/rrsdr" : "/usr/libexec/rustyrig/rrsdr";
   gchar *stdout_text = NULL, *stderr_text = NULL;
   gint exit_status = 0;
   GError *error = NULL;
   gboolean available = g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE);
   if (available) {
      gchar *argv[] = {(gchar *)binary, (gchar *)"--list", NULL};
      gboolean spawned = g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &stdout_text, &stderr_text, &exit_status, &error);
      available = spawned && g_spawn_check_wait_status(exit_status, NULL);
   }
   guint count = 0;
   if (stdout_text) {
      gchar **lines = g_strsplit(stdout_text, "\n", -1);
      for (guint i = 0; lines[i]; i++) {
         gchar **fields = g_strsplit(lines[i], "\t", 4);
         if (fields[0] && fields[1] && fields[2] && fields[3] && *fields[1] &&
             strspn(fields[1], "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == strlen(fields[1]) && strlen(fields[1]) < 128) {
            char *label = g_strdup_printf("%s — %s %s", fields[1], fields[2], fields[3]);
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(devices), fields[1], label);
            g_free(label);
            count++;
         }
         g_strfreev(fields);
      }
      g_strfreev(lines);
   }
   if (count) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(devices), 0);
   }
   GtkWidget *center = gtk_spin_button_new_with_range(24., 1700., 0.1);
   GtkWidget *frequency = gtk_spin_button_new_with_range(24., 1700., 0.1);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(center), 3);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(frequency), 3);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(center), 100.);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(frequency), 100.);
   GtkWidget *mode = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "NFM", "NFM");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "AM", "AM");
   gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
   GtkWidget *gain = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, -60., 12., 1.);
   gtk_scale_set_digits(GTK_SCALE(gain), 0);
   gtk_range_set_value(GTK_RANGE(gain), 0.);
   gtk_widget_set_tooltip_text(gain, "Per-slice RX input gain in dB; also adjustable on the Routing block");
   g_signal_connect(gain, "value-changed", G_CALLBACK(local_sdr_gain_changed), NULL);
   gtk_widget_set_sensitive(gain, rrclient_sdr_local_running());
   const char *labels[] = {"USB receiver", "Hardware center (MHz)", "Slice frequency (MHz)", "Demodulation", "RX gain (dB)"};
   GtkWidget *fields[] = {devices, center, frequency, mode, gain};
   for (int i = 0; i < 5; i++) {
      GtkWidget *label = gtk_label_new(labels[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_START);
      gtk_widget_set_hexpand(fields[i], TRUE);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }
   char *status_text = NULL;
   if (rrclient_sdr_local_running()) {
      status_text = g_strdup_printf("Connected: %s", rrclient_sdr_local_serial());
   } else if (!g_file_test(binary, G_FILE_TEST_IS_EXECUTABLE)) {
      status_text = g_strdup("rrsdr is not installed. Build with USE_RTLSDR=true.");
   } else if (!count) {
      status_text = g_strdup_printf("No usable RTL-SDR receivers. %s", error                         ? error->message
                                                                       : stderr_text && *stderr_text ? stderr_text
                                                                                                     : "Check USB permissions or rtl_test -t.");
   } else {
      status_text = g_strdup("Ready. RX audio source: local.sdr.0");
   }
   GtkWidget *status = gtk_label_new(status_text);
   rr_gtk_status_watch(status,"gtk.local-sdr",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(status), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(status), TRUE);
   gtk_grid_attach(GTK_GRID(grid), status, 0, 5, 2, 1);
   g_free(status_text);
   GtkWidget *hint = gtk_label_new("Connect creates local.sdr.0 in the client Routing graph. "
                                   "It is a full RX source block with independent volume gain in Routing. "
                                   "For SDRs owned by another RustyRig server, use Remote SDRs → Cluster SDRs.");
   gtk_label_set_xalign(GTK_LABEL(hint), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_grid_attach(GTK_GRID(grid), hint, 0, 6, 2, 1);
   gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, count > 0);
   gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT, rrclient_sdr_local_running());
   gtk_widget_show_all(dialog);
   gint response;
   while ((response = gtk_dialog_run(GTK_DIALOG(dialog))) != GTK_RESPONSE_CANCEL && response != GTK_RESPONSE_DELETE_EVENT) {
      if (response == GTK_RESPONSE_REJECT) {
         rrclient_sdr_local_stop();
         gtk_widget_set_sensitive(gain, FALSE);
         gtk_label_set_text(GTK_LABEL(status), "Disconnected local RTL-SDR.");
         gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT, FALSE);
      } else if (response == GTK_RESPONSE_ACCEPT) {
         const char *serial = gtk_combo_box_get_active_id(GTK_COMBO_BOX(devices));
         guint64 chz = (guint64)(gtk_spin_button_get_value(GTK_SPIN_BUTTON(center)) * 1000000. + .5);
         guint64 hz = (guint64)(gtk_spin_button_get_value(GTK_SPIN_BUTTON(frequency)) * 1000000. + .5);
         const char *selected_mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode));
         if (chz >= 1000000 && chz <= UINT32_MAX && hz >= 1000000 && hz <= UINT32_MAX && llabs((long long)hz - (long long)chz) <= 1000000 && serial &&
             selected_mode && rrclient_sdr_local_open(serial, (uint32_t)chz, (uint32_t)hz, selected_mode)) {
            gtk_label_set_text(GTK_LABEL(status), "Connected. Local RX: local.sdr.0 (gain and output route in Routing).");
            gtk_widget_set_sensitive(gain, TRUE);
            local_sdr_gain_changed(GTK_RANGE(gain), NULL);
            gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT, TRUE);
         } else {
            gtk_label_set_text(GTK_LABEL(status), "Unable to connect: check USB access, center ±1 MHz tuning range, "
                                                  "and whether another process owns the receiver.");
         }
      }
   }
   gtk_widget_destroy(dialog);
   /* The SDR Directory is a projection of current local state. Refresh it
    * after an explicitly requested connect/disconnect, never by scanning
    * USB periodically or on normal Directory startup. */
   event_emit("client.resources.inventory-updated", NULL, NULL);
   g_free(stdout_text);
   g_free(stderr_text);
   g_clear_error(&error);
}

/* Reuse the same USB-owner-aware dialog from the SDR Directory. */
void gtk_local_sdr_dialog_show(void) {
   local_sdr_dialog();
}

static void main_toolbar_tool_clicked(GtkButton *button, gpointer data) {
   (void)button;
   const char *tool = data;

   if (!strcmp(tool, "explorer")) {
      event_emit("client.resources.open", NULL, NULL);
   } else if (!strcmp(tool, "channel-memories")) {
      gtk_channel_presets_show();
   } else if (!strcmp(tool, "sdr-directory")) {
      /* Same GTK event-domain action as Alt-Z. */
      event_emit("client.receiver-directory.show", NULL, NULL);
   } else if (!strcmp(tool, "map")) {
      rr_gtk_map_show();
   } else if (!strcmp(tool, "recordings")) {
      event_emit("client.recordings.open", NULL, NULL);
   } else if (!strcmp(tool, "scripts")) {
      gtk_scripts_open();
   } else if (!strcmp(tool, "macro-recorder")) {
      gtk_scripts_macro_open();
   } else if (!strcmp(tool, "audio")) {
      gtk_audio_graph_toggle();
   } else {
      GtkWidget *page = !strcmp(tool, "admin") ? admin_tab : config_tab;

      if (page && GTK_IS_NOTEBOOK(main_notebook)) {
         int index = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), page);

         if (index >= 0) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), index);
         }

         if (!strcmp(tool, "admin")) {
            extern void gtk_admin_refresh(void);
            gtk_admin_refresh();
         }
      }
   }
}

static void main_toolbar_tool(GtkWidget *toolbar, const char *text, const char *icon, const char *tool, const char *tooltip) {
   GtkWidget *button = gtk_button_new();
   GtkWidget *contents = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
   GtkWidget *image = rr_icon_new(icon);
   GtkWidget *label = gtk_label_new(text);
   gtk_box_pack_start(GTK_BOX(contents), image, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(contents), label, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(button), contents);
   /* no-show-all preserves compact layout during the initial show_all(). */
   gtk_widget_set_no_show_all(label, TRUE);
   gtk_widget_hide(label);

   if (toolbar_action_count < RR_TOOLBAR_ACTIONS) {
      toolbar_action_labels[toolbar_action_count++] = label;
   }
   /* The toolbar sits inside a clipped viewport. GTK's tooltip hit testing can resolve the innermost image/label instead of the enclosing button. Give every
    * visible hover target the same tooltip. */
   gtk_widget_set_tooltip_text(button, tooltip);
   gtk_widget_set_tooltip_text(contents, tooltip);
   gtk_widget_set_tooltip_text(image, tooltip);
   gtk_widget_set_tooltip_text(label, tooltip);
   gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
   /* GTK themes may render a 16px icon, but keep an easy finger target. */
   gtk_widget_set_size_request(button, 30, 28);
   g_signal_connect(button, "clicked", G_CALLBACK(main_toolbar_tool_clicked), (gpointer)tool);
   gtk_box_pack_start(GTK_BOX(toolbar), button, FALSE, FALSE, 0);
}

/* The main window uses its own small chrome. Delegate drags to the WM so xfwm4 edge tiling and keyboard window operations keep working. */
static gboolean main_toolbar_drag_press(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)widget;
   (void)unused;

   if (!GTK_IS_WINDOW(main_window) || event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }

   if (event->type == GDK_2BUTTON_PRESS) {
      GdkWindow *gdk = gtk_widget_get_window(main_window);

      if (gdk && (gdk_window_get_state(gdk) & GDK_WINDOW_STATE_MAXIMIZED)) {
         gtk_window_unmaximize(GTK_WINDOW(main_window));
      } else {
         gtk_window_maximize(GTK_WINDOW(main_window));
      }

      return TRUE;
   }

   if (event->type == GDK_BUTTON_PRESS) {
      gtk_window_begin_move_drag(GTK_WINDOW(main_window), event->button, (gint)event->x_root, (gint)event->y_root, event->time);

      return TRUE;
   }

   return FALSE;
}

/* Client-side resize edges for the undecorated main window. All dragging is handed to the WM (xfwm4), so tiling, limits and screen-edge behavior stay native.
 * Each edge has its own small input-only-looking GtkEventBox. */
static GtkWidget *main_resize_handles[8];
static const GdkWindowEdge main_resize_edges[8] = {GDK_WINDOW_EDGE_NORTH,      GDK_WINDOW_EDGE_SOUTH,      GDK_WINDOW_EDGE_WEST,
                                                   GDK_WINDOW_EDGE_EAST,       GDK_WINDOW_EDGE_NORTH_WEST, GDK_WINDOW_EDGE_NORTH_EAST,
                                                   GDK_WINDOW_EDGE_SOUTH_WEST, GDK_WINDOW_EDGE_SOUTH_EAST};

static const char *main_resize_cursors[8] = {"n-resize", "s-resize", "w-resize", "e-resize", "nw-resize", "ne-resize", "sw-resize", "se-resize"};
static gboolean main_window_resize_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   (void)widget;
   guint index = GPOINTER_TO_UINT(data) - 1;

   if (index >= G_N_ELEMENTS(main_resize_edges) || !GTK_IS_WINDOW(main_window) || event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_PRIMARY ||
       !gtk_window_get_resizable(GTK_WINDOW(main_window))) {
      return FALSE;
   }
   GdkWindow *gdk = gtk_widget_get_window(main_window);

   if (!gdk || (gdk_window_get_state(gdk) & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN))) {
      return FALSE;
   }
   gtk_window_begin_resize_drag(GTK_WINDOW(main_window), main_resize_edges[index], event->button, (gint)event->x_root, (gint)event->y_root, event->time);

   return TRUE;
}

static gboolean main_window_resize_hover(GtkWidget *widget, GdkEventCrossing *event, gpointer data) {
   guint index = GPOINTER_TO_UINT(data) - 1;

   if (index >= G_N_ELEMENTS(main_resize_edges)) {
      return FALSE;
   }
   gboolean enter = event->type == GDK_ENTER_NOTIFY;
   gtk_widget_set_opacity(widget, enter ? .75 : .18);
   GdkWindow *window = gtk_widget_get_window(widget);

   if (window) {
      GdkDisplay *display = gdk_window_get_display(window);
      GdkCursor *cursor = enter ? gdk_cursor_new_from_name(display, main_resize_cursors[index]) : NULL;
      gdk_window_set_cursor(window, cursor);

      if (cursor) {
         g_object_unref(cursor);
      }
   }

   return FALSE;
}

static gboolean main_window_resize_state(GtkWidget *widget, GdkEventWindowState *event, gpointer unused) {
   (void)widget;
   (void)unused;
   gboolean shown = !(event->new_window_state & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN));

   for (guint i = 0; i < G_N_ELEMENTS(main_resize_handles); i++) {
      if (main_resize_handles[i]) {
         gtk_widget_set_visible(main_resize_handles[i], shown);
      }
   }

   return FALSE;
}

static void main_window_resize_handles_add(GtkOverlay *overlay) {
   static const GtkAlign horizontal[8] = {GTK_ALIGN_FILL,  GTK_ALIGN_FILL, GTK_ALIGN_START, GTK_ALIGN_END,
                                          GTK_ALIGN_START, GTK_ALIGN_END,  GTK_ALIGN_START, GTK_ALIGN_END};
   static const GtkAlign vertical[8] = {GTK_ALIGN_START, GTK_ALIGN_END,   GTK_ALIGN_FILL, GTK_ALIGN_FILL,
                                        GTK_ALIGN_START, GTK_ALIGN_START, GTK_ALIGN_END,  GTK_ALIGN_END};
   GtkCssProvider *css = gtk_css_provider_new();
   gtk_css_provider_load_from_data(css,
                                   ".rr-main-resize-edge { background-color: rgba(35,195,230,.12); }"
                                   ".rr-main-resize-edge:hover { background-color: rgba(35,195,230,.45); }",
                                   -1, NULL);
   GdkScreen *screen = gtk_widget_get_screen(GTK_WIDGET(overlay));

   if (screen) {
      gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   }
   g_object_unref(css);

   for (guint i = 0; i < G_N_ELEMENTS(main_resize_handles); i++) {
      GtkWidget *handle = gtk_event_box_new();
      gtk_event_box_set_visible_window(GTK_EVENT_BOX(handle), TRUE);
      gtk_widget_set_halign(handle, horizontal[i]);
      gtk_widget_set_valign(handle, vertical[i]);
      gtk_widget_set_size_request(handle, (i < 2) ? -1 : (i < 4) ? 4 : 10, (i < 2) ? 4 : (i < 4) ? -1 : 10);
      gtk_widget_set_opacity(handle, .18);
      gtk_style_context_add_class(gtk_widget_get_style_context(handle), "rr-main-resize-edge");
      gtk_widget_add_events(handle, GDK_BUTTON_PRESS_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
      g_signal_connect(handle, "button-press-event", G_CALLBACK(main_window_resize_press), GUINT_TO_POINTER(i + 1));
      g_signal_connect(handle, "enter-notify-event", G_CALLBACK(main_window_resize_hover), GUINT_TO_POINTER(i + 1));
      g_signal_connect(handle, "leave-notify-event", G_CALLBACK(main_window_resize_hover), GUINT_TO_POINTER(i + 1));
      gtk_widget_set_tooltip_text(handle, "Drag to resize window");
      gtk_overlay_add_overlay(overlay, handle);
      gtk_widget_show(handle);
      main_resize_handles[i] = handle;
   }

   g_signal_connect(main_window, "window-state-event", G_CALLBACK(main_window_resize_state), NULL);
}

static void main_toolbar_minimize(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;

   if (main_window) {
      gtk_window_iconify(GTK_WINDOW(main_window));
   }
}

static void main_toolbar_quit(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   event_emit("client.quit.request", NULL, NULL);
}

static void frontend_gtk_main_window_destroy(GtkWidget *widget, gpointer unused) {
   (void)unused;

   gtk_notes_stop();
   if (main_window == widget) {
      main_window = NULL;
   }

   if (gtk_main_level() > 0) {
      gtk_main_quit();
   }
}

bool gui_init(void) {
   // Apply user CSS (from [gtk-css] config section) or the default from
   // defconfig.c. See cfg.gtkcss.c, reloadable at runtime with /css-reload
   gtk_css_apply_cfg();

   /* Reinitialization must never retain label pointers from a destroyed GUI. */
   toolbar_action_count = 0;
   memset(toolbar_action_labels, 0, sizeof(toolbar_action_labels));
   toolbar_titles_visible = false;
   toolbar_action_viewport = NULL;
   panels_button = NULL;
   fullscreen_startup_settled = FALSE;
   fullscreen_request_pending = FALSE;
   /* Rebuilt UIs must not inherit a stale previous window's manual mask. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_MANUAL, FALSE);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   main_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
   gui_window_t *main_window_t = ui_new_window(main_window, "main");
#ifndef RR_CLIENT_VERSION
#define RR_CLIENT_VERSION "development"
#endif
   gtk_window_set_title(GTK_WINDOW(main_window), "RustyRig Remote Client v" RR_CLIENT_VERSION);
   /* Give xfwm4 a standard top-level, with normal borders and WM tiling. It must remain resizable even with the routing editor selected. */
   gtk_window_set_type_hint(GTK_WINDOW(main_window), GDK_WINDOW_TYPE_HINT_NORMAL);
   gtk_window_set_skip_taskbar_hint(GTK_WINDOW(main_window), FALSE);
   gtk_window_set_skip_pager_hint(GTK_WINDOW(main_window), FALSE);
   gtk_window_set_resizable(GTK_WINDOW(main_window), TRUE);
   gtk_window_set_decorated(GTK_WINDOW(main_window), FALSE);

   // Apply the default UI font to the whole window tree. Widgets which set
   // their own font (chat, frequency entry, etc) keep it; everything else
   // (labels, buttons, tabs, ...) inherits this one.
   // Attach the notebook to the main window for tabs
   main_notebook = rr_adaptive_notebook_new();
   /* The shared status/command toolbar belongs above every notebook page. */
   GtkWidget *main_content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   /* GtkScrolledWindow must never give the complete UI a horizontal minimum derived from a wide notebook page or transient toolbar text. */
   gtk_widget_set_size_request(main_content, 1, -1);
   rr_main_toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
   gtk_widget_set_hexpand(rr_main_toolbar, TRUE);
   gtk_widget_set_margin_start(rr_main_toolbar, 4);
   GtkWidget *minimize = rr_icon_button("minimize");
   gtk_button_set_relief(GTK_BUTTON(minimize), GTK_RELIEF_NONE);
   gtk_widget_set_tooltip_text(minimize, "Minimize the main window (VFO locator stays open)");
   GtkWidget *minimize_icon = gtk_button_get_image(GTK_BUTTON(minimize));

   if (minimize_icon) {
      gtk_widget_set_tooltip_text(minimize_icon, "Minimize the main window (VFO locator stays open)");
   }
   g_signal_connect(minimize, "clicked", G_CALLBACK(main_toolbar_minimize), NULL);
   /* The quit control is packed last into the fixed right-hand cluster. */
   GtkWidget *quit_button = rr_icon_button("close");
   gtk_button_set_relief(GTK_BUTTON(quit_button), GTK_RELIEF_NONE);
   gtk_widget_set_tooltip_text(quit_button, "Quit RustyRig");
   GtkWidget *quit_icon = gtk_button_get_image(GTK_BUTTON(quit_button));

   if (quit_icon) {
      gtk_widget_set_tooltip_text(quit_icon, "Quit RustyRig");
   }
   g_signal_connect(quit_button, "clicked", G_CALLBACK(main_toolbar_quit), NULL);
   /* Keep Quit outside the clipped notebook/toolbar viewport. Dynamic room content may exceed its horizontal allocation, but the close control must remain
    * anchored to the visible toplevel's right edge. */
   gtk_widget_set_valign(quit_button, GTK_ALIGN_CENTER);
   gtk_widget_set_margin_end(quit_button, 2);
   /* Fixed right status cluster never shares the oversized minimum width of the left toolbar or the notebook. Give each side its own allocation. */
   GtkWidget *toolbar_shell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   /* A compact app-owned row: icons remain usable, without 42px button minimums or theme padding doubling the available vertical space. */
   GtkCssProvider *toolbar_css = gtk_css_provider_new();
   gtk_css_provider_load_from_data(toolbar_css,
                                   ".rr-main-toolbar button { min-height: 26px; min-width: 26px;"
                                   " padding: 0 3px; margin: 0; border-width: 0; }"
                                   ".rr-main-toolbar entry { min-height: 24px; padding: 0 3px; }",
                                   -1, NULL);
   gtk_style_context_add_class(gtk_widget_get_style_context(toolbar_shell), "rr-main-toolbar");
   /* A provider on only the shell's style context does not cascade all selector rules to its descendants. Register at screen scope. */
   GdkScreen *toolbar_screen = gtk_widget_get_screen(main_window);

   if (toolbar_screen) {
      gtk_style_context_add_provider_for_screen(toolbar_screen, GTK_STYLE_PROVIDER(toolbar_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   }
   g_object_unref(toolbar_css);
   /* Small dedicated drag target: other toolbar controls remain clickable. */
   GtkWidget *move_handle = gtk_event_box_new();
   GtkWidget *move_label = gtk_label_new("⠿");
   gtk_container_add(GTK_CONTAINER(move_handle), move_label);
   gtk_widget_set_size_request(move_handle, 28, 28);
   gtk_widget_set_tooltip_text(move_handle, "Drag to move or tile with XFCE; double-click to maximize/restore");
   gtk_widget_add_events(move_handle, GDK_BUTTON_PRESS_MASK);
   g_signal_connect(move_handle, "button-press-event", G_CALLBACK(main_toolbar_drag_press), NULL);
   gtk_box_pack_start(GTK_BOX(toolbar_shell), move_handle, FALSE, FALSE, 0);
   GtkWidget *toolbar_viewport = gtk_scrolled_window_new(NULL, NULL);
   /* With NEVER, the toolbar's full child requisition can set the WM's minimum window width despite min-content-width=1. */
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(toolbar_viewport), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
   gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(toolbar_viewport), TRUE);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(toolbar_viewport), 1);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(toolbar_viewport), FALSE);
   gtk_widget_set_hexpand(toolbar_viewport, TRUE);
   gtk_container_add(GTK_CONTAINER(toolbar_viewport), rr_main_toolbar);
   toolbar_action_viewport = toolbar_viewport;
   g_signal_connect(toolbar_viewport, "size-allocate", G_CALLBACK(toolbar_viewport_size_allocate), NULL);
   gtk_box_pack_start(GTK_BOX(toolbar_shell), toolbar_viewport, TRUE, TRUE, 0);
   GtkWidget *toolbar_right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
   gtk_widget_set_valign(toolbar_right, GTK_ALIGN_CENTER);
   gtk_box_pack_end(GTK_BOX(toolbar_shell), toolbar_right, FALSE, FALSE, 0);
   g_object_set_data(G_OBJECT(main_window), "rr-main-toolbar-right", toolbar_right);
   g_object_set_data(G_OBJECT(main_window), "rr-main-quit-button", quit_button);
   /* Attach the toolbar outside the scrolling content below. */
   GtkWidget *tabs_wrapper = gtk_wrapping_tabs_new(GTK_NOTEBOOK(main_notebook), cfg_ui_gtk_main_tabstrip);
   gtk_widget_set_size_request(tabs_wrapper, 1, -1);
   GtkWidget *workspace = rr_floating_panel_main_workspace(tabs_wrapper, main_notebook);
   gtk_box_pack_start(GTK_BOX(main_content), workspace, TRUE, TRUE, 0);

   gtk_ui_zoom_attach(main_window, main_content);
   /* gtk_ui_zoom_attach installs the viewport as the window child. Reparent it into an overlay so the screensaver covers the whole content area. */
   GtkWidget *viewport = gtk_bin_get_child(GTK_BIN(main_window));
   g_object_ref(viewport);
   gtk_container_remove(GTK_CONTAINER(main_window), viewport);
   rr_client_overlay = gtk_overlay_new();
   gtk_widget_set_hexpand(rr_client_overlay, TRUE);
   gtk_widget_set_vexpand(rr_client_overlay, TRUE);
   gtk_container_add(GTK_CONTAINER(main_window), rr_client_overlay);
   /* GtkOverlay has special placement semantics when its main child is a GtkScrolledWindow: overlays are positioned relative to the scrolled contents*, not the
    * visible viewport. On connected rooms the content may be wider than the window, pushing floating panels and the clock/X offscreen. Make an ordinary box the
    * overlay's main child instead. */
   GtkWidget *viewport_host = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   gtk_widget_set_hexpand(viewport_host, TRUE);
   gtk_widget_set_vexpand(viewport_host, TRUE);
   gtk_container_add(GTK_CONTAINER(rr_client_overlay), viewport_host);
   main_window_resize_handles_add(GTK_OVERLAY(rr_client_overlay));
   /* The entire toolbar must be outside the app-wide scroll viewport. Otherwise the content can exceed the viewport and shift even the fixed right cluster off
    * screen when a rig room is opened. */
   gtk_box_pack_start(GTK_BOX(viewport_host), toolbar_shell, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(viewport_host), viewport, TRUE, TRUE, 0);
   GtkWidget *tab_strip = g_object_get_data(G_OBJECT(main_notebook), "rr-tab-strip-widget");
   GtkWidget *upper_extra = cfg_ui_gtk_main_tabstrip == GTK_POS_TOP ? tab_strip : NULL;
   GtkWidget *lower = cfg_ui_gtk_main_tabstrip == GTK_POS_BOTTOM ? tab_strip : NULL;
   rr_floating_panel_set_reserved_widgets(GTK_OVERLAY(rr_client_overlay), rr_main_toolbar, upper_extra, lower, RR_FLOATING_PANEL_SCROLLBAR_INSET);
   g_object_unref(viewport);
   g_signal_connect(main_window, "key-press-event", G_CALLBACK(gtk_screensaver_key_press), NULL);
   g_signal_connect(main_window, "event", G_CALLBACK(gtk_screensaver_activity_event), NULL);
   gtk_screensaver_activity();
   g_timeout_add_seconds(1, gtk_screensaver_idle_check, NULL);
   gtk_notebook_set_scrollable(GTK_NOTEBOOK(main_notebook), FALSE);
   gtk_notebook_set_tab_pos(GTK_NOTEBOOK(main_notebook), cfg_ui_gtk_main_tabstrip);

   /* Tool pages occupy the main notebook but never appear in the tab strip. Toolbar actions (and named focus commands) select them directly. */
   admin_tab = init_admin_tab();
   config_tab = init_config_tab();

   if (admin_tab) {
      g_object_set_data(G_OBJECT(admin_tab), "rr-tab-hidden", GINT_TO_POINTER(1));
      g_object_set_data(G_OBJECT(admin_tab), "rr-main-zoom", GINT_TO_POINTER(1));
      GtkWidget *label = gtk_label_new("Admin");
      gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), admin_tab, label);
      gtk_widget_set_no_show_all(label, TRUE);
      gtk_widget_hide(label);
   }

   if (config_tab) {
      g_object_set_data(G_OBJECT(config_tab), "rr-tab-hidden", GINT_TO_POINTER(1));
      g_object_set_data(G_OBJECT(config_tab), "rr-main-zoom", GINT_TO_POINTER(1));
      GtkWidget *label = gtk_label_new("Config");
      gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), config_tab, label);
      gtk_widget_set_no_show_all(label, TRUE);
      gtk_widget_hide(label);
   }
   // One GTK Log tab combines Client and Host streams; TUI tabs stay separate.
   log_tab = init_log_tab();
   host_log_tab = log_tab;

   //// CHAT stuff (alt-5+)...
   chat_init();

   /* Tool pages are selected from the toolbar, not the tab strip. */
   main_toolbar_tool(rr_main_toolbar, "Explorer", "explorer", "explorer", "Explorer: Explore available resources in the cluster");
   main_toolbar_tool(rr_main_toolbar, "SDR Directory", "directory", "sdr-directory",
                     "SDR Directory: Local SDRs, KiwiSDR, OpenWebRX, and Cluster RTL-SDR slices");
   main_toolbar_tool(rr_main_toolbar, "Channel Memories", "channels", "channel-memories", "Channel Memories: Browse, edit and tune saved channels");
   main_toolbar_tool(rr_main_toolbar, "Map", "globe", "map", "Open the world map, Maidenhead grids and decoded station spots");
   main_toolbar_tool(rr_main_toolbar, "Recordings", "recordings", "recordings", "Record and manage client audio recordings");
   main_toolbar_tool(rr_main_toolbar, "Scripts", "scripts", "scripts", "Manage RustyScript files, loading and editing");
   main_toolbar_tool(rr_main_toolbar, "Macro Recorder", "macro-recorder", "macro-recorder",
                     "Macro Recorder: Capture supported control graph layout actions as RustyScript");
   main_toolbar_tool(rr_main_toolbar, "Routing", "routing", "audio", "Routing: Audio, control signals, serial ports, virtual rigs and DSP pipelines");
   /* Always-visible manager for instantiated and not-yet-opened panels. */
   panels_button = gtk_button_new();
   GtkWidget *panels_icon = rr_icon_new("panels");
   gtk_container_add(GTK_CONTAINER(panels_button), panels_icon);
   gtk_button_set_relief(GTK_BUTTON(panels_button), GTK_RELIEF_NONE);
   gtk_widget_set_tooltip_text(panels_button, "Browse panels, show or hide them, and move them between docks");
   g_signal_connect(panels_button, "clicked", G_CALLBACK(main_panels_popup), NULL);
   /* Fixed window controls, from left to right: minimize the main window, browse/manage panels, and quit. Keep all three outside the
    * clipped/scrollable toolbar so the X stays reachable. */
   gtk_box_pack_start(GTK_BOX(toolbar_right), minimize, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(toolbar_right), panels_button, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(toolbar_right), quit_button, FALSE, FALSE, 0);
   main_toolbar_tool(rr_main_toolbar, "Admin", "admin", "admin", "Admin: Administer the server/cluster");
   main_toolbar_tool(rr_main_toolbar, "Config", "settings", "config", "Config: Edit client configuration");
   extern GtkWidget *gtk_debug_menu_button_new(void);
   gtk_box_pack_start(GTK_BOX(rr_main_toolbar), gtk_debug_menu_button_new(), FALSE, FALSE, 0);

   // Shared serial console page, with top-aligned endpoint subtabs.
   extern GtkWidget *init_terminal_tab(void);
   init_terminal_tab();

   /* Attach after pages exist. This also handles Status/Log tab selection via mouse, keyboard, commands and programmatic navigation. */
   g_signal_connect(main_notebook, "switch-page", G_CALLBACK(main_panels_page_switched), NULL);

   // GTK Signals
   g_signal_connect(main_window, "window-state-event", G_CALLBACK(on_window_state), NULL);
   g_signal_connect(main_window, "window-state-event", G_CALLBACK(fullscreen_window_state), NULL);
   g_signal_connect(main_window, "destroy", G_CALLBACK(frontend_gtk_main_window_destroy), NULL);
   g_signal_connect(main_window, "focus-in-event", G_CALLBACK(on_focus_in), NULL);
   g_signal_connect(main_window, "focus-out-event", G_CALLBACK(on_focus_out), NULL);
   g_signal_connect(main_window, "delete-event", G_CALLBACK(on_window_delete), NULL);

   // bind our hotkeys
   gui_hotkey_register(main_window);

   // Video (webcam) frame listener
   extern void rrclient_webcam_register(void); // gtk.webcam.c
   rrclient_webcam_register();

   /* Ask GTK for fullscreen before the window is mapped. An idle callback after show_all() can lose the race against the initial WM placement. */
   if (cfg_fullscreen) {
      g_log("RustyRig-GTK", G_LOG_LEVEL_MESSAGE, "Startup requests fullscreen (ui.full-screen=true)");
      gtk_window_fullscreen(GTK_WINDOW(main_window));
   } else {
      gtk_window_unfullscreen(GTK_WINDOW(main_window));
      g_log("RustyRig-GTK", G_LOG_LEVEL_MESSAGE, "Startup requests normal, resizable window (ui.full-screen=false)");
   }

   // Make the main window on screen
   gtk_widget_show_all(main_window);
   gtk_notes_start();
   main_panels_page_switched(GTK_NOTEBOOK(main_notebook),
                             gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook))),
                             (guint)gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook)), NULL);
   toolbar_titles_update(gtk_widget_get_allocated_width(toolbar_action_viewport));
   gtk_widget_realize(main_window);
   place_window(main_window);

   /* Never restore an oversized normal window beyond its monitor workarea. The zoom layer can then shrink the 100% layout to the available size. */
   if (!cfg_fullscreen) {
      GdkWindow *gdk_window = gtk_widget_get_window(main_window);
      GdkDisplay *display = gtk_widget_get_display(main_window);
      GdkMonitor *monitor = gdk_window ? gdk_display_get_monitor_at_window(display, gdk_window) : gdk_display_get_primary_monitor(display);

      if (monitor) {
         GdkRectangle work;
         gdk_monitor_get_workarea(monitor, &work);
         int width = 0, height = 0;
         gtk_window_get_size(GTK_WINDOW(main_window), &width, &height);

         if (width > work.width || height > work.height) {
            gtk_window_resize(GTK_WINDOW(main_window), MIN(width, work.width), MIN(height, work.height));
         }
      }
      gtk_ui_zoom_recheck();
   }
   // Fonts are handled entirely by the [gtk-css] section (see cfg.gtkcss.c)
   int index = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), status_tab);

   if (index != -1) {
      gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), index);
   }

   /* Window placement runs after mapping; reassert once after it finishes. The helper is idempotent and does not toggle the configured flag. */
   if (cfg_fullscreen) {
      g_idle_add(fullscreen_later, NULL);
   }
   g_timeout_add(1000, fullscreen_startup_check, NULL);
   gtk_widget_grab_focus(GTK_WIDGET(chat_entry));

   ui_print(NULL, "%srustyrig client started", get_chat_ts(now));

   return false;
}

gboolean is_widget_or_descendant_focused(GtkWidget *ancestor) {
   if (!ancestor) {
      return FALSE;
   }
   GtkWidget *toplevel = gtk_widget_get_toplevel(ancestor);

   if (!GTK_IS_WINDOW(toplevel)) {
      return FALSE;
   }
   GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(toplevel));

   for (GtkWidget *w = focused; w; w = gtk_widget_get_parent(w)) {
      if (w == ancestor) {
         return TRUE;
      }
   }

   return FALSE;
}

static void fullscreen_save_preference(gboolean fullscreen) {
   cfg_fullscreen = fullscreen != FALSE;
   dict_add_bool(cfg, "ui.full-screen", cfg_fullscreen);
   if (!rrclient_database_config_override_set("ui.full-screen", cfg_fullscreen ? "true" : "false")) {
      g_warning("Could not persist ui.full-screen in client.db");
   }
}

static gboolean fullscreen_window_state(GtkWidget *widget, GdkEventWindowState *event, gpointer unused) {
   (void)unused;
   if (!fullscreen_startup_settled || widget != main_window || !(event->changed_mask & GDK_WINDOW_STATE_FULLSCREEN)) {
      return FALSE;
   }
   gboolean actual = (event->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
   if (fullscreen_request_pending) {
      if (actual == cfg_fullscreen) {
         fullscreen_request_pending = FALSE;
      }
      return FALSE;
   }
   if (actual != cfg_fullscreen) {
      /* Includes WM-driven fullscreen changes outside RustyRig hotkeys. */
      fullscreen_save_preference(actual);
   }
   return FALSE;
}

bool gui_fullscreen_toggle(void) {
   if (!GTK_IS_WINDOW(main_window)) {
      return false;
   }
   GdkWindow *gdk = gtk_widget_get_window(main_window);
   gboolean actual_fullscreen = gdk && (gdk_window_get_state(gdk) & GDK_WINDOW_STATE_FULLSCREEN);

   if (actual_fullscreen || cfg_fullscreen) {
      fullscreen_request_pending = TRUE;
      gtk_window_unfullscreen(GTK_WINDOW(main_window));
      gtk_window_set_resizable(GTK_WINDOW(main_window), TRUE);
      fullscreen_save_preference(FALSE);
   } else {
      /* Fullscreen suppresses the decorations itself. Do not disable them explicitly, or they can remain missing after returning to normal. */
      fullscreen_request_pending = TRUE;
      gtk_window_fullscreen(GTK_WINDOW(main_window));
      fullscreen_save_preference(TRUE);
   }
   gtk_ui_zoom_recheck();

   return false;
}


/* Present the completed archive path only after the writer has succeeded.
 * The entry remains selectable for keyboard copy as well as the button. */
static void bug_report_copy_path(GtkButton *button, gpointer data) {
   (void)button;
   GtkEntry *entry = GTK_ENTRY(data);
   GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
   gtk_clipboard_set_text(clipboard, gtk_entry_get_text(entry), -1);
}

void gtk_bug_report_saved(const char *path) {
   if (!path || !*path) {
      return;
   }

   GtkWidget *dialog = gtk_dialog_new_with_buttons("Bug report saved",
      GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      "_Close", GTK_RESPONSE_CLOSE, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 620, -1);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(area), 16);
   gtk_box_set_spacing(GTK_BOX(area), 10);

   GtkWidget *message = gtk_label_new("Your bug report archive was saved here:");
   gtk_label_set_xalign(GTK_LABEL(message), 0.0f);
   gtk_box_pack_start(GTK_BOX(area), message, FALSE, FALSE, 0);

   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_text(GTK_ENTRY(entry), path);
   gtk_editable_set_editable(GTK_EDITABLE(entry), FALSE);
   gtk_widget_set_hexpand(entry, TRUE);
   gtk_entry_set_activates_default(GTK_ENTRY(entry), FALSE);
   gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);

   GtkWidget *copy = gtk_button_new_with_label("Copy Path");
   g_signal_connect(copy, "clicked", G_CALLBACK(bug_report_copy_path), entry);
   gtk_box_pack_start(GTK_BOX(row), copy, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(area), row, FALSE, FALSE, 0);
   gtk_widget_show_all(dialog);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}
