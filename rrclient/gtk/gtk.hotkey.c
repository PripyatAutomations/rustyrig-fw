//
// rrclient/gtk/gtk.winmgr.c: Handle hotkeys
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <librustyui/termkey.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/cmd.help.h>
#include <rrclient/hotkeys.h>
#include <rrclient/gtk/gtk.audio-routing.h>
#include <rrclient/gtk/gtk.core.h>
#include <rrclient/gtk/gtk.serverpick.h>
#include <rrclient/gtk/gtk.freqentry.h>
#include <rrclient/userlist.h>
#include <rrclient/ui.h>
#include <rrclient/connman.h>
#include <rrclient/gtk/gtk.chat.h>
#include <rrclient/gtk/gtk.tabs.h>
#include <rrclient/gtk/gtk.help.h>
#ifdef RR_HAVE_RUSTYSCRIPT
extern bool rrclient_script_hotkey(const char *sequence);
#endif

extern dict *cfg;
extern GtkComboBoxText *tx_combo;
extern GtkComboBoxText *rx_combo;
extern GtkNotebook *main_notebook;
extern GtkWidget *admin_view;
extern GtkWidget *host_log_tab;
extern GtkWidget *freq_entry;

/* GTK reports an Escape-prefix as two ordinary key events, unlike termkey, which presents ESC-number as an Alt modifier.  Keep the prefix briefly in the GTK
 * handler so Esc-1 through Esc-0 select the same tabs as Alt-1 through Alt-0. */
static gboolean gtk_escape_prefix = FALSE;

static gboolean gtk_switch_tab_digit(int digit, GtkWidget *main_win) {
   if (!main_win || digit < 0 || digit > 99) {
      return FALSE;
   }

   if (!gtk_window_is_active(GTK_WINDOW(main_win))) {
      gtk_widget_show_all(main_win);
      /* Present without reapplying saved geometry. Repositioning after the WM tiled the window undoes its placement on tab activation. */
      gtk_window_present(GTK_WINDOW(main_win));
   }
   /* Number shortcuts follow the *visible* tab strip. Tool windows do not reserve or intercept any notebook numbers. */
   int tab_number = digit == 0 ? 10 : digit;

   if (!gtk_tabs_select(GTK_NOTEBOOK(main_notebook), tab_number)) {
      return FALSE;
   }
   gtk_widget_grab_focus(GTK_WIDGET(chat_entry));

   return TRUE;
}

/* Lettered window shortcuts use physical positions on the active XKB layout. This keeps the QWERTY pattern when switching to AZERTY, etc. */
static int gtk_letter_window(const GdkEventKey *event) {
   if (!event) {
      return -1;
   }
   static const guint qwerty[] = {GDK_KEY_q, GDK_KEY_w, GDK_KEY_e, GDK_KEY_r, GDK_KEY_t, GDK_KEY_y, GDK_KEY_u, GDK_KEY_i, GDK_KEY_o,
                                  GDK_KEY_p, GDK_KEY_a, GDK_KEY_s, GDK_KEY_d, GDK_KEY_f, GDK_KEY_g, GDK_KEY_h, GDK_KEY_j, GDK_KEY_k,
                                  GDK_KEY_l, GDK_KEY_z, GDK_KEY_x, GDK_KEY_c, GDK_KEY_v, GDK_KEY_b, GDK_KEY_n, GDK_KEY_m};
   /* X11/XKB keycodes for the three alphabetic rows. GDK keycodes in Wayland's XKB backend use the same canonical evdev+8 positions. */
   static const guint hardware[] = {24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 38, 39, 40, 41, 42, 43, 44, 45, 46, 52, 53, 54, 55, 56, 57, 58};

   for (unsigned i = 0; i < G_N_ELEMENTS(hardware); ++i) {
      if (event->hardware_keycode == hardware[i]) {
         return (int)i + 11;
      }
   }

   guint key = gdk_keyval_to_lower(event->keyval);

   for (unsigned i = 0; i < G_N_ELEMENTS(qwerty); ++i) {
      if (key == qwerty[i]) {
         return (int)i + 11;
      }
   }

   return -1;
}

static int pending_tab_digit = -1;
static guint pending_tab_timer;
static GtkWidget *pending_tab_window;
static gboolean commit_pending_tab(gpointer unused) {
   (void)unused;
   pending_tab_timer = 0;

   if (pending_tab_digit >= 0) {
      int digit = pending_tab_digit;
      pending_tab_digit = -1;
      gtk_switch_tab_digit(digit, pending_tab_window);
   }

   return G_SOURCE_REMOVE;
}

static gboolean accept_tab_digit(int digit, GtkWidget *main_win) {
   if (digit < 0 || digit > 9) {
      return FALSE;
   }

   if (pending_tab_timer) {
      g_source_remove(pending_tab_timer);
      pending_tab_timer = 0;
      int first = pending_tab_digit;
      pending_tab_digit = -1;
      gtk_switch_tab_digit(first * 10 + digit, main_win);

      return TRUE;
   }
   pending_tab_digit = digit;
   pending_tab_window = main_win;
   int wait = cfg_get_int("ui.win-digit-wait", 500);

   if (wait < 0) {
      wait = 0;
   }

   if (wait > 5000) {
      wait = 5000;
   }

   if (!wait) {
      return commit_pending_tab(NULL) == G_SOURCE_REMOVE;
   }
   pending_tab_timer = g_timeout_add(wait, commit_pending_tab, NULL);

   return TRUE;
}

/* Shortcut toggles only: explicit show requests still raise existing windows. */
static bool gtk_shortcut_close_window(const char *name, GtkWidget *main_win) {
   gui_window_t *window = gui_find_window(NULL, name);

   if (!window || !window->gtk_win) {
      return false;
   }
   gtk_widget_destroy(window->gtk_win);

   if (main_win) {
      gtk_window_present(GTK_WINDOW(main_win));

      if (chat_entry) {
         gtk_widget_grab_focus(GTK_WIDGET(chat_entry));
      }
   }

   return true;
}

/* Tool pages are GtkNotebook children, not toplevel GtkWindows. Keep server selection available on shared views while retaining Ctrl+Tab for application
 * behavior instead of GTK's notebook/focus traversal. */
static gboolean gtk_server_cycle_page_active(void) {
   if (!GTK_IS_NOTEBOOK(main_notebook)) {
      return FALSE;
   }
   GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook)));

   if (!page) {
      return FALSE;
   }

   return gtk_chat_status_active() || page == admin_tab || page == config_tab || page == log_tab || page == host_log_tab ||
          g_object_get_data(G_OBJECT(page), "rr-room-tab") == NULL || g_object_get_data(G_OBJECT(page), "rr-tab-hidden") != NULL;
}

static gboolean gtk_server_cycle_hotkey(void) {
   if (!gtk_server_cycle_page_active()) {
      return FALSE;
   }
   /* Connection selection belongs to the core event domain. The selected
    * event refreshes Admin and Status after the switch completes. */
   event_emit("client.server.cycle-request", NULL, "");

   /* Consume the key in shared views even with just one online server. */
   return TRUE;
}

/* Native actions are registered once. The key parser and window matching
 * live in the shared client registry; GTK only translates the input. */
typedef enum {
   HK_HELP, HK_GENERAL, HK_SERVER, HK_COPY, HK_PTT, HK_FULLSCREEN,
   HK_PREVIOUS, HK_NEXT, HK_PICKER, HK_RESOURCES, HK_DIRECTORY,
   HK_CHAT, HK_MODE, HK_FREQUENCY, HK_RF_GAIN, HK_COMMAND_HELP,
   HK_POWER, HK_RX_CODEC, HK_TX_CODEC, HK_USERS, HK_VOLUME, HK_WIDTH,
   HK_ZOOM_IN, HK_ZOOM_OUT, HK_WIDGET_IN, HK_WIDGET_OUT, HK_ZOOM_RESET,
   HK_ADMIN_PREV, HK_ADMIN_NEXT, HK_TAB, HK_ADMIN_TAB, HK_PREFIX
} gtk_action_t;
typedef struct {
   const char *id, *label, *keys, *windows;
   gtk_action_t action;
   int argument;
} gtk_binding_t;
typedef struct {
   GtkWidget *widget;
   GdkEventKey *event;
} gtk_input_t;
static guint ptt_held_key;
static gboolean ptt_held;
static gboolean ptt_voice_held;

static bool gtk_action(const char *id, void *input, void *data) {
   (void)id;
   const gtk_binding_t *b = data;
   gtk_input_t *in = input;
   if (!in || !in->event) return false;
   gui_window_t *wp = gui_find_window(NULL, "main");
   GtkWidget *main_win = wp ? wp->gtk_win : NULL;
   gtk_escape_prefix = FALSE;
   GtkWidget *focused = GTK_IS_WINDOW(main_win) ? gtk_window_get_focus(GTK_WINDOW(main_win)) : NULL;
   if (gtk_vfo_instance_hotkey(id, focused)) return true;
   switch (b->action) {
   case HK_HELP: gtk_help_toggle(); return true;
   case HK_GENERAL: gtk_help_show_general(); return true;
   case HK_SERVER: return gtk_server_cycle_hotkey();
   case HK_COPY: return gtk_chat_copy_selection();
   case HK_PTT:
      if (ptt_held) return true;
      if (gtk_chat_voice_ptt_available()) {
         gtk_chat_voice_ptt(true);
         ptt_voice_held = TRUE;
      } else {
         if (!ptt_button_hotkey_press()) return false;
         ptt_voice_held = FALSE;
      }
      ptt_held = TRUE;
      ptt_held_key = in->event->hardware_keycode;
      return true;
   case HK_FULLSCREEN: gui_fullscreen_toggle(); return true;
   case HK_PREVIOUS: case HK_NEXT:
      if (!main_notebook) return false;
      gtk_chat_set_navigation_only(true);
      gtk_tabs_step(GTK_NOTEBOOK(main_notebook), b->action == HK_PREVIOUS ? -1 : 1);
      gtk_chat_set_navigation_only(false);
      return true;
   case HK_PICKER:
      if (!gtk_server_picker_toggle()) show_server_chooser();
      return true;
   case HK_RESOURCES:
      if (!gtk_shortcut_close_window("resources", main_win)) event_emit("client.resources.open", NULL, NULL);
      return true;
   case HK_DIRECTORY: event_emit("client.receiver-directory.show", NULL, NULL); return true;
   case HK_CHAT: if (chat_entry) gtk_widget_grab_focus(GTK_WIDGET(chat_entry)); return true;
   case HK_MODE:
      if (mode_combo) { gtk_widget_grab_focus(GTK_WIDGET(mode_combo)); gtk_combo_box_popup(GTK_COMBO_BOX(mode_combo)); }
      return true;
   case HK_FREQUENCY:
      if (freq_entry) {
         GtkWidget *digit = gtk_freq_entry_last_touched_digit(GTK_FREQ_ENTRY(freq_entry));
         if (digit) gtk_widget_grab_focus(digit);
         else gtk_freq_entry_focus_digit(GTK_FREQ_ENTRY(freq_entry), gtk_freq_entry_num_digits(GTK_FREQ_ENTRY(freq_entry)) - 1);
      }
      return true;
   case HK_RF_GAIN: if (rx_rig_vol_slider) gtk_widget_grab_focus(GTK_WIDGET(rx_rig_vol_slider)); return true;
   case HK_COMMAND_HELP: cmd_help(0, NULL); return true;
   case HK_POWER: if (tx_power_slider) gtk_widget_grab_focus(GTK_WIDGET(tx_power_slider)); return true;
   case HK_RX_CODEC:
      if (rx_combo) { gtk_widget_grab_focus(GTK_WIDGET(rx_combo)); gtk_combo_box_popup(GTK_COMBO_BOX(rx_combo)); }
      return true;
   case HK_TX_CODEC:
      if (tx_combo) { gtk_widget_grab_focus(GTK_WIDGET(tx_combo)); gtk_combo_box_popup(GTK_COMBO_BOX(tx_combo)); }
      return true;
   case HK_USERS: on_toggle_userlist_clicked(NULL, NULL); return true;
   case HK_VOLUME: if (rx_vol_slider) gtk_widget_grab_focus(GTK_WIDGET(rx_vol_slider)); return true;
   case HK_WIDTH:
      if (width_combo) { gtk_widget_grab_focus(GTK_WIDGET(width_combo)); gtk_combo_box_popup(GTK_COMBO_BOX(width_combo)); }
      return true;
   case HK_ZOOM_IN: case HK_ZOOM_OUT: case HK_WIDGET_IN: case HK_WIDGET_OUT: case HK_ZOOM_RESET: {
      GdkEventKey e = *in->event;
      e.state = b->action == HK_WIDGET_IN || b->action == HK_WIDGET_OUT ? GDK_MOD1_MASK : GDK_CONTROL_MASK;
      e.keyval = b->action == HK_ZOOM_RESET ? GDK_KEY_0 :
                 b->action == HK_ZOOM_IN || b->action == HK_WIDGET_IN ? GDK_KEY_equal : GDK_KEY_minus;
      return gtk_ui_zoom_key(in->widget, &e, NULL);
   }
   case HK_ADMIN_PREV: case HK_ADMIN_NEXT: case HK_ADMIN_TAB:
      if (!GTK_IS_NOTEBOOK(admin_view)) return false;
      if (b->action == HK_ADMIN_TAB) {
         if (b->argument < gtk_notebook_get_n_pages(GTK_NOTEBOOK(admin_view)))
            gtk_notebook_set_current_page(GTK_NOTEBOOK(admin_view), b->argument);
      } else {
         int pages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(admin_view));
         int current = gtk_notebook_get_current_page(GTK_NOTEBOOK(admin_view));
         if (pages > 0) gtk_notebook_set_current_page(GTK_NOTEBOOK(admin_view),
             (current + (b->action == HK_ADMIN_PREV ? pages - 1 : 1)) % pages);
      }
      return true;
   case HK_TAB:
      if (pending_tab_timer) {
         g_source_remove(pending_tab_timer); pending_tab_timer = 0; pending_tab_digit = -1;
      }
      return gtk_switch_tab_digit(b->argument, main_win);
   case HK_PREFIX:
      if (gtk_help_is_open()) { gtk_help_hide(); return true; }
      gtk_escape_prefix = TRUE;
      return false;
   }
   return false;
}
#define B(id,label,keys,scope,action) {id,label,keys,scope,action,0}
#define TAB(n,k) {"window.tab." #n,"Select tab " #n,"&" k,"",HK_TAB,n}
#define ADMIN(n,k) {"admin.tab." #n,"Select Admin page " #n,"^" k,"^main/Admin$",HK_ADMIN_TAB,n-1}
static gtk_binding_t gtk_bindings[] = {
   B("help.context","Context help","&question;_&question;&slash;_&slash","",HK_HELP),
   B("help.general","General help","F1","",HK_GENERAL),
   B("server.next","Next server","^Tab","^main(/.*)?$",HK_SERVER),
   B("chat.copy","Copy chat selection","_^C","",HK_COPY),
   B("radio.ptt","Push to talk","&Return;^space","",HK_PTT),
   B("window.fullscreen","Toggle fullscreen","F11","",HK_FULLSCREEN),
   B("window.previous","Previous tab","&Left","",HK_PREVIOUS),
   B("window.next","Next tab","&Right","",HK_NEXT),
   B("server.picker","Server picker","&X","",HK_PICKER),
   B("window.resources","Resource explorer","&O","",HK_RESOURCES),
   B("sdr.directory","SDR Directory","&Z","",HK_DIRECTORY),
   B("chat.focus","Focus chat input","&C","",HK_CHAT),
   B("radio.mode","Focus mode selector","&D","",HK_MODE),
   B("radio.frequency","Focus frequency","&F","",HK_FREQUENCY),
   B("radio.rf_gain","Focus rig gain","&G","",HK_RF_GAIN),
   B("help.commands","Command help","&H","",HK_COMMAND_HELP),
   B("radio.power","Focus TX power","&P","",HK_POWER),
   B("radio.rx_codec","RX codec selector","&R","",HK_RX_CODEC),
   B("radio.tx_codec","TX codec selector","&T","",HK_TX_CODEC),
   B("chat.users","Toggle user list","&U","",HK_USERS),
   B("audio.controls","Focus RX volume","&V","",HK_VOLUME),
   B("radio.width","Filter width selector","&W","",HK_WIDTH),
   B("zoom.in","Zoom in","^equal;^plus;_^plus;&^equal;&^plus","",HK_ZOOM_IN),
   B("zoom.out","Zoom out","^minus;&^minus","",HK_ZOOM_OUT),
   B("zoom.widgets_in","Increase widget scale","&equal;&plus;_&plus","",HK_WIDGET_IN),
   B("zoom.widgets_out","Decrease widget scale","&minus","",HK_WIDGET_OUT),
   B("zoom.reset","Reset zoom","^0","",HK_ZOOM_RESET),
   B("admin.previous","Previous Admin page","^Left","^main/Admin$",HK_ADMIN_PREV),
   B("admin.next","Next Admin page","^Right","^main/Admin$",HK_ADMIN_NEXT),
   B("window.escape_prefix","Escape tab prefix / close help","Escape","",HK_PREFIX),
   TAB(1,"1"), TAB(2,"2"), TAB(3,"3"), TAB(4,"4"), TAB(5,"5"),
   TAB(6,"6"), TAB(7,"7"), TAB(8,"8"), TAB(9,"9"), TAB(10,"0"),
   ADMIN(1,"1"), ADMIN(2,"2"), ADMIN(3,"3"), ADMIN(4,"4"), ADMIN(5,"5"),
   ADMIN(6,"6"), ADMIN(7,"7"), ADMIN(8,"8"), ADMIN(9,"9"), ADMIN(10,"0")
};
#undef B
#undef TAB
#undef ADMIN

static void gtk_register_actions(void) {
   static gboolean registered;
   if (registered) return;
   registered = TRUE;
   for (unsigned i = 0; i < G_N_ELEMENTS(gtk_bindings); i++) {
      gtk_binding_t *b = &gtk_bindings[i];
      if (!rr_hotkey_register(b->id, b->label, b->keys, b->windows, NULL, gtk_action, b))
         Log(LOG_WARN, "gtk.hotkey", "Cannot register %s", b->id);
   }
}
static gboolean gtk_dispatch_key(GtkWidget *widget, GdkEventKey *event) {
   GtkWidget *top = gtk_widget_get_toplevel(widget);
   gui_window_t *window = GTK_IS_WINDOW(top) ? gui_find_window(top, NULL) : NULL;
   const char *context = window ? window->name : top == main_window ? "main" : "dialog";
   char *page_context = NULL;
   if (top == main_window && GTK_IS_NOTEBOOK(main_notebook)) {
      GtkWidget *page = gtk_notebook_get_nth_page(main_notebook, gtk_notebook_get_current_page(main_notebook));
      const char *name = page == admin_tab ? "Admin" : page ? gtk_notebook_get_tab_label_text(main_notebook, page) : NULL;
      const char *graph_context = gtk_audio_graph_hotkey_context();
      if (graph_context) page_context = g_strdup(graph_context);
      else if (name && *name) page_context = g_strdup_printf("main/%s", name);
   }
   GdkModifierType mods = event->state & gtk_accelerator_get_default_mod_mask();
   char *seq = rr_hotkey_sequence(gdk_keyval_name(event->keyval),
        !!(mods & GDK_SHIFT_MASK), !!(mods & GDK_MOD1_MASK),
        !!(mods & GDK_CONTROL_MASK), !!(mods & (GDK_SUPER_MASK | GDK_META_MASK)));
   gtk_input_t in = {widget, event};
   gboolean handled = rr_hotkey_dispatch(seq, context, page_context, &in);
   g_free(page_context);
   g_free(seq);
   return handled;
}
gboolean gtk_hotkey_dispatch_canvas(GtkWidget *widget, GdkEventKey *event) {
   return event && event->type == GDK_KEY_PRESS && gtk_dispatch_key(widget,event);
}
static gboolean gui_global_hotkey_cb(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
   if (!event || event->type != GDK_KEY_PRESS) return FALSE;
   if (ptt_held && event->hardware_keycode == ptt_held_key) return TRUE;
   /* Escape-prefixed navigation retains the existing optional two-digit
    * sequence and physical keyboard position behavior. */
   if (gtk_escape_prefix || pending_tab_timer) {
      gboolean prefix = gtk_escape_prefix;
      gtk_escape_prefix = FALSE;
      gui_window_t *wp = gui_find_window(NULL, "main");
      GtkWidget *main_win = wp ? wp->gtk_win : NULL;
      int digit = event->keyval >= GDK_KEY_0 && event->keyval <= GDK_KEY_9 ? (int)(event->keyval - GDK_KEY_0) :
                  event->keyval >= GDK_KEY_KP_0 && event->keyval <= GDK_KEY_KP_9 ? (int)(event->keyval - GDK_KEY_KP_0) : -1;
      if (digit >= 0 && accept_tab_digit(digit, main_win)) return TRUE;
      if (prefix && main_win) {
         int letter = gtk_letter_window(event);
         if (letter >= 11 && gtk_switch_tab_digit(letter, main_win)) return TRUE;
      }
   }
   if (gtk_dispatch_key(widget, event)) return TRUE;
   if (gtk_chat_history_keypress(widget, event)) return TRUE;
#ifdef RR_HAVE_RUSTYSCRIPT
   /* Legacy script hotkey declarations remain compatible. */
   GdkModifierType mods = event->state & gtk_accelerator_get_default_mod_mask();
   if (!(mods & (GDK_SUPER_MASK | GDK_META_MASK))) {
      const char *name = gdk_keyval_name(gdk_keyval_to_upper(event->keyval));
      if (name) {
         char *sequence = g_strdup_printf("%s%s%s%s", mods&GDK_SHIFT_MASK?"_":"",
            mods&GDK_MOD1_MASK?"&":"",mods&GDK_CONTROL_MASK?"^":"",name);
         gboolean handled = rrclient_script_hotkey(sequence);
         g_free(sequence);
         if (handled) return TRUE;
      }
   }
#endif
   (void)user_data;
   return FALSE;
}
static gboolean gui_global_hotkey_release_cb(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
   if (event && ptt_held && event->hardware_keycode == ptt_held_key) {
      ptt_held = FALSE; ptt_held_key = 0;
      if (ptt_voice_held) {
         ptt_voice_held = FALSE;
         gtk_chat_voice_ptt(false);
         return TRUE;
      }
      return ptt_button_hotkey_release();
   }
   return gtk_ui_zoom_key_release(widget, event, user_data);
}
/* Keep Ctrl-Tab ahead of GTK notebook traversal, but consult the registry
 * rather than a second hardcoded server-cycle action. */
static gboolean gtk_registry_accel(GtkAccelGroup *group, GObject *object, guint keyval, GdkModifierType modifiers, gpointer unused) {
   (void)group; (void)unused;
   if (!GTK_IS_WIDGET(object)) return FALSE;
   (void)keyval; (void)modifiers;
   GdkEvent *event = gtk_get_current_event();
   if (!event) return FALSE;
   gboolean handled = event->type == GDK_KEY_PRESS && gtk_dispatch_key(GTK_WIDGET(object), &event->key);
   gdk_event_free(event);
   return handled;
}
static gboolean gtk_hotkey_focus_out(GtkWidget *widget, GdkEventFocus *event, gpointer unused) {
   (void)widget; (void)event; (void)unused;
   if (ptt_held) {
      ptt_held = FALSE; ptt_held_key = 0;
      if (ptt_voice_held) {
         ptt_voice_held = FALSE;
         gtk_chat_voice_ptt(false);
      } else {
         ptt_button_hotkey_cancel();
      }
   }
   gtk_escape_prefix = FALSE;
   return FALSE;
}
bool gui_hotkey_register(GtkWidget *widget) {
   if (!widget) return true;
   if (g_object_get_data(G_OBJECT(widget), "rr-global-hotkeys")) return false;
   gtk_register_actions();
   g_object_set_data(G_OBJECT(widget), "rr-global-hotkeys", GINT_TO_POINTER(1));
   if (GTK_IS_WINDOW(widget) && widget == main_window) {
      GtkAccelGroup *accels = gtk_accel_group_new();
      gtk_accel_group_connect(accels, GDK_KEY_Tab, GDK_CONTROL_MASK, GTK_ACCEL_LOCKED,
                              g_cclosure_new(G_CALLBACK(gtk_registry_accel), NULL, NULL));
      gtk_window_add_accel_group(GTK_WINDOW(widget), accels);
      g_object_unref(accels);
   }
   if (GTK_IS_WINDOW(widget))
      g_signal_connect(widget, "focus-out-event", G_CALLBACK(gtk_hotkey_focus_out), NULL);
   g_signal_connect(widget, "key-press-event", G_CALLBACK(gui_global_hotkey_cb), widget);
   g_signal_connect(widget, "key-release-event", G_CALLBACK(gui_global_hotkey_release_cb), widget);
   return false;
}
