#include <rrclient/gtk.status-log.h>
#include "gtk.toolbar-icons.h"
#include <rrclient/gtk/gtk.audio-routing.h>
#include "gtk.chat-context.h"
#include "gtk.clock.h"
//
// rrclient/gtk/gtk.chat.c: Chat stuff
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <rrclient/irc.stats.h>
#include <rrclient/gtk/gtk.tabs.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <limits.h>
#include <librustyaxe/core.h>
#include <librustyaxe/maidenhead.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/cmd.h>
#include <rrclient/cmd.help.h>
#include <rrclient/ui.h>
#include <rrclient/connman.h>
#include <rrclient/media.direct.h>
#include <rrclient/sercom.h>
#include <rrclient/media.h>
#include <rrclient/rooms.h>
#include <rrclient/vfo.h>
#include <rrclient/vfo.snapshot.h>
#include <rrclient/local.bridge.h>
#include <rrclient/remote.spectrum.h>
#include <rrclient/gtk/gtk.freqentry.h>
#include <rrclient/objects.h>
#include <rrclient/gtk/ui.speech.h>
#include <rrclient/gtk/gtk.core.h>
#include <rrclient/gtk/gtk.floating-panel.h>
#include <rrclient/database.h>
#include <rrclient/gtk/gtk.spectrum.h>
#include <rrclient/gtk/gtk.connect-button.h>
#include <rrclient/gtk/gtk.vfo-box.h>
#include <rrclient/gtk/gtk.mode-box.h>
#include "gtk.tuning-group.h"
#include <rrclient/audio.blocks.h>
#include <rrclient/audio.h>
#include <rrclient/tuning.groups.h>
#include <rrclient/userlist.h>
#include <rrclient/irc.whois.h>
#include <rrclient/irc.audio.session.h>
#include <rrclient/voice.h>
#include <rrclient/room.voice.codec.h>
#include <rrclient/room.voice.policy.h>

extern dict *cfg;  // main.c
extern time_t now; // main.c
extern GtkWidget *main_notebook, *status_tab, *rr_main_toolbar;
extern bool cfg_ui_gtk_vfo_on_top;

///////////////
static GPtrArray *input_history = NULL;
typedef struct {
   GPtrArray *local;
   int index;
   char *draft;
   bool shared;
} GtkInputHistory;

typedef struct {
   GArray *positions;
   char *snapshot;
   int pending_position;
   bool loading;
   GPtrArray *undo, *redo;
} GtkFormatState;

static void input_history_free(gpointer data) {
   GtkInputHistory *history = data;

   if (history->local) {
      g_ptr_array_unref(history->local);
   }
   g_free(history->draft);
   g_free(history);
}

static GtkInputHistory *entry_history(GtkWidget *entry, GPtrArray **lines) {
   GtkInputHistory *history = g_object_get_data(G_OBJECT(entry), "rr-input-history");
   bool shared = cfg_get_bool("ui.shared-input-history", true);

   if (!history) {
      history = g_new0(GtkInputHistory, 1);
      history->index = -1;
      g_object_set_data_full(G_OBJECT(entry), "rr-input-history", history, input_history_free);
   }

   if (history->shared != shared) {
      history->shared = shared;
      history->index = -1;
      g_clear_pointer(&history->draft, g_free);
   }

   if (!shared && !history->local) {
      history->local = g_ptr_array_new_with_free_func(g_free);
   }
   *lines = shared ? input_history : history->local;

   return history;
}

GtkWidget *chat_textview = NULL;
GtkWidget *chat_entry = NULL;
GtkTextBuffer *text_buffer = NULL;

typedef struct {
   char room[128];
   char server[512];
   bool is_query;
   GtkWidget *page;
   GtkWidget *view;
   GtkWidget *entry;
} GtkRoomTab;

static GHashTable *room_tabs = NULL;
static GtkRoomTab *status_room_tab = NULL;
static GtkWidget *status_send_button;
static gboolean status_network_tick(gpointer unused);
static gboolean typing_shutting_down;

bool gtk_chat_status_active(void) {
   if (!main_notebook || !status_tab) {
      return false;
   }

   return gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook))) == status_tab;
}

static void gtk_chat_server_selected(const char *event, const char *data, rrconn_t *cptr, void *user) {
   (void)event;
   (void)data;
   (void)cptr;
   (void)user;

   if (status_send_button) {
      const char *name = rrclient_selected_server();
      char label[1024];
      snprintf(label, sizeof(label), name ? "Send|%s|" : "Send", name);
      gtk_button_set_label(GTK_BUTTON(status_send_button), label);
   }
   /* Update selected-server status immediately, not at the next sample. */
   status_network_tick(NULL);
   userlist_redraw_gtk();
}

int next_chat_tab = 5;

/* Tab cycling is navigation, not an instruction to retarget CAT/GPS. */
static bool navigation_only;
void gtk_chat_set_navigation_only(bool value) {
   navigation_only = value;
}

extern void vfo_controls_set_rx_only(bool rx_only);
static GtkWidget *room_vfo_box;
static GtkWidget *room_rf_strip;
static RRFloatPanel *room_vfo_panel;
static RRFloatPanel *room_rf_panel;
static void room_rf_panel_refresh(void);
/* Default follows rig tabs; an explicit title-menu selection always wins. */
static gboolean room_vfo_follow_chat = TRUE;
static void gtk_chat_update_vfo_controls(GtkRoomTab *tab);
static gboolean gtk_chat_view_at_end(GtkWidget *view);

static void gtk_chat_select_tab(GtkNotebook *notebook, GtkWidget *page, guint page_num, gpointer user_data) {
   (void)notebook;
   (void)page_num;
   (void)user_data;
   GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

   if (tab && tab->view && GTK_IS_TEXT_VIEW(tab->view)) {
      if (tab->server[0]) {
         rrclient_connection_select(tab->server);
      }
      chat_textview = tab->view;
      chat_entry = tab->entry;
      text_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab->view));
      /* Hidden pages may receive text and resize while unmapped. Preserve
       * the viewer's scroll intent rather than the stale adjustment. */
      if (g_object_get_data(G_OBJECT(tab->view), "rr-follow-bottom")) {
         gtk_chat_view_schedule_follow(tab->view);
      }
      /* The shared user list follows the selected room, including when it is detached in its own window. */
      userlist_redraw_gtk();
      rrclient_media_room_selected(tab->room);
      /* IRC and ordinary chat tabs must not steal the last rig's CAT/GPS focus. */
      rrconn_t *rig_connection = rrclient_connection_find(tab->server);

      if (!navigation_only && rig_connection && rig_connection->is_ws) {
         rr_sercom_focus_room(tab->server, tab->room);
      }

      if (room_vfo_follow_chat) {
         gtk_chat_update_vfo_controls(tab);
      }
      // Retained streams send no new subscription reply when revisiting a tab.
      // Refresh after moving/creating the shared VFO widget, including its list.
      codec_pickers_refresh();
   }
}


const char *gtk_chat_current_room(void);
/* Chat room mic and rig PTT are separate authorization and signal paths. */
bool gtk_chat_voice_ptt_available(void) {
   const char *room = gtk_chat_current_room();
   /* An offline or not-yet-joined ordinary room still must NOT key a rig. */
   return rr_room_voice_eligible(room, room && rrclient_room_has_vfos(room));
}
static void gtk_chat_voice_refresh(GtkWidget *button) {
   const char *room = g_object_get_data(G_OBJECT(button), "rr-voice-room");
   bool ready = rrclient_room_voice_available() && room &&
                rrclient_room_is_joined(room) && !rrclient_room_offline(room) &&
                !rrclient_room_has_vfos(room);
   bool talking = ready && rrclient_room_voice_talking(room);
   int state = !ready ? 0 : talking ? 2 : 1;
   if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "rr-voice-state")) == state + 1) return;
   g_object_set_data(G_OBJECT(button), "rr-voice-state", GINT_TO_POINTER(state + 1));
   gtk_widget_set_sensitive(button, ready);
   GtkWidget *image = gtk_image_new_from_icon_name(talking ?
      "audio-input-microphone-symbolic" : "microphone-sensitivity-muted-symbolic",
      GTK_ICON_SIZE_BUTTON);
   gtk_button_set_image(GTK_BUTTON(button), image);
   gtk_widget_set_tooltip_text(button, !rrclient_room_voice_available() ?
      "Voice unavailable until compressed codec adapters are connected" :
      talking ? "Mute room microphone (not rig PTT)" :
                "Unmute room microphone (not rig PTT)");
}
static gboolean gtk_chat_voice_tick(gpointer data) {
   gtk_chat_voice_refresh(GTK_WIDGET(data));
   return G_SOURCE_CONTINUE;
}
static void gtk_chat_voice_timer_stop(GtkWidget *widget, gpointer data) {
   (void)widget;
   g_source_remove(GPOINTER_TO_UINT(data));
}
static void gtk_chat_voice_clicked(GtkButton *button, gpointer unused) {
   (void)unused;
   const char *room = g_object_get_data(G_OBJECT(button), "rr-voice-room");
   if (!room || !rrclient_room_voice_available()) return;
   char *args[] = {"roomvoice", "talk",
                   rrclient_room_voice_talking(room) ? "off" : "on", (char *)room};
   cmd_roomvoice(4, args);
   gtk_chat_voice_refresh(GTK_WIDGET(button));
}
bool gtk_chat_voice_ptt(bool on) {
   if (!gtk_chat_voice_ptt_available()) return false;
   if (rrclient_room_voice_available()) {
      const char *room = gtk_chat_current_room();
      char *args[] = {"roomvoice", "talk", on ? "on" : "off", (char *)room};
      cmd_roomvoice(4, args);
   }
   /* Consume PTT even before codec support: never inadvertently key a rig. */
   return true;
}

static char *gtk_chat_serialize_entry(GtkWidget *entry);
static bool gtk_chat_copy_widgets(GtkWidget *view, GtkWidget *entry) {
   gint first, last;
   bool input_selected = entry && GTK_IS_EDITABLE(entry) && gtk_editable_get_selection_bounds(GTK_EDITABLE(entry), &first, &last);
   GtkTextBuffer *buffer = view && GTK_IS_TEXT_VIEW(view) ? gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)) : NULL;
   GtkTextIter start, end;
   bool transcript_selected = buffer && gtk_text_buffer_get_selection_bounds(buffer, &start, &end);

   /* GTK can retain selections in both widgets. Prefer the focused one. */
   if (input_selected && (!transcript_selected || !gtk_widget_has_focus(view))) {
      char *raw = gtk_chat_serialize_entry(entry);
      char *part = g_utf8_substring(raw, MIN(first, last), MAX(first, last));
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), part, -1);
      g_free(part);
      g_free(raw);

      return true;
   }

   if (transcript_selected) {
      char *raw = gtk_chat_copy_formatted(start, &end);
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), raw, -1);
      g_free(raw);

      return true;
   }

   return false;
}

static void gtk_chat_view_copy(GtkTextView *view, gpointer unused) {
   (void)unused;
   GtkTextIter a, b;
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
   if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b)) {
      g_signal_stop_emission_by_name(view, "copy-clipboard");
      char *raw = gtk_chat_copy_formatted(a, &b);
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), raw, -1);
      g_free(raw);
   }
}

static gboolean gtk_chat_view_keypress(GtkWidget *view, GdkEventKey *event, gpointer user_data) {
   (void)user_data;

   if (!event || event->type != GDK_KEY_PRESS || (event->keyval != GDK_KEY_c && event->keyval != GDK_KEY_C)) {
      return FALSE;
   }
   GdkModifierType modifiers = event->state & gtk_accelerator_get_default_mod_mask();

   if (modifiers != (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
      return FALSE;
   }

   return gtk_chat_copy_widgets(view, g_object_get_data(G_OBJECT(view), "rr-chat-entry"));
}

bool gtk_chat_copy_selection(void) {
   GtkWidget *view = chat_textview, *entry = chat_entry;

   if (main_notebook) {
      GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook)));
      GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

      if (tab) {
         view = tab->view;
         entry = tab->entry;
      }
   }

   return gtk_chat_copy_widgets(view, entry);
}

bool gtk_chat_room_widgets(const char *room, GtkTextBuffer **buffer, GtkWidget **view) {
   GtkRoomTab *tab = NULL;

   if (!room || !*room || !strcasecmp(room, "status")) {
      tab = status_room_tab;
   } else if (room_tabs) {
      tab = g_hash_table_lookup(room_tabs, gtk_chat_window_name(room));
   }

   if (!tab) {
      return false;
   }

   if (!tab->view || !GTK_IS_TEXT_VIEW(tab->view)) {
      return false;
   }

   if (buffer) {
      *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tab->view));
   }

   if (view) {
      *view = tab->view;
   }

   return true;
}

const char *gtk_chat_current_server(void) {
   if (!main_notebook) {
      return NULL;
   }
   GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook)));
   GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;
   return tab && tab->server[0] ? tab->server : NULL;
}

const char *gtk_chat_current_room(void) {
   if (!main_notebook) {
      return NULL;
   }
   gint page_num = gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook));
   GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), page_num);
   GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

   return tab && tab->room[0] ? tab->room : NULL;
}

/* GTK may change adjustments during hidden-page reflow without a user
 * scrolling. Only mapped adjustments reflect fresh user intent. */
static gboolean gtk_chat_view_at_end(GtkWidget *view) {
   if (!GTK_IS_TEXT_VIEW(view)) {
      return FALSE;
   }
   GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
   if (!adj) {
      return TRUE;
   }
   return gtk_adjustment_get_value(adj) + gtk_adjustment_get_page_size(adj) >= gtk_adjustment_get_upper(adj) - 3.0;
}
bool gtk_chat_view_should_follow(GtkWidget *view) {
   if (!GTK_IS_TEXT_VIEW(view)) {
      return false;
   }
   /* A reflow may temporarily displace even a mapped adjustment.
    * Only user scrolling is allowed to change this remembered intent. */
   return g_object_get_data(G_OBJECT(view), "rr-follow-bottom") != NULL;
}
static gboolean gtk_chat_follow_user_idle(gpointer data) {
   GtkWidget *view = GTK_WIDGET(data);
   if (gtk_widget_get_mapped(view)) {
      g_object_set_data(G_OBJECT(view), "rr-follow-bottom", GINT_TO_POINTER(gtk_chat_view_at_end(view)));
   }
   return G_SOURCE_REMOVE;
}
/* Wheel, touch/trackpad, keyboard and scrollbar input are user intent.
 * Ordinary adjustment changes during page switches and text reflow are not. */
static void gtk_chat_follow_user_update(GtkWidget *view) {
   g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, gtk_chat_follow_user_idle, g_object_ref(view), g_object_unref);
}
static gboolean gtk_chat_follow_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer data) {
   (void)widget;
   (void)event;
   gtk_chat_follow_user_update(GTK_WIDGET(data));
   return FALSE;
}
static gboolean gtk_chat_follow_scrollbar_release(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   (void)widget;
   (void)event;
   gtk_chat_follow_user_update(GTK_WIDGET(data));
   return FALSE;
}
static gboolean gtk_chat_follow_key_release(GtkWidget *widget, GdkEventKey *event, gpointer data) {
   (void)widget;
   switch (event->keyval) {
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
      case GDK_KEY_Up:
      case GDK_KEY_Down:
      case GDK_KEY_Home:
      case GDK_KEY_End:
         gtk_chat_follow_user_update(GTK_WIDGET(data));
         break;
   }
   return FALSE;
}
static gboolean gtk_chat_follow_idle(gpointer data) {
   GtkWidget *view = GTK_WIDGET(data);
   if (gtk_widget_get_mapped(view)) {
      ui_scroll_to_end(view);
   }
   g_object_set_data(G_OBJECT(view), "rr-follow-pending", NULL);
   return G_SOURCE_REMOVE;
}
void gtk_chat_view_schedule_follow(GtkWidget *view) {
   if (!GTK_IS_TEXT_VIEW(view)) {
      return;
   }
   g_object_set_data(G_OBJECT(view), "rr-follow-bottom", GINT_TO_POINTER(1));
   if (g_object_get_data(G_OBJECT(view), "rr-follow-pending")) {
      return;
   }
   g_object_set_data(G_OBJECT(view), "rr-follow-pending", GINT_TO_POINTER(1));
   g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, gtk_chat_follow_idle, g_object_ref(view), g_object_unref);
}

// XXX: Move this to gtk.core.c
// Scroll to the end of a GtkTextView
gboolean ui_scroll_to_end(gpointer data) {
   if (!data) {
      Log(LOG_CRAZY, "ui.gtk", "ui_scroll_to_end: data == NULL");

      return FALSE;
   }

   GtkTextView *chat_textview = GTK_TEXT_VIEW(data);
   /* Scrolling to the end iter can also pan horizontally to the end of a long replay line, hiding the start of every chat line. Only scroll vertically;
    * horizontal chat position must stay at the left edge. */
   GtkAdjustment *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(chat_textview));
   GtkAdjustment *horizontal = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(chat_textview));

   if (vertical) {
      gtk_adjustment_set_value(vertical, MAX(gtk_adjustment_get_lower(vertical), gtk_adjustment_get_upper(vertical) - gtk_adjustment_get_page_size(vertical)));
   }

   if (horizontal) {
      gtk_adjustment_set_value(horizontal, gtk_adjustment_get_lower(horizontal));
   }

   // remove the idle handler after it runs
   return FALSE;
}

//////////

static bool gtk_chat_do_completion(GtkEntry *entry) {
   const char *profile = g_object_get_data(G_OBJECT(entry), "rr-server-name");

   if (profile && *profile) {
      rrclient_connection_select(profile);
   }
   const char *line = gtk_entry_get_text(entry);
   int tui_cursor_pos = gtk_editable_get_position(GTK_EDITABLE(entry));

   if (!line || tui_cursor_pos <= 0) {
      return false;
   }
   size_t cursor = (size_t)(g_utf8_offset_to_pointer(line, tui_cursor_pos) - line);
   void *old_state = g_object_get_data(G_OBJECT(entry), "rr-nick-completion");
   void *state = old_state;
   char *completed = client_chat_complete(line, &cursor, &state);

   if (state != old_state) {
      /* The common helper already released the old state. */
      g_object_steal_data(G_OBJECT(entry), "rr-nick-completion");
      g_object_set_data_full(G_OBJECT(entry), "rr-nick-completion", state, client_chat_completion_free);
   }

   if (completed) {
      gtk_entry_set_text(entry, completed);
      gtk_editable_set_position(GTK_EDITABLE(entry), g_utf8_pointer_to_offset(completed, completed + cursor));
      free(completed);

      return true;
   }
   // Find start of word before cursor
   tui_cursor_pos = (int)(g_utf8_offset_to_pointer(line, tui_cursor_pos) - line);
   int start = tui_cursor_pos;

   while (start > 0 && line[start - 1] != ' ') {
      start--;
   }
   int word_len = tui_cursor_pos - start;

   if (word_len < 0) {
      return false;
   }

   char word[TUI_INPUTLEN];

   if (word_len >= sizeof(word)) {
      return false;
   }

   memcpy(word, line + start, word_len);
   word[word_len] = '\0';

   char *prefix = g_strndup(line, tui_cursor_pos);
   char **matches = completion_collect(prefix, word);
   g_free(prefix);

   if (!matches || !matches[0]) {
      completion_free(matches);

      return false;
   }

   int nmatch = 0;
   while (matches[nmatch]) {
      nmatch++;
   }
   // Longest common prefix
   size_t plen = strlen(matches[0]);

   for (int i = 1; i < nmatch; i++) {
      size_t j = 0;

      while (j < plen && matches[i][j] && matches[0][j] == matches[i][j]) {
         j++;
      }
      plen = j;
   }

   // Single match or unambiguous prefix
   if (nmatch == 1 || plen > (size_t)word_len) {
      size_t replace_len = plen;
      bool add_space = (nmatch == 1);

      if (add_space) {
         replace_len++;
      }

      /* Compute the output from its actual components, avoiding subtraction
       * from the input length and preserving space for the trailing NUL. */
      size_t prefix_len = (size_t)start;
      size_t suffix_len = strlen(line + tui_cursor_pos);

      if (prefix_len > SIZE_MAX - replace_len - 1 || suffix_len > SIZE_MAX - prefix_len - replace_len - 1) {
         completion_free(matches);

         return false;
      }
      char *new_line = malloc(prefix_len + replace_len + suffix_len + 1);

      if (!new_line) {
         completion_free(matches);

         return false;
      }

      memcpy(new_line, line, prefix_len);
      memcpy(new_line + prefix_len, matches[0], plen);

      if (add_space) {
         new_line[prefix_len + plen] = ' ';
      }

      memcpy(new_line + prefix_len + replace_len, line + tui_cursor_pos, suffix_len + 1);

      gtk_entry_set_text(entry, new_line);
      gtk_editable_set_position(GTK_EDITABLE(entry), g_utf8_pointer_to_offset(new_line, new_line + start + replace_len));

      free(new_line);
      completion_free(matches);

      return true;
   }
   // Ambiguous: print candidates into the chat window
   // theme.completion contains a decoded IRC color control prefix.
   const char *completion_color = cfg_get("theme.completion");

   if (!completion_color || !*completion_color) {
      completion_color = "\00313";
   }
   // PARITY: TUI completion uses the same configured IRC color prefix.
   char color_tag[64];

   snprintf(color_tag, sizeof(color_tag), "%s", completion_color);

   // Multi-column layout across a few lines (column-major, like the TUI)
   {
      char labels[TUI_MAX_COMPLETIONS_SHOWN][512];
      int maxlen = 0;
      int nshown = nmatch > TUI_MAX_COMPLETIONS_SHOWN ? TUI_MAX_COMPLETIONS_SHOWN : nmatch;

      for (int i = 0; i < nshown; i++) {
         completion_describe(gtk_entry_get_text(entry), matches[i], labels[i], sizeof(labels[i]));
         int l = (int)strlen(labels[i]);

         if (l > maxlen) {
            maxlen = l;
         }
      }

      // Each column is the entry plus two spaces of gutter; assume ~80 cols
      int cols = maxlen > 0 ? 80 / (maxlen + 2) : 1;

      if (cols < 1) {
         cols = 1;
      }

      int rows = (nshown + cols - 1) / cols;

      for (int r = 0; r < rows; r++) {
         char line[1024];
         size_t pos = 0;

         pos += snprintf(line + pos, sizeof(line) - pos, "  ");

         for (int c = 0; c < cols; c++) {
            int idx = c * rows + r; // column-major so matches read down each column

            if (idx >= nshown) {
               break;
            }
            pos += snprintf(line + pos, sizeof(line) - pos, "%-*s  ", maxlen, labels[idx]);

            if (pos >= sizeof(line) - 1) {
               break;
            }
         }

         char colored[1100];

         snprintf(colored, sizeof(colored), "%s%s\017", color_tag, line);
         char *markup = gtk_colorize_string(colored);

         if (markup) {
            GtkTextIter iter;

            gtk_text_buffer_get_end_iter(text_buffer, &iter);
            gtk_text_buffer_insert_markup(text_buffer, &iter, markup, -1);
            g_free(markup);
         } else {
            gtk_text_buffer_insert_at_cursor(text_buffer, line, -1);
         }
         gtk_text_buffer_insert_at_cursor(text_buffer, "\n", -1);
      }
   }

   if (nmatch > TUI_MAX_COMPLETIONS_SHOWN) {
      char buf[64];

      snprintf(buf, sizeof(buf), "... and %d more\n", nmatch - TUI_MAX_COMPLETIONS_SHOWN);

      gtk_text_buffer_insert_at_cursor(text_buffer, buf, -1);
   }

   completion_free(matches);
   gtk_chat_view_schedule_follow(chat_textview);

   return false;
}

static void gtk_chat_format_state_free(gpointer data) {
   GtkFormatState *state = data;
   g_array_unref(state->positions);
   g_ptr_array_unref(state->undo);
   g_ptr_array_unref(state->redo);
   g_free(state->snapshot);
   g_free(state);
}

static GtkFormatState *gtk_chat_format_state(GtkWidget *entry) {
   GtkFormatState *state = g_object_get_data(G_OBJECT(entry), "rr-format-state");

   if (!state) {
      state = g_new0(GtkFormatState, 1);
      state->positions = g_array_new(FALSE, FALSE, sizeof(guint));
      state->snapshot = g_strdup("");
      state->pending_position = -1;
      state->undo = g_ptr_array_new_with_free_func(g_free);
      state->redo = g_ptr_array_new_with_free_func(g_free);
      g_object_set_data_full(G_OBJECT(entry), "rr-format-state", state, gtk_chat_format_state_free);
   }

   return state;
}

static gboolean gtk_chat_position_is_token(GtkFormatState *state, guint position) {
   guint low = 0, high = state->positions->len;
   while (low < high) {
      guint mid = low + (high - low) / 2;
      guint value = g_array_index(state->positions, guint, mid);

      if (value < position) {
         low = mid + 1;
      } else {
         high = mid;
      }
   }
   return low < state->positions->len && g_array_index(state->positions, guint, low) == position;
}

static void gtk_chat_apply_format_attributes(GtkWidget *entry, GtkFormatState *state) {
   PangoAttrList *attrs = pango_attr_list_new();

   const char *p = state->snapshot;
   guint previous = 0;

   for (guint i = 0; i < state->positions->len; i++) {
      guint position = g_array_index(state->positions, guint, i);
      p = g_utf8_offset_to_pointer(p, position - previous);
      previous = position;

      if (!*p) {
         continue;
      }
      guint start = (guint)(p - state->snapshot);
      guint end = (guint)(g_utf8_next_char(p) - state->snapshot);
      PangoAttribute *foreground = pango_attr_foreground_new(0xffff, 0xffff, 0xffff);
      PangoAttribute *background = pango_attr_background_new(0x3030, 0x6060, 0xb0b0);
      PangoAttribute *weight = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
      foreground->start_index = background->start_index = weight->start_index = start;
      foreground->end_index = background->end_index = weight->end_index = end;
      pango_attr_list_insert(attrs, foreground);
      pango_attr_list_insert(attrs, background);
      pango_attr_list_insert(attrs, weight);
   }

   gtk_entry_set_attributes(GTK_ENTRY(entry), attrs);
   pango_attr_list_unref(attrs);
}

/* Paste IRC control bytes as editor formatting tokens, not literal letters. */
static void gtk_chat_set_serialized_entry(GtkWidget *entry, const char *serialized);

static void gtk_chat_entry_paste(GtkEntry *widget, gpointer unused) {
   (void)unused;
   GtkWidget *entry = GTK_WIDGET(widget);
   char *paste = gtk_clipboard_wait_for_text(gtk_widget_get_clipboard(entry, GDK_SELECTION_CLIPBOARD));
   if (!paste) {
      return;
   }
   if (!strpbrk(paste, "\002\003\004\017\021\026\035\036\037")) {
      g_free(paste);
      return;
   }
   g_signal_stop_emission_by_name(entry, "paste-clipboard");
   gint a, b;
   if (!gtk_editable_get_selection_bounds(GTK_EDITABLE(entry), &a, &b)) {
      a = b = gtk_editable_get_position(GTK_EDITABLE(entry));
   }
   char *raw = gtk_chat_serialize_entry(entry);
   char *left = g_utf8_substring(raw, 0, MIN(a, b));
   char *right = g_strdup(g_utf8_offset_to_pointer(raw, MAX(a, b)));
   for (char *p = paste; *p; p++) {
      if (*p == '\r' || *p == '\n') {
         *p = ' ';
      }
   }
   char *combined = g_strconcat(left, paste, right, NULL);
   GtkFormatState *state = gtk_chat_format_state(entry);
   if (state->undo->len >= 100) {
      g_ptr_array_remove_index(state->undo, 0);
   }
   g_ptr_array_add(state->undo, raw);
   g_ptr_array_set_size(state->redo, 0);
   gtk_chat_set_serialized_entry(entry, combined);
   gtk_editable_set_position(GTK_EDITABLE(entry), MIN(a, b) + g_utf8_strlen(paste, -1));
   g_free(left);
   g_free(right);
   g_free(combined);
   g_free(paste);
}

static void gtk_chat_entry_copy(GtkEntry *widget, gpointer unused) {
   (void)unused;
   gint a, b;
   if (gtk_editable_get_selection_bounds(GTK_EDITABLE(widget), &a, &b)) {
      g_signal_stop_emission_by_name(widget, "copy-clipboard");
      char *raw = gtk_chat_serialize_entry(GTK_WIDGET(widget));
      char *part = g_utf8_substring(raw, MIN(a, b), MAX(a, b));
      gtk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(widget), GDK_SELECTION_CLIPBOARD), part, -1);
      g_free(part);
      g_free(raw);
   }
}

static void gtk_chat_color_choice(GtkButton *button, gpointer data);

static void gtk_chat_color_popover_fill(GtkWidget *entry, bool backgrounds, unsigned int foreground) {
   GtkWidget *popover = g_object_get_data(G_OBJECT(entry), "rr-color-popover");
   GtkWidget *old_grid = gtk_bin_get_child(GTK_BIN(popover));

   if (old_grid) {
      gtk_widget_destroy(old_grid);
   }
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 3);

   for (unsigned int color = 0; color < 100; color++) {
      char sample[32];

      if (backgrounds) {
         snprintf(sample, sizeof(sample), "\003%u,%u[%u,%u]", foreground, color, foreground, color);
      } else {
         snprintf(sample, sizeof(sample), "\003%u[%u]", color, color);
      }
      char *markup = gtk_colorize_string(sample);
      GtkWidget *label = gtk_label_new(NULL);

      if (markup) {
         gtk_label_set_markup(GTK_LABEL(label), markup);
         g_free(markup);
      }
      GtkWidget *choice = gtk_button_new();
      gtk_container_add(GTK_CONTAINER(choice), label);
      const char *name = gtk_mirc_color_name(color);
      char *tip = backgrounds ? g_strdup_printf("%s on %s", gtk_mirc_color_name(foreground), name) : g_strdup_printf("%s (%u)", name, color);
      gtk_widget_set_tooltip_text(choice, tip);
      g_free(tip);
      g_object_set_data(G_OBJECT(choice), "rr-color-entry", entry);
      g_object_set_data(G_OBJECT(choice), "rr-color-value", GUINT_TO_POINTER(color));
      g_signal_connect(choice, "clicked", G_CALLBACK(gtk_chat_color_choice), entry);
      gtk_grid_attach(GTK_GRID(grid), choice, color % 10, color / 10, 1, 1);
   }

   gtk_container_add(GTK_CONTAINER(popover), grid);
   gtk_widget_show_all(popover);
   gtk_popover_popup(GTK_POPOVER(popover));
}

static char *gtk_chat_serialize_entry(GtkWidget *entry) {
   GtkFormatState *state = gtk_chat_format_state(entry);
   const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
   GString *serialized = g_string_new(NULL);
   guint position = 0;

   for (const char *p = text; *p; p = g_utf8_next_char(p), position++) {
      if (gtk_chat_position_is_token(state, position)) {
         guint8 control = gtk_formatting_control(g_utf8_get_char(p));

         if (control) {
            g_string_append_c(serialized, (char)control);
         } else {
            g_string_append_len(serialized, p, g_utf8_next_char(p) - p);
         }
      } else {
         g_string_append_len(serialized, p, g_utf8_next_char(p) - p);
      }
   }

   return g_string_free(serialized, FALSE);
}

static void gtk_chat_set_serialized_entry(GtkWidget *entry, const char *serialized) {
   GtkFormatState *state = gtk_chat_format_state(entry);
   GString *display = g_string_new(NULL);
   GArray *positions = g_array_new(FALSE, FALSE, sizeof(guint));
   guint position = 0;

   for (const char *p = serialized; *p;) {
      const char *token = gtk_formatting_token((guint8)*p);

      if (token) {
         g_array_append_val(positions, position);
         g_string_append(display, token);
         position++;
         p++;
      } else {
         const char *next = g_utf8_next_char(p);
         g_string_append_len(display, p, next - p);
         position++;
         p = next;
      }
   }

   state->loading = true;
   gtk_entry_set_text(GTK_ENTRY(entry), display->str);
   state->loading = false;
   g_array_unref(state->positions);
   state->positions = positions;
   g_free(state->snapshot);
   state->snapshot = g_string_free(display, FALSE);
   gtk_chat_apply_format_attributes(entry, state);
   gtk_editable_set_position(GTK_EDITABLE(entry), -1);
}

static gint gtk_chat_uint_compare(gconstpointer left, gconstpointer right) {
   guint a = *(const guint *)left;
   guint b = *(const guint *)right;

   return (a > b) - (a < b);
}

static gboolean gtk_chat_update_color_popup(gpointer data) {
   GtkWidget *entry = GTK_WIDGET(data);
   GtkFormatState *state = gtk_chat_format_state(entry);

   if (!GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-active"))) {
      return G_SOURCE_REMOVE;
   }

   const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
   int start = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-start")) - 1;
   int cursor = gtk_editable_get_position(GTK_EDITABLE(entry));
   int length = (int)g_utf8_strlen(text, -1);

   if (start < 0 || cursor <= start || start >= length) {
      goto hide_color_popup;
   }
   const char *p = g_utf8_offset_to_pointer(text, start);

   if (!gtk_chat_position_is_token(state, (guint)start) || gtk_formatting_control(g_utf8_get_char(p)) != 0x03) {
      goto hide_color_popup;
   }
   p = g_utf8_next_char(p);
   const char *end = g_utf8_offset_to_pointer(text, cursor);
   int foreground = -1;
   bool comma = false;

   for (; p < end; p++) {
      if (*p == ',') {
         if (comma || foreground < 0) {
            goto hide_color_popup;
         }
         comma = true;
      } else if (g_ascii_isdigit(*p)) {
         if (!comma) {
            foreground = (foreground < 0 ? 0 : foreground) * 10 + (*p - '0');
         }
      } else {
         goto hide_color_popup;
      }
   }

   if (comma && (foreground < 0 || foreground >= 100)) {
      goto hide_color_popup;
   }
   int previous_mode = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-mode"));
   int previous_foreground = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-foreground")) - 1;
   bool force_backgrounds = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-force-backgrounds"));
   int mode = comma ? 2 : (force_backgrounds || (previous_mode == 3 && previous_foreground == foreground) ? 3 : 1);
   g_object_set_data(G_OBJECT(entry), "rr-color-insert-position", GINT_TO_POINTER(cursor + 1));
   g_object_set_data(G_OBJECT(entry), "rr-color-mode", GINT_TO_POINTER(mode));
   g_object_set_data(G_OBJECT(entry), "rr-color-foreground", GINT_TO_POINTER(foreground + 1));
   g_object_set_data(G_OBJECT(entry), "rr-color-force-backgrounds", NULL);

   if (previous_mode != mode || ((mode == 2 || mode == 3) && previous_foreground != foreground) || force_backgrounds) {
      gtk_chat_color_popover_fill(entry, mode != 1, foreground);
      gtk_widget_grab_focus(entry);
      gtk_editable_select_region(GTK_EDITABLE(entry), cursor, cursor);
      gtk_editable_set_position(GTK_EDITABLE(entry), cursor);
   }

   return G_SOURCE_REMOVE;

hide_color_popup:
   g_object_set_data(G_OBJECT(entry), "rr-color-active", NULL);
   gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(entry), "rr-color-popover")));

   return G_SOURCE_REMOVE;
}

/* Per-composer ephemeral presence. Draft text never leaves the client. Changes are throttled; the room owner will assign sequence and expiry. */
typedef struct {
   guint pause_source;
   gint64 last_sent;
   gboolean visible, paused;
} GtkTypingComposer;

static void gtk_typing_composer_free(gpointer data) {
   GtkTypingComposer *state = data;

   if (state->pause_source) {
      g_source_remove(state->pause_source);
   }
   g_free(state);
}

static GtkTypingComposer *gtk_typing_state(GtkWidget *entry) {
   GtkTypingComposer *state = g_object_get_data(G_OBJECT(entry), "rr-typing-composer");

   if (!state) {
      state = g_new0(GtkTypingComposer, 1);
      g_object_set_data_full(G_OBJECT(entry), "rr-typing-composer", state, gtk_typing_composer_free);
   }

   return state;
}

static gboolean gtk_typing_emit(GtkWidget *entry, const char *status) {
   const char *room = g_object_get_data(G_OBJECT(entry), "rr-room-name");
   const char *profile = g_object_get_data(G_OBJECT(entry), "rr-server-name");

   /* &local-sdr is a client-owned synthetic room, never joined on
    * rrserver. Its only participant is this client: no typing presence
    * exists to broadcast, regardless of which server tab is focused. */
   if (!room || !g_ascii_strcasecmp(room, "&local-sdr") || (*room != '#' && *room != '&') || !profile || !*profile || rrclient_connection_state(profile) != 1) {
      return FALSE;
   }
   rrconn_t *connection = rrclient_connection_find(profile);

   if (!connection || !connection->is_ws) {
      return FALSE;
   }
   dict *d = dict_new();

   if (!d) {
      return FALSE;
   }
   dict_add(d, "msg.type", "talk");
   dict_add(d, "talk.cmd", "typing");
   dict_add(d, "talk.target", room);
   dict_add(d, "talk.typing", status);
   gboolean sent = ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   dict_free(d);

   return sent;
}

static gboolean gtk_typing_paused(gpointer user) {
   GtkWidget *entry = user;
   GtkTypingComposer *state = g_object_get_data(G_OBJECT(entry), "rr-typing-composer");

   if (!state) {
      return G_SOURCE_REMOVE;
   }
   state->pause_source = 0;

   if (state->visible && !state->paused) {
      if (gtk_typing_emit(entry, "paused")) {
         state->paused = TRUE;
         state->last_sent = g_get_monotonic_time();
      }
   }

   return G_SOURCE_REMOVE;
}

static void gtk_typing_cancel(GtkWidget *entry) {
   if (!entry || !GTK_IS_WIDGET(entry)) {
      return;
   }
   GtkTypingComposer *state = g_object_get_data(G_OBJECT(entry), "rr-typing-composer");

   if (state && state->pause_source) {
      g_source_remove(state->pause_source);
      state->pause_source = 0;
   }
}

void gtk_chat_typing_stop_timers(void) {
   typing_shutting_down = TRUE;

   if (status_room_tab) {
      gtk_typing_cancel(status_room_tab->entry);
   }

   if (room_tabs) {
      GHashTableIter iter;
      gpointer value;
      g_hash_table_iter_init(&iter, room_tabs);
      while (g_hash_table_iter_next(&iter, NULL, &value)) {
         GtkRoomTab *tab = value;

         if (tab) {
            gtk_typing_cancel(tab->entry);
         }
      }
   }
}

static void gtk_typing_entry_changed(GtkWidget *entry) {
   if (typing_shutting_down) {
      return;
   }
   GtkTypingComposer *state = gtk_typing_state(entry);
   const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
   gboolean composing = cfg_get_bool("ui.chat.typing", true) && text && *text && *text != '/';

   if (state->pause_source) {
      g_source_remove(state->pause_source);
      state->pause_source = 0;
   }

   if (!composing) {
      if (state->visible) {
         gtk_typing_emit(entry, "idle");
      }
      state->visible = state->paused = FALSE;
      state->last_sent = 0;

      return;
   }
   const gint64 at = g_get_monotonic_time();

   if (!state->visible) {
      if (gtk_typing_emit(entry, "started")) {
         state->visible = TRUE;
         state->last_sent = at;
      }
   } else if (state->paused || at - state->last_sent >= 2 * G_USEC_PER_SEC) {
      if (gtk_typing_emit(entry, "active")) {
         state->paused = FALSE;
         state->last_sent = at;
      }
   }

   if (state->visible) {
      state->pause_source = g_timeout_add(3000, gtk_typing_paused, entry);
   }
}

static void gtk_chat_entry_changed(GtkEditable *editable, gpointer data) {
   (void)data;
   GtkWidget *entry = GTK_WIDGET(editable);
   GtkFormatState *state = gtk_chat_format_state(entry);
   const char *text = gtk_entry_get_text(GTK_ENTRY(entry));

   if (!state->loading) {
      /* Serialize the previous snapshot, whose token positions still match. */
      GString *prior = g_string_new(NULL);
      guint token = 0, offset = 0;

      for (const char *p = state->snapshot; *p; p = g_utf8_next_char(p), offset++) {
         bool formatted = token < state->positions->len && g_array_index(state->positions, guint, token) == offset;
         guint8 control = formatted ? gtk_formatting_control(g_utf8_get_char(p)) : 0;

         if (formatted) {
            token++;
         }

         if (control) {
            g_string_append_c(prior, control);
         } else {
            g_string_append_len(prior, p, g_utf8_next_char(p) - p);
         }
      }

      if (state->undo->len >= 100) {
         g_ptr_array_remove_index(state->undo, 0);
      }
      g_ptr_array_add(state->undo, g_string_free(prior, FALSE));
      g_ptr_array_set_size(state->redo, 0);
      const char *old = state->snapshot;
      const char *old_end = old + strlen(old);
      const char *new_end = text + strlen(text);
      const char *a = old, *b = text;
      guint prefix = 0;
      while (a < old_end && b < new_end && g_utf8_get_char(a) == g_utf8_get_char(b)) {
         a = g_utf8_next_char(a);
         b = g_utf8_next_char(b);
         prefix++;
      }
      const char *old_suffix = old_end, *new_suffix = new_end;
      guint suffix = 0;
      while (old_suffix > a && new_suffix > b) {
         const char *prev_old = g_utf8_find_prev_char(old, old_suffix);
         const char *prev_new = g_utf8_find_prev_char(text, new_suffix);

         if (!prev_old || !prev_new || g_utf8_get_char(prev_old) != g_utf8_get_char(prev_new)) {
            break;
         }
         old_suffix = prev_old;
         new_suffix = prev_new;
         suffix++;
      }
      guint old_count = (guint)g_utf8_strlen(old, -1);
      guint new_count = (guint)g_utf8_strlen(text, -1);
      guint old_after = old_count - suffix;
      gint delta = (gint)new_count - (gint)old_count;

      guint kept = 0;

      for (guint i = 0; i < state->positions->len; i++) {
         guint position = g_array_index(state->positions, guint, i);

         if (position >= old_after) {
            position = (guint)((gint)position + delta);
         } else if (position >= prefix) {
            continue;
         }
         g_array_index(state->positions, guint, kept++) = position;
      }

      g_array_set_size(state->positions, kept);

      if (state->pending_position >= 0) {
         guint pending = (guint)state->pending_position;
         g_array_append_val(state->positions, pending);
         state->pending_position = -1;
         g_array_sort(state->positions, (GCompareFunc)gtk_chat_uint_compare);
      }
      g_free(state->snapshot);
      state->snapshot = g_strdup(text);
   }
   gtk_chat_apply_format_attributes(entry, state);

   if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-active"))) {
      g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, gtk_chat_update_color_popup, g_object_ref(entry), g_object_unref);
   }

   if (!state->loading) {
      gtk_typing_entry_changed(entry);
   }
}

static void gtk_chat_color_choice(GtkButton *button, gpointer data) {
   GtkWidget *entry = GTK_WIDGET(data);
   unsigned int color = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "rr-color-value"));
   int mode = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-mode"));
   char number[5];
   snprintf(number, sizeof(number), mode == 3 ? ",%02u" : "%02u", color);
   gint position = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-insert-position")) - 1;

   if (position < 0) {
      position = gtk_editable_get_position(GTK_EDITABLE(entry));
   }
   gtk_editable_select_region(GTK_EDITABLE(entry), position, position);
   gtk_editable_insert_text(GTK_EDITABLE(entry), number, -1, &position);
   gtk_editable_set_position(GTK_EDITABLE(entry), position);

   if (mode == 1) {
      g_object_set_data(G_OBJECT(entry), "rr-color-mode", GINT_TO_POINTER(3));
      g_object_set_data(G_OBJECT(entry), "rr-color-foreground", GUINT_TO_POINTER(color + 1));
      g_object_set_data(G_OBJECT(entry), "rr-color-force-backgrounds", GINT_TO_POINTER(1));
   } else if (mode == 2 || mode == 3) {
      g_object_set_data(G_OBJECT(entry), "rr-color-active", NULL);
      gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(entry), "rr-color-popover")));
   }
   gtk_widget_grab_focus(entry);
   gtk_editable_select_region(GTK_EDITABLE(entry), position, position);
   gtk_editable_set_position(GTK_EDITABLE(entry), position);
}

static void gtk_chat_insert_format(GtkWidget *entry, guint8 control) {
   const char *token = gtk_formatting_token(control);

   if (!token) {
      return;
   }
   gint position = gtk_editable_get_position(GTK_EDITABLE(entry));
   gtk_editable_select_region(GTK_EDITABLE(entry), position, position);
   GtkFormatState *state = gtk_chat_format_state(entry);
   state->pending_position = position;

   if (control == 0x03) {
      g_object_set_data(G_OBJECT(entry), "rr-color-active", GINT_TO_POINTER(1));
      g_object_set_data(G_OBJECT(entry), "rr-color-start", GINT_TO_POINTER(position + 1));
   }
   gtk_editable_insert_text(GTK_EDITABLE(entry), token, -1, &position);
   gtk_editable_set_position(GTK_EDITABLE(entry), position);

   if (control == 0x03) {
      gtk_chat_color_popover_fill(entry, false, 0);
      gtk_widget_grab_focus(entry);
   }
   gtk_editable_select_region(GTK_EDITABLE(entry), position, position);
   gtk_editable_set_position(GTK_EDITABLE(entry), position);
}

static void on_send_button_clicked(GtkButton *button, gpointer entry) {
   gtk_widget_grab_focus(GTK_WIDGET(entry));
   parse_chat_input_gtk(button, entry);
}

// Here we support input history for the chat/control window entry input
static gboolean on_chat_entry_keypress(GtkWidget *entry, GdkEventKey *event, gpointer user_data) {
   if (!event || !entry) {
      return FALSE;
   }

   GdkModifierType modifiers = event->state & gtk_accelerator_get_default_mod_mask();

   if ((modifiers & GDK_CONTROL_MASK) && !(modifiers & GDK_MOD1_MASK) &&
       (event->keyval == GDK_KEY_z || event->keyval == GDK_KEY_Z || event->keyval == GDK_KEY_y || event->keyval == GDK_KEY_Y)) {
      GtkFormatState *state = gtk_chat_format_state(entry);
      bool redo = (modifiers & GDK_SHIFT_MASK) || event->keyval == GDK_KEY_y || event->keyval == GDK_KEY_Y;
      GPtrArray *from = redo ? state->redo : state->undo;
      GPtrArray *to = redo ? state->undo : state->redo;

      if (from->len) {
         g_ptr_array_add(to, gtk_chat_serialize_entry(entry));
         char *text = g_ptr_array_steal_index(from, from->len - 1);
         gtk_chat_set_serialized_entry(entry, text);
         g_free(text);
      }

      return TRUE;
   }

   if (event->type == GDK_KEY_PRESS && (event->keyval == GDK_KEY_c || event->keyval == GDK_KEY_C) &&
       (modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && !(modifiers & GDK_MOD1_MASK)) {
      return gtk_chat_copy_selection();
   }

   if ((modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && !(modifiers & GDK_MOD1_MASK)) {
      guint8 style_code = 0;

      switch (event->keyval) {
         case GDK_KEY_u:
         case GDK_KEY_U: {
            style_code = 0x1f;
            break;
         }
         case GDK_KEY_s:
         case GDK_KEY_S: {
            style_code = 0x1e;
            break;
         }
         case GDK_KEY_m:
         case GDK_KEY_M: {
            style_code = 0x11;
            break;
         }
      }

      if (style_code) {
         gtk_chat_insert_format(entry, style_code);

         return TRUE;
      }
   }

   if ((modifiers & GDK_CONTROL_MASK) && !(modifiers & (GDK_MOD1_MASK | GDK_SHIFT_MASK))) {
      guint8 control_code = 0;

      switch (event->keyval) {
         case GDK_KEY_b:
         case GDK_KEY_B: {
            control_code = 0x02;
            break; // Bold
         }
         case GDK_KEY_k:
         case GDK_KEY_K: {
            control_code = 0x03;
            break; // Color
         }
         case GDK_KEY_i:
         case GDK_KEY_I: {
            control_code = 0x1d;
            break; // Italic
         }
         case GDK_KEY_o:
         case GDK_KEY_O: {
            control_code = 0x0f;
            break; // Reset
         }
         case GDK_KEY_u:
         case GDK_KEY_U: {
            gtk_entry_set_text(GTK_ENTRY(entry), "");

            return TRUE; // Ctrl-U clears input, matching the TUI
         }
         case GDK_KEY_r:
         case GDK_KEY_R: {
            control_code = 0x16;
            break; // Reverse
         }
      }

      if (control_code) {
         gtk_chat_insert_format(entry, control_code);

         return TRUE;
      }
   }

   if (event->keyval == GDK_KEY_Escape && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "rr-color-active"))) {
      g_object_set_data(G_OBJECT(entry), "rr-color-active", NULL);
      gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(entry), "rr-color-popover")));

      return TRUE;
   }

   if (event->keyval == GDK_KEY_Tab && (modifiers & GDK_CONTROL_MASK) && !(modifiers & (GDK_MOD1_MASK | GDK_SHIFT_MASK))) {
      if (gtk_chat_status_active()) {
         event_emit("client.server.cycle-request", NULL, "");
         return TRUE;
      }

      return FALSE;
   }

   if (event->keyval == GDK_KEY_Tab) {
      gtk_chat_do_completion(GTK_ENTRY(entry));

      return TRUE;
   }

   if (event->keyval == GDK_KEY_Page_Up) {
      GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(chat_textview));

      gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) - gtk_adjustment_get_page_increment(adj));

      return TRUE;
   }

   if (event->keyval == GDK_KEY_Page_Down) {
      GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(chat_textview));

      gtk_adjustment_set_value(adj, gtk_adjustment_get_value(adj) + gtk_adjustment_get_page_increment(adj));

      return TRUE;
   }

   return gtk_chat_history_keypress(entry, event);
}

/* Window shortcuts run before GtkWindow forwards keys to the focused entry. */
bool gtk_chat_history_keypress(GtkWidget *widget, GdkEventKey *event) {
   if (!widget || !event || event->type != GDK_KEY_PRESS) {
      return false;
   }
   bool previous = event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_KP_Up;
   bool next = event->keyval == GDK_KEY_Down || event->keyval == GDK_KEY_KP_Down;

   if ((!previous && !next) || (event->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK))) {
      return false;
   }
   GtkWidget *window = gtk_widget_get_toplevel(widget);
   GtkWidget *entry = GTK_IS_WINDOW(window) ? gtk_window_get_focus(GTK_WINDOW(window)) : NULL;

   if (!entry || !GTK_IS_ENTRY(entry) || !g_object_get_data(G_OBJECT(entry), "rr-chat-input")) {
      return false;
   }
   GPtrArray *lines;
   GtkInputHistory *history = entry_history(entry, &lines);

   if (!lines || !lines->len) {
      return FALSE;
   }

   if (previous) {
      if (history->index < 0) {
         g_free(history->draft);
         history->draft = gtk_chat_serialize_entry(entry);
         history->index = (int)lines->len - 1;
      } else if (history->index > 0) {
         history->index--;
      }
   } else {
      if (history->index < 0) {
         return TRUE;
      }

      if (++history->index >= (int)lines->len) {
         history->index = -1;
      }
   }
   const char *text = history->index < 0 ? (history->draft ? history->draft : "") : g_ptr_array_index(lines, history->index);
   gtk_chat_set_serialized_entry(entry, text);

   return TRUE;
}

/* The room VFO title operates only on VFOs mapped to the room displayed by the floating rig controls. The server's selection acknowledgement remains
 * authoritative for the active VFO. */
static char room_vfo_title_room[128];
static char room_vfo_last_active;
static char room_vfo_last_room[128];
/* The floating controls are bound to a rig room, not necessarily the currently selected notebook page (which may be Receiver Directory). */
const char *gtk_chat_controls_room(void) {
   return room_vfo_title_room[0] ? room_vfo_title_room : gtk_chat_current_room();
}

static gboolean room_vfo_title_tick(gpointer unused);

static void room_vfo_title_select(char vfo) {
   const char *room = room_vfo_title_room;

   if (!*room) {
      return;
   }

   if (!g_ascii_strcasecmp(room, "&local-sdr")) {
      rrclient_room_set_active_vfo(room, vfo);
      room_vfo_title_tick(NULL);

      return;
   }

   if (!rrclient_active_connection() || rrclient_connection_state(rrclient_selected_server()) != 1) {
      return;
   }
   char command[16];
   g_snprintf(command, sizeof(command), "!vfo %c", vfo);
   dict *request = dict_new();

   if (!request) {
      return;
   }
   dict_add(request, "msg.type", "talk");
   dict_add(request, "talk.cmd", "msg");
   dict_add(request, "talk.msg_type", "pub");
   dict_add(request, "talk.target", room);
   dict_add(request, "talk.data", command);
   ws_send_dict(NULL, rrclient_active_connection(), request, WEBSOCKET_OP_TEXT);
   dict_free(request);
}

/* Each menu entry identifies its chat tab as well as its VFO. Selecting a remote VFO therefore switches both the operating and conversation context, rather
 * than sending CAT commands to whichever tab happened to be active. */
typedef struct {
   char server[512];
   char room[128];
   char vfo;
} VfoMenuTarget;
static gboolean room_vfo_tab_has_controls(const GtkRoomTab *tab) {
   if (!tab || !tab->room[0]) {
      return FALSE;
   }
   gboolean ephemeral = !g_ascii_strncasecmp(tab->room, "#sdr-", 5) && strlen(tab->room) == 13;
   const char *vfos = rrclient_room_vfos(tab->room);

   return rrclient_media_sdr_vfo(tab->room, NULL, 0, NULL, NULL, NULL) || rrclient_room_tx_control(tab->room) ||
          (((vfos && *vfos) || rrclient_room_vfo_mask(tab->room)) && (rrclient_room_rx_tunable(tab->room) || ephemeral));
}

static uint32_t room_vfo_available_mask(const char *room) {
   uint32_t mask = rrclient_room_vfo_mask(room);

   if (!mask) {
      const char *bindings = rrclient_room_vfos(room);
      char *copy = g_strdup(bindings ? bindings : "");
      char *save = NULL;

      for (char *part = strtok_r(copy, " \t", &save); part; part = strtok_r(NULL, " \t", &save)) {
         const char *dot = strrchr(part, '.');

         if (dot && !g_ascii_strncasecmp(dot + 1, "vfo_", 4) && strlen(dot + 1) >= 5) {
            char letter = g_ascii_toupper(dot[5]);

            if (letter >= 'A' && letter <= 'Z') {
               mask |= UINT32_C(1) << (letter - 'A');
            }
         }
      }

      g_free(copy);
   }

   /* For older servers with an active VFO but no mask, still offer the currently selected control instead of presenting an empty dropdown. */
   if (!mask) {
      char active = rrclient_room_active_vfo(room);

      if (active >= 'A' && active <= 'Z') {
         mask = UINT32_C(1) << (active - 'A');
      }
   }

   return mask;
}

static void room_vfo_title_menu_activate(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   VfoMenuTarget *target = g_object_get_data(G_OBJECT(item), "rr-vfo-target");

   if (!target || !main_notebook) {
      return;
   }
   /* Resolve the page at activation time; tabs may have been closed while the menu was open, and their GtkRoomTab pointers must not be retained. */
   GtkNotebook *notebook = GTK_NOTEBOOK(main_notebook);

   for (gint i = 0, count = gtk_notebook_get_n_pages(notebook); i < count; i++) {
      GtkWidget *page = gtk_notebook_get_nth_page(notebook, i);
      GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

      if (!tab || g_strcmp0(tab->server, target->server) || g_strcmp0(tab->room, target->room)) {
         continue;
      }
      gtk_notebook_set_current_page(notebook, i);

      /* The normal page-switch handler has now selected this server and rebound the shared VFO controls to the chosen rig room. */
      if (g_strcmp0(room_vfo_title_room, target->room)) {
         gtk_chat_update_vfo_controls(tab);
      }
      room_vfo_title_select(target->vfo);

      return;
   }
}

static void room_vfo_follow_changed(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   room_vfo_follow_chat = gtk_check_menu_item_get_active(item);

   if (!room_vfo_follow_chat || !main_notebook) {
      return;
   }
   GtkNotebook *notebook = GTK_NOTEBOOK(main_notebook);
   GtkWidget *page = gtk_notebook_get_nth_page(notebook, gtk_notebook_get_current_page(notebook));
   GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

   if (room_vfo_tab_has_controls(tab)) {
      gtk_chat_update_vfo_controls(tab);
   }
}

/* Independent panels have no borrowed global radio widget references.
 * Their fixed assignments are saved independently from the current tab. */
#define EXTRA_VFO_LIMIT 32
typedef struct {
   unsigned slot;
   RRFloatPanel *panel;
   GtkWidget *body, *selector, *frequency, *mode, *width, *power, *status, *group_label;
   char *assignment, *model_signature;
   rrclient_vfo_panel_state_t state;
   bool updating, online, closing;
   int displayed_width;
   gint64 edit_until;
} ExtraVfo;
static ExtraVfo *extra_vfos[EXTRA_VFO_LIMIT];
static GArray *extra_vfo_rows;
static guint extra_vfo_timer;
static void extra_vfo_refresh(ExtraVfo *p);
static void tuning_groups_refresh(void);
static GKeyFile *tuning_groups;
#define TUNING_GROUP_DB "ui.tuning-groups.v1"

/* A single SQLite setting contains the group names, targets and member
 * assignments. Delete/rename is one database write, including absent panels. */
static GKeyFile *tuning_groups_get(void) {
   if (!tuning_groups) {
      tuning_groups = g_key_file_new();
      char *saved = rrclient_database_setting_get(TUNING_GROUP_DB);
      if (saved && *saved && !g_key_file_load_from_data(tuning_groups, saved, strlen(saved), G_KEY_FILE_NONE, NULL))
         Log(LOG_WARN, "tuning.group", "Unable to read saved tuning groups");
      g_free(saved);
   }
   return tuning_groups;
}
static bool tuning_groups_save(void) {
   gsize size = 0;
   char *saved = g_key_file_to_data(tuning_groups_get(), &size, NULL);
   bool ok = saved && rrclient_database_setting_set(TUNING_GROUP_DB, saved);
   g_free(saved);
   if (!ok) {
      Log(LOG_WARN, "tuning.group", "Unable to save tuning groups; restoring last saved assignments");
      g_clear_pointer(&tuning_groups, g_key_file_unref);
   }
   tuning_groups_refresh();
   return ok;
}
static char *tuning_group_id(const char *member) {
   if (!member || !*member) return NULL;
   GKeyFile *file = tuning_groups_get();
   char *id = g_key_file_get_string(file, "members", member, NULL);
   if (id && (!g_uuid_string_is_valid(id) || !g_key_file_has_group(file, id))) g_clear_pointer(&id, g_free);
   return id;
}
bool gtk_tuning_group_member(const char *member) {
   char *id = tuning_group_id(member);
   bool found = id != NULL;
   g_free(id);
   return found;
}
static char *tuning_group_assignment(const char *member) {
   char *id = tuning_group_id(member);
   char *assignment = id ? g_key_file_get_string(tuning_groups_get(), id, "target", NULL) : NULL;
   g_free(id);
   return assignment;
}
static void extra_vfo_member(unsigned slot, char member[64]) {
   g_snprintf(member, 64, "rig-vfo-instance-%u", slot + 1);
}
static char *extra_vfo_id(const rrclient_vfo_panel_target_t *t) {
   return g_strdup_printf("%s\n%s\n%c\n%s", t->profile, t->room, t->vfo, t->uuid);
}
static char *extra_vfo_label(const rrclient_vfo_panel_target_t *t) {
   return g_strdup_printf("%s / %s — VFO %c", t->profile[0] ? t->profile : "Local", t->room, t->vfo);
}
static bool tuning_target_state(const char *assignment, rrclient_vfo_panel_state_t *state) {
   bool found = false;
   if (assignment && *assignment) {
      const rrclient_vfo_panel_state_t *sole = NULL;
      unsigned count = 0;
      bool follow = !strcmp(assignment, "follow");
      for (guint i = 0; extra_vfo_rows && i < extra_vfo_rows->len; i++) {
         const rrclient_vfo_panel_state_t *row = &g_array_index(extra_vfo_rows, rrclient_vfo_panel_state_t, i);
         if (!row->target.room[0]) continue;
         sole = row;
         count++;
         char *id = extra_vfo_id(&row->target);
         found = follow ? row->active : !strcmp(assignment, id);
         g_free(id);
         if (found) {
            if (state) *state = *row;
            break;
         }
      }
      if (!found && follow && count == 1) {
         if (state) *state = *sole;
         found = true;
      }
   }
   return found;
}
bool gtk_tuning_group_state(const char *member, rrclient_vfo_panel_state_t *state) {
   char *assignment = tuning_group_assignment(member);
   bool found = tuning_target_state(assignment, state);
   g_free(assignment);
   return found;
}
static bool rf_tracks_group(const char *member) {
   return gtk_tuning_group_member(member) &&
      !g_key_file_has_key(tuning_groups_get(), "rf-track", member, NULL);
}
bool gtk_tuning_rf_bound(const char *member) {
   return member && *member && (gtk_tuning_group_member(member) ||
      g_key_file_has_key(tuning_groups_get(), "rf-targets", member, NULL));
}
bool gtk_tuning_rf_state(const char *member, rrclient_vfo_panel_state_t *state) {
   if (!member || !*member) return false;
   if (rf_tracks_group(member)) return gtk_tuning_group_state(member, state);
   char *assignment = g_key_file_get_string(tuning_groups_get(), "rf-targets", member, NULL);
   bool found = tuning_target_state(assignment, state);
   g_free(assignment);
   return found;
}
static bool tuning_group_set_target(const char *member, const char *assignment) {
   char *id = tuning_group_id(member);
   if (!id) return false;
   g_key_file_set_string(tuning_groups_get(), id, "target", assignment);
   g_free(id);
   return tuning_groups_save();
}
static void tuning_group_assign(const char *member, const char *id) {
   GKeyFile *file = tuning_groups_get();
   if (!id || !*id) {
      if (g_str_has_prefix(member, "rf-spectrum") && rf_tracks_group(member)) {
         rrclient_vfo_panel_state_t state;
         if (gtk_tuning_group_state(member, &state)) {
            char *target = extra_vfo_id(&state.target);
            g_key_file_set_string(file, "rf-targets", member, target);
            g_free(target);
         }
      }
      g_key_file_set_string(file, "members", member, "none");
   } else if (g_key_file_has_group(file, id)) {
      g_key_file_set_string(file, "members", member, id);
      g_key_file_remove_key(file, "rf-track", member, NULL);
      /* The first VFO establishes the group's target. An RF or AF display
       * never guesses a tuning target from a PCM cable. */
      if (!g_key_file_has_key(file, id, "target", NULL)) {
         for (unsigned i = 0; i < EXTRA_VFO_LIMIT; i++) {
            char key[64];
            extra_vfo_member(i, key);
            if (extra_vfos[i] && !strcmp(member, key)) {
               g_key_file_set_string(file, id, "target", extra_vfos[i]->assignment);
               break;
            }
         }
      }
   } else return;
   tuning_groups_save();
}
void gtk_tuning_group_remove_member(const char *member) {
   if (!member || !*member) return;
   GKeyFile *file = tuning_groups_get();
   bool changed = g_key_file_remove_key(file, "members", member, NULL);
   changed |= g_key_file_remove_key(file, "rf-targets", member, NULL);
   changed |= g_key_file_remove_key(file, "rf-track", member, NULL);
   if (changed) tuning_groups_save();
}
static void tuning_group_delete(const char *id) {
   GKeyFile *file = tuning_groups_get();
   gsize count = 0;
   char **members = g_key_file_get_keys(file, "members", &count, NULL);
   for (gsize i = 0; i < count; i++) {
      char *group = g_key_file_get_string(file, "members", members[i], NULL);
      if (!g_strcmp0(group, id)) g_key_file_set_string(file, "members", members[i], "none");
      g_free(group);
   }
   g_strfreev(members);
   rr_tuning_group_delete(file, id);
   tuning_groups_save();
}
static char *tuning_group_name_dialog(const char *title, const char *name, const char *exclude) {
   GtkWidget *dialog = gtk_dialog_new_with_buttons(title, GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_OK, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 64);
   gtk_entry_set_text(GTK_ENTRY(entry), name ? name : "");
   gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry);
   gtk_widget_show_all(dialog);
   char *result = NULL;
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
      char *value = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
      g_strstrip(value);
      bool valid = *value && g_utf8_validate(value, -1, NULL);
      gsize count = 0;
      char **ids = g_key_file_get_groups(tuning_groups_get(), &count);
      for (gsize i = 0; valid && i < count; i++) {
         if (!g_uuid_string_is_valid(ids[i]) || !g_strcmp0(ids[i], exclude)) continue;
         char *existing = g_key_file_get_string(tuning_groups_get(), ids[i], "name", NULL);
         char *a = existing ? g_utf8_casefold(existing, -1) : NULL, *b = g_utf8_casefold(value, -1);
         if (a && !strcmp(a, b)) valid = false;
         g_free(a); g_free(b); g_free(existing);
      }
      g_strfreev(ids);
      if (valid) { result = value; break; }
      g_free(value);
      GtkWidget *error = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
                                               "Enter a nonempty, unique tuning group name.");
      gtk_dialog_run(GTK_DIALOG(error));
      gtk_widget_destroy(error);
   }
   gtk_widget_destroy(dialog);
   return result;
}
static void tuning_group_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   /* Modal dialogs can re-enter the GTK loop after the popup is closed. */
   char *member = g_strdup(g_object_get_data(G_OBJECT(item), "member"));
   char *id = g_strdup(g_object_get_data(G_OBJECT(item), "group"));
   char *action = g_strdup(g_object_get_data(G_OBJECT(item), "action"));
   if (!strcmp(action, "assign")) tuning_group_assign(member, id);
   else if (!strcmp(action, "new")) {
      char *name = tuning_group_name_dialog("New tuning group", "", NULL);
      if (name) {
         char *uuid = g_uuid_string_random();
         g_key_file_set_string(tuning_groups_get(), uuid, "name", name);
         tuning_group_assign(member, uuid);
         g_free(uuid); g_free(name);
      }
   } else if (id && g_key_file_has_group(tuning_groups_get(), id)) {
      char *name = g_key_file_get_string(tuning_groups_get(), id, "name", NULL);
      if (!strcmp(action, "rename")) {
         char *next = tuning_group_name_dialog("Rename tuning group", name, id);
         if (next) {
            g_key_file_set_string(tuning_groups_get(), id, "name", next);
            tuning_groups_save();
            g_free(next);
         }
      } else if (!strcmp(action, "delete")) {
         GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                                 GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL,
                                 "Delete tuning group \"%s\"? All members will become ungrouped.", name ? name : "");
         if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) tuning_group_delete(id);
         gtk_widget_destroy(dialog);
      }
      g_free(name);
   }
   g_free(member);
   g_free(id);
   g_free(action);
}
static GtkWidget *tuning_group_item(GtkWidget *menu, const char *label, const char *member, const char *id, const char *action) {
   GtkWidget *item = gtk_menu_item_new_with_label(label);
   g_object_set_data_full(G_OBJECT(item), "member", g_strdup(member), g_free);
   g_object_set_data_full(G_OBJECT(item), "group", g_strdup(id), g_free);
   g_object_set_data_full(G_OBJECT(item), "action", g_strdup(action), g_free);
   g_signal_connect(item, "activate", G_CALLBACK(tuning_group_menu_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   return item;
}
void gtk_tuning_group_menu_append(GtkWidget *menu, const char *member) {
   if (!member || !*member) return;
   GtkWidget *root = gtk_menu_item_new_with_label("Tuning group");
   GtkWidget *sub = gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(root), sub);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), root);
   char *active = tuning_group_id(member);
   tuning_group_item(sub, active ? "No group" : "● No group", member, NULL, "assign");
   gsize count = 0;
   char **ids = g_key_file_get_groups(tuning_groups_get(), &count);
   for (gsize i = 0; i < count; i++) {
      if (!g_uuid_string_is_valid(ids[i])) continue;
      char *name = g_key_file_get_string(tuning_groups_get(), ids[i], "name", NULL);
      if (!name) continue;
      char *label = g_strdup_printf("%s%s", !g_strcmp0(active, ids[i]) ? "● " : "", name);
      tuning_group_item(sub, label, member, ids[i], "assign");
      g_free(label); g_free(name);
   }
   gtk_menu_shell_append(GTK_MENU_SHELL(sub), gtk_separator_menu_item_new());
   tuning_group_item(sub, "New group…", member, NULL, "new");
   GtkWidget *edit = gtk_menu_item_new_with_label("Edit groups");
   GtkWidget *edits = gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(edit), edits);
   gtk_menu_shell_append(GTK_MENU_SHELL(sub), edit);
   for (gsize i = 0; i < count; i++) {
      if (!g_uuid_string_is_valid(ids[i])) continue;
      char *name = g_key_file_get_string(tuning_groups_get(), ids[i], "name", NULL);
      if (!name) continue;
      GtkWidget *item = gtk_menu_item_new_with_label(name), *actions = gtk_menu_new();
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), actions);
      gtk_menu_shell_append(GTK_MENU_SHELL(edits), item);
      tuning_group_item(actions, "Rename…", member, ids[i], "rename");
      tuning_group_item(actions, "Delete…", member, ids[i], "delete");
      g_free(name);
   }
   g_strfreev(ids); g_free(active);
}
static gboolean extra_vfo_group_menu(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)widget;
   if (!event || event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY) return FALSE;
   ExtraVfo *p = user;
   char member[64];
   extra_vfo_member(p->slot, member);
   GtkWidget *menu = gtk_menu_new();
   gtk_tuning_group_menu_append(menu, member);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}
static void rf_target_activate(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *member = g_object_get_data(G_OBJECT(item), "member");
   const char *target = g_object_get_data(G_OBJECT(item), "target");
   if (!member || !target) return;
   GKeyFile *file = tuning_groups_get();
   g_key_file_set_string(file, "rf-targets", member, target);
   g_key_file_set_boolean(file, "rf-track", member, false);
   tuning_groups_save();
}
static void rf_track_toggled(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   const char *member = g_object_get_data(G_OBJECT(item), "member");
   if (!member) return;
   GKeyFile *file = tuning_groups_get();
   if (gtk_check_menu_item_get_active(item)) {
      g_key_file_remove_key(file, "rf-track", member, NULL);
   } else {
      rrclient_vfo_panel_state_t state;
      if (gtk_tuning_group_state(member, &state)) {
         char *target = extra_vfo_id(&state.target);
         g_key_file_set_string(file, "rf-targets", member, target);
         g_free(target);
      } else {
         char *target = tuning_group_assignment(member);
         if (target && *target && strcmp(target, "follow"))
            g_key_file_set_string(file, "rf-targets", member, target);
         else g_key_file_remove_key(file, "rf-targets", member, NULL);
         g_free(target);
      }
      g_key_file_set_boolean(file, "rf-track", member, false);
   }
   tuning_groups_save();
}
static void radio_title_popup(GtkWidget *menu, GtkWidget *widget) {
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), widget, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}
static gboolean rf_title_clicked(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   GtkWidget *view = user;
   const char *member = g_object_get_data(G_OBJECT(view), "rr-title-member");
   if (!event || !member || event->button != GDK_BUTTON_PRIMARY) return FALSE;
   GtkWidget *menu = gtk_menu_new();
   char *current = rf_tracks_group(member) ? tuning_group_assignment(member) :
      g_key_file_get_string(tuning_groups_get(), "rf-targets", member, NULL);
   for (guint i = 0; extra_vfo_rows && i < extra_vfo_rows->len; i++) {
      const rrclient_vfo_panel_state_t *row = &g_array_index(extra_vfo_rows, rrclient_vfo_panel_state_t, i);
      if (!row->target.room[0]) continue;
      char *id = extra_vfo_id(&row->target);
      char *name = extra_vfo_label(&row->target);
      char *label = g_strdup_printf("%s%s", !g_strcmp0(id, current) ? "● " : "", name);
      GtkWidget *item = gtk_menu_item_new_with_label(label);
      g_object_set_data_full(G_OBJECT(item), "member", g_strdup(member), g_free);
      g_object_set_data_full(G_OBJECT(item), "target", id, g_free);
      g_signal_connect(item, "activate", G_CALLBACK(rf_target_activate), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
      g_free(name);
      g_free(label);
   }
   g_free(current);
   GtkWidget *track = gtk_check_menu_item_new_with_label("Track group");
   gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(track), rf_tracks_group(member));
   gtk_widget_set_sensitive(track, gtk_tuning_group_member(member));
   g_object_set_data_full(G_OBJECT(track), "member", g_strdup(member), g_free);
   g_signal_connect(track, "toggled", G_CALLBACK(rf_track_toggled), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), track);
   gtk_tuning_group_menu_append(menu, member);
   radio_title_popup(menu, widget);
   return TRUE;
}
static gboolean extra_vfo_title_clicked(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   ExtraVfo *p = user;
   if (!event || event->button != GDK_BUTTON_PRIMARY || p->closing) return FALSE;
   GtkWidget *menu = gtk_menu_new();
   char member[64];
   extra_vfo_member(p->slot, member);
   gtk_tuning_group_menu_append(menu, member);
   radio_title_popup(menu, widget);
   return TRUE;
}
static void extra_vfo_key(unsigned slot, char key[64]) {
   g_snprintf(key, 64, "ui.vfo.instance.%u", slot + 1);
}
static bool extra_vfo_send(ExtraVfo *p, rrclient_vfo_panel_action_t action, uint64_t number, const char *value) {
   if (!p || p->closing || p->updating || !p->online || p->state.transmitting) return false;
   rrclient_vfo_panel_control_t request = {.target = p->state.target, .action = action, .number = number};
   if (value) g_strlcpy(request.value, value, sizeof(request.value));
   rr_event_message_t msg = {.name = RRCLIENT_VFO_PANEL_CONTROL, .payload = &request, .length = sizeof(request)};
   event_emit_message(&msg);
   p->edit_until = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
   return true;
}
static bool extra_vfo_tune(unsigned long hz, void *user) {
   return extra_vfo_send(user, RR_VFO_PANEL_FREQUENCY, hz, NULL);
}
static void extra_vfo_mode_changed(GtkComboBoxText *combo, gpointer user) {
   ExtraVfo *p = user;
   char *mode = gtk_combo_box_text_get_active_text(combo);
   if (mode) extra_vfo_send(p, RR_VFO_PANEL_MODE, 0, mode);
   g_free(mode);
}
static void extra_vfo_width_changed(GtkComboBoxText *combo, gpointer user) {
   ExtraVfo *p = user;
   char *width = gtk_combo_box_text_get_active_text(combo);
   if (width) extra_vfo_send(p, RR_VFO_PANEL_WIDTH, 0, width);
   g_free(width);
}
static void extra_vfo_power_apply(GtkButton *button, gpointer user) {
   (void)button;
   ExtraVfo *p = user;
   extra_vfo_send(p, RR_VFO_PANEL_POWER, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->power)), NULL);
}
static void extra_vfo_refresh(ExtraVfo *p) {
   if (!p || p->closing) return;
   p->updating = true;
   const rrclient_vfo_panel_state_t *row = NULL;
   GString *signature = g_string_new("");
   char member[64];
   extra_vfo_member(p->slot, member);
   char *group_target = tuning_group_assignment(member);
   char *group = tuning_group_id(member);
   bool grouped = group != NULL;
   char *group_name = group ? g_key_file_get_string(tuning_groups_get(), group, "name", NULL) : NULL;
   char *group_text = g_strdup_printf("Tuning group: %s", group_name ? group_name : "None");
   if (g_strcmp0(gtk_label_get_text(GTK_LABEL(p->group_label)), group_text))
      gtk_label_set_text(GTK_LABEL(p->group_label), group_text);
   g_free(group_text);
   g_free(group_name);
   g_free(group);
   const char *assignment = grouped ? (group_target ? group_target : "") : p->assignment;
   g_string_append(signature, grouped ? "group\r" : "independent\r");
   bool fixed = strcmp(assignment, "follow") != 0, found = false;
   for (guint i = 0; extra_vfo_rows && i < extra_vfo_rows->len; i++) {
      const rrclient_vfo_panel_state_t *r = &g_array_index(extra_vfo_rows, rrclient_vfo_panel_state_t, i);
      if (!r->target.room[0]) continue;
      char *id = extra_vfo_id(&r->target);
      g_string_append(signature, id);
      g_string_append_c(signature, '\r');
      if (fixed && !strcmp(id, assignment)) {
         found = true;
         row = r;
      } else if (!fixed && r->active) {
         row = r;
      }
      g_free(id);
   }
   if (fixed && !found) g_string_append(signature, assignment);
   if (g_strcmp0(p->model_signature, signature->str)) {
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(p->selector));
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->selector), "follow", "Follow active rig");
      if (grouped) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->selector), "", "Choose tuning group target");
      for (guint i = 0; extra_vfo_rows && i < extra_vfo_rows->len; i++) {
         const rrclient_vfo_panel_state_t *r = &g_array_index(extra_vfo_rows, rrclient_vfo_panel_state_t, i);
         if (!r->target.room[0]) continue;
         char *id = extra_vfo_id(&r->target), *label = extra_vfo_label(&r->target);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->selector), id, label);
         g_free(id);
         g_free(label);
      }
      if (fixed && !found && *assignment) {
         char **parts = g_strsplit(assignment, "\n", 4);
         char *offline = g_strv_length(parts) >= 3 ?
            g_strdup_printf("%s / %s — VFO %s (offline)", *parts[0] ? parts[0] : "Local", parts[1], parts[2]) : g_strdup("Assigned rig (offline)");
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->selector), assignment, offline);
         g_free(offline);
         g_strfreev(parts);
      }
      g_free(p->model_signature);
      p->model_signature = g_strdup(signature->str);
   }
   g_string_free(signature, TRUE);
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->selector), assignment);
   bool changed = row && (!p->online || strcmp(row->target.profile, p->state.target.profile) ||
                  strcmp(row->target.room, p->state.target.room) || strcmp(row->target.uuid, p->state.target.uuid) ||
                  row->target.vfo != p->state.target.vfo);
   p->online = row != NULL;
   if (row) {
      p->state = *row;
      if (changed) {
         p->edit_until = 0;
         gtk_freq_entry_set_unavailable(GTK_FREQ_ENTRY(p->frequency));
      }
      bool paint = changed || g_get_monotonic_time() >= p->edit_until;
      if (paint && !gtk_freq_entry_is_editing(GTK_FREQ_ENTRY(p->frequency))) {
         if (row->frequency && row->frequency <= ULONG_MAX) {
            if (gtk_freq_entry_get_frequency(GTK_FREQ_ENTRY(p->frequency)) != row->frequency)
               gtk_freq_entry_set_frequency(GTK_FREQ_ENTRY(p->frequency), (unsigned long)row->frequency);
         } else gtk_freq_entry_set_unavailable(GTK_FREQ_ENTRY(p->frequency));
      }
      if (paint) {
         /* Reuse the common mode list, including newly observed modes. */
         if (row->mode[0]) set_combo_box_text_active_by_string(GTK_COMBO_BOX_TEXT(p->mode), row->mode);
         else gtk_combo_box_set_active(GTK_COMBO_BOX(p->mode), -1);
         if (row->width != p->displayed_width || changed) {
            if (gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(p->width)), NULL) > 3)
               gtk_combo_box_text_remove(GTK_COMBO_BOX_TEXT(p->width), 3);
            p->displayed_width = row->width;
            if (row->width > 0) {
               char width[32];
               g_snprintf(width, sizeof(width), "%d Hz", row->width);
               gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(p->width), width);
            }
         }
         gtk_combo_box_set_active(GTK_COMBO_BOX(p->width), row->width > 0 ? 3 : -1);
         if (row->power > 0 && row->power <= 100 && !gtk_widget_has_focus(p->power))
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(p->power), row->power);
      }
      char *label = extra_vfo_label(&row->target);
      rr_floating_panel_set_title(p->panel, label);
      g_free(label);
      gtk_label_set_text(GTK_LABEL(p->status), row->transmitting ? "ON AIR — tuning locked" :
                         row->sdr ? "Receiver / RX only" : "PTT uses the primary TX controls");
   } else {
      memset(&p->state, 0, sizeof(p->state));
      gtk_freq_entry_set_unavailable(GTK_FREQ_ENTRY(p->frequency));
      gtk_combo_box_set_active(GTK_COMBO_BOX(p->mode), -1);
      gtk_combo_box_set_active(GTK_COMBO_BOX(p->width), -1);
      gtk_label_set_text(GTK_LABEL(p->status), "Assigned rig unavailable");
      rr_floating_panel_set_title(p->panel, "VFO — offline");
   }
   bool tune = row && row->tunable && !row->transmitting;
   gtk_widget_set_sensitive(p->frequency, tune);
   gtk_widget_set_sensitive(p->mode, tune);
   gtk_widget_set_sensitive(p->width, tune && !row->sdr);
   GtkWidget *power_group = gtk_widget_get_parent(p->power);
   gtk_widget_set_sensitive(power_group, row && row->tx_control && !row->transmitting);
   gtk_widget_set_visible(power_group, row && row->tx_control);
   p->updating = false;
   g_free(group_target);
}
static void extra_vfo_selected(GtkComboBox *combo, gpointer user) {
   ExtraVfo *p = user;
   if (p->updating || p->closing) return;
   const char *id = gtk_combo_box_get_active_id(combo);
   if (!id || !*id) return;
   char member[64];
   extra_vfo_member(p->slot, member);
   if (gtk_tuning_group_member(member)) {
      gtk_freq_entry_set_unavailable(GTK_FREQ_ENTRY(p->frequency));
      tuning_group_set_target(member, id);
      return;
   }
   if (!strcmp(id, p->assignment)) return;
   /* An old in-progress frequency edit may never become a command for
    * the newly selected resource. */
   gtk_freq_entry_set_unavailable(GTK_FREQ_ENTRY(p->frequency));
   g_free(p->assignment);
   p->assignment = g_strdup(id);
   char key[64];
   extra_vfo_key(p->slot, key);
   rrclient_database_setting_set(key, p->assignment);
   p->online = false;
   extra_vfo_refresh(p);
}
static void extra_vfo_destroy(ExtraVfo *p, bool forget) {
   if (!p) return;
   p->closing = true;
   extra_vfos[p->slot] = NULL;
   if (forget) {
      char key[64];
      extra_vfo_key(p->slot, key);
      rrclient_database_setting_delete(key);
      char member[64];
      extra_vfo_member(p->slot, member);
      gtk_tuning_group_remove_member(member);
   }
   rr_floating_panel_destroy(p->panel);
   g_free(p->assignment);
   g_free(p->model_signature);
   g_free(p);
}
static void extra_vfo_closed(gpointer user) {
   ExtraVfo *p = user;
   if (p) rr_floating_panel_hide(p->panel);
}
static gboolean extra_vfo_tick(gpointer unused) {
   (void)unused;
   if (!main_notebook) {
      extra_vfo_timer = 0;
      return G_SOURCE_REMOVE;
   }
   event_emit(RRCLIENT_VFO_PANELS_REQUEST, NULL, NULL);
   return G_SOURCE_CONTINUE;
}
static void extra_vfo_snapshot(const char *event, const void *data, size_t size, rrconn_t *conn, void *unused) {
   (void)event; (void)conn; (void)unused;
   if ((size && !data) || size % sizeof(rrclient_vfo_panel_state_t) ||
       size / sizeof(rrclient_vfo_panel_state_t) > RRCLIENT_VFO_PANEL_TARGET_MAX) return;
   if (!extra_vfo_rows) extra_vfo_rows = g_array_new(FALSE, FALSE, sizeof(rrclient_vfo_panel_state_t));
   g_array_set_size(extra_vfo_rows, 0);
   if (size) g_array_append_vals(extra_vfo_rows, data, size / sizeof(rrclient_vfo_panel_state_t));
   tuning_groups_refresh();
}
static bool extra_vfo_create(unsigned slot, const char *assignment) {
   if (!main_window || !GTK_IS_NOTEBOOK(main_notebook) || slot >= EXTRA_VFO_LIMIT || extra_vfos[slot]) return false;
   GtkWidget *root = gtk_bin_get_child(GTK_BIN(main_window));
   if (!GTK_IS_OVERLAY(root)) return false;
   ExtraVfo *p = g_new0(ExtraVfo, 1);
   char id[64];
   g_snprintf(id, sizeof(id), "rig-vfo-instance-%u", slot + 1);
   p->slot = slot;
   p->assignment = g_strdup(assignment && *assignment ? assignment : "follow");
   p->panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), id, "VFO");
   if (!p->panel) {
      g_free(p->assignment);
      g_free(p);
      return false;
   }
   extra_vfos[slot] = p;
   rr_floating_panel_set_auto_fit(p->panel);
   rr_floating_panel_set_closable(p->panel, TRUE);
   rr_floating_panel_set_close_callback(p->panel, extra_vfo_closed, p);
   rr_floating_panel_set_title_click(p->panel, G_CALLBACK(extra_vfo_title_clicked), p);
   rr_floating_panel_set_initial_position(p->panel, 40 + (slot % 8) * 28, 60 + (slot % 8) * 28);
   p->body = rr_floating_panel_body(p->panel);
   GtkWidget *group_hit = gtk_event_box_new();
   gtk_event_box_set_visible_window(GTK_EVENT_BOX(group_hit), FALSE);
   gtk_widget_add_events(group_hit, GDK_BUTTON_PRESS_MASK);
   p->group_label = gtk_label_new("Tuning group: None");
   gtk_widget_set_tooltip_text(p->group_label, "Right-click to assign, create or edit tuning groups");
   gtk_container_add(GTK_CONTAINER(group_hit), p->group_label);
   gtk_box_pack_start(GTK_BOX(p->body), group_hit, FALSE, FALSE, 0);
   g_signal_connect(group_hit, "button-press-event", G_CALLBACK(extra_vfo_group_menu), p);
   GtkWidget *frame = rr_floating_panel_widget(p->panel);
   gtk_widget_add_events(frame, GDK_BUTTON_PRESS_MASK);
   g_signal_connect(frame, "button-press-event", G_CALLBACK(extra_vfo_group_menu), p);
   p->selector = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(p->selector, "Choose an independent server / rig / VFO, or follow the active rig");
   gtk_box_pack_start(GTK_BOX(p->body), p->selector, FALSE, FALSE, 0);
   p->frequency = gtk_freq_entry_new(-1);
   gtk_freq_entry_set_tune_callback(GTK_FREQ_ENTRY(p->frequency), extra_vfo_tune, p);
   gtk_box_pack_start(GTK_BOX(p->body), p->frequency, FALSE, FALSE, 0);
   rr_floating_panel_set_min_width_widget(p->panel, p->frequency);
   GtkWidget *selectors = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
   p->mode = gtk_combo_box_text_new();
   gtk_modebox_populate_modes(GTK_COMBO_BOX_TEXT(p->mode));
   p->width = gtk_combo_box_text_new();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(p->width), "NARR");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(p->width), "NORM");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(p->width), "WIDE");
   gtk_box_pack_start(GTK_BOX(selectors), p->mode, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(selectors), p->width, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(p->body), selectors, FALSE, FALSE, 0);
   GtkWidget *power_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
   gtk_widget_set_no_show_all(power_group, TRUE);
   p->power = gtk_spin_button_new_with_range(1, 100, 1);
   gtk_box_pack_start(GTK_BOX(power_group), gtk_label_new("TX power %"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(power_group), p->power, FALSE, FALSE, 0);
   GtkWidget *apply = gtk_button_new_with_label("Set");
   gtk_box_pack_start(GTK_BOX(power_group), apply, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(p->body), power_group, FALSE, FALSE, 0);
   gtk_widget_show_all(power_group);
   p->status = gtk_label_new("Assigned rig unavailable");
   gtk_box_pack_start(GTK_BOX(p->body), p->status, FALSE, FALSE, 0);
   g_signal_connect(p->selector, "changed", G_CALLBACK(extra_vfo_selected), p);
   g_signal_connect(p->mode, "changed", G_CALLBACK(extra_vfo_mode_changed), p);
   g_signal_connect(p->width, "changed", G_CALLBACK(extra_vfo_width_changed), p);
   g_signal_connect(apply, "clicked", G_CALLBACK(extra_vfo_power_apply), p);
   gtk_widget_show_all(p->body);
   extra_vfo_refresh(p);
   rr_floating_panel_show(p->panel);
   if (!extra_vfo_timer) extra_vfo_timer = g_timeout_add_seconds(1, extra_vfo_tick, NULL);
   extra_vfo_tick(NULL);
   return true;
}
void gtk_vfo_instance_add(void) {
   rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .kind = RR_UTILITY_VFO_VIEW});
}
static void extra_vfo_add_menu(GtkMenuItem *item, gpointer unused) {
   (void)item; (void)unused;
   gtk_vfo_instance_add();
}
#define EXTRA_RF_LIMIT RR_AUDIO_UTILITY_MAX
typedef struct { RRFloatPanel *panel; GtkWidget *view; unsigned slot; } ExtraRf;
static ExtraRf *extra_rf[EXTRA_RF_LIMIT];
static void extra_rf_id(unsigned slot, char id[64]) { g_snprintf(id, 64, "rf-spectrum-instance-%u", slot + 1); }
static void extra_rf_destroy(ExtraRf *p, bool forget) {
   if (!p) return;
   extra_rf[p->slot] = NULL;
   if (forget) {
      char id[64], key[96];
      extra_rf_id(p->slot, id);
      g_snprintf(key, sizeof(key), "ui.%s.enabled", id);
      rrclient_database_setting_delete(key);
      gtk_tuning_group_remove_member(id);
   }
   rr_floating_panel_destroy(p->panel);
   g_free(p);
}
static void extra_rf_closed(gpointer user) {
   ExtraRf *p = user;
   if (p) rr_floating_panel_hide(p->panel);
}
static bool extra_rf_create(unsigned slot) {
   GtkWidget *root = GTK_IS_WINDOW(main_window) ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook) || slot >= EXTRA_RF_LIMIT || extra_rf[slot]) return false;
   char id[64];
   extra_rf_id(slot, id);
   ExtraRf *p = g_new0(ExtraRf, 1);
   p->slot = slot;
   p->panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), id, "RF Spectrum");
   if (!p->panel) { g_free(p); return false; }
   extra_rf[slot] = p;
   rr_floating_panel_set_default_dimensions(p->panel, 520, 250);
   rr_floating_panel_set_resizable(p->panel, TRUE);
   rr_floating_panel_set_closable(p->panel, TRUE);
   rr_floating_panel_set_close_callback(p->panel, extra_rf_closed, p);
   rr_floating_panel_set_initial_position(p->panel, 60 + (slot % 8) * 25, 90 + (slot % 8) * 25);
   p->view = rr_gtk_rf_spectrum_new_for_member(id);
   g_object_set_data_full(G_OBJECT(p->view), "rr-title-member", g_strdup(id), g_free);
   rr_floating_panel_set_title_click(p->panel, G_CALLBACK(rf_title_clicked), p->view);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(p->panel)), p->view, TRUE, TRUE, 0);
   rr_floating_panel_show(p->panel);
   return true;
}
void gtk_rf_instance_add(void) {
   rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .kind = RR_UTILITY_RF_VIEW});
}
void gtk_af_instance_add(void) {
   rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .kind = RR_UTILITY_AF_VIEW});
}
typedef struct { RRFloatPanel *panel; GtkWidget *view; unsigned slot; } ExtraAf;
static ExtraAf *extra_af[RR_AUDIO_UTILITY_MAX];
static void extra_af_id(unsigned slot, char id[64]) { g_snprintf(id, 64, "af-spectrum-instance-%u", slot + 1); }
static void extra_af_closed(gpointer user) {
   ExtraAf *p = user;
   if (p) rr_floating_panel_hide(p->panel);
}
static void extra_af_destroy(ExtraAf *p, bool forget) {
   if (!p) return;
   extra_af[p->slot] = NULL;
   if (forget) {
      char id[64];
      extra_af_id(p->slot, id);
      gtk_tuning_group_remove_member(id);
   }
   rr_floating_panel_destroy(p->panel);
   g_free(p);
}
static bool extra_af_create(unsigned slot) {
   GtkWidget *root = GTK_IS_WINDOW(main_window) ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;
   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook) || slot >= RR_AUDIO_UTILITY_MAX || extra_af[slot]) return false;
   char id[64], block[64];
   extra_af_id(slot, id);
   g_snprintf(block, sizeof(block), "proc.utility.%u", slot + 1);
   ExtraAf *p = g_new0(ExtraAf, 1);
   p->slot = slot;
   p->panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), id, "AF Waterfall");
   if (!p->panel) { g_free(p); return false; }
   extra_af[slot] = p;
   rr_floating_panel_set_default_dimensions(p->panel, 520, 250);
   rr_floating_panel_set_resizable(p->panel, TRUE);
   rr_floating_panel_set_closable(p->panel, TRUE);
   rr_floating_panel_set_close_callback(p->panel, extra_af_closed, p);
   rr_floating_panel_set_initial_position(p->panel, 65 + (slot % 8) * 24, 100 + (slot % 8) * 24);
   p->view = rr_gtk_spectrum_panel_new("", "");
   rr_gtk_spectrum_set_member(p->view, id);
   rr_gtk_spectrum_bind_af_input(p->view, block);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(p->panel)), p->view, TRUE, TRUE, 0);
   rr_floating_panel_show(p->panel);
   return true;
}
void gtk_radio_widget_present(unsigned slot, char kind) {
   if (!slot || slot > RR_AUDIO_UTILITY_MAX) return;
   unsigned i = slot - 1;
   if (kind == RR_UTILITY_VFO_VIEW && extra_vfos[i]) rr_floating_panel_present(extra_vfos[i]->panel);
   if (kind == RR_UTILITY_RF_VIEW && extra_rf[i]) rr_floating_panel_present(extra_rf[i]->panel);
   if (kind == RR_UTILITY_AF_VIEW && extra_af[i]) rr_floating_panel_present(extra_af[i]->panel);
}
/* Only authoritative core graph snapshots instantiate panels. A saved UI
 * geometry record cannot resurrect a deleted block or invent a signal path. */
static void radio_widgets_graph(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_audio_graph_snapshot_t)) return;
   const rr_audio_graph_snapshot_t *graph = message->payload;
   if (graph->node_count > RR_AUDIO_GRAPH_MAX_NODES) return;
   for (unsigned n = 0; n < graph->node_count; n++) {
      const rr_ag_view_node_t *node = &graph->nodes[n];
      unsigned slot = 0;
      char tail = 0;
      if (sscanf(node->id, "proc.utility.%u%c", &slot, &tail) != 1 || !slot || slot > RR_AUDIO_UTILITY_MAX ||
          node->type != RR_AG_SINK) continue;
      unsigned i = slot - 1;
      if (!strcmp(node->rig, "VFO") && !extra_vfos[i]) {
         char key[64];
         extra_vfo_key(i, key);
         char *assignment = rrclient_database_setting_get(key);
         extra_vfo_create(i, assignment ? assignment : "follow");
         g_free(assignment);
      } else if (!strcmp(node->rig, "RF Waterfall") && !extra_rf[i]) extra_rf_create(i);
      else if (!strcmp(node->rig, "AF Waterfall") && !extra_af[i]) extra_af_create(i);
   }
}
static void radio_widgets_changed(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_audio_utility_request_t)) return;
   const rr_audio_utility_request_t *request = message->payload;
   if (request->action == 'D' && request->slot && request->slot <= RR_AUDIO_UTILITY_MAX) {
      unsigned i = request->slot - 1;
      extra_vfo_destroy(extra_vfos[i], true);
      extra_rf_destroy(extra_rf[i], true);
      extra_af_destroy(extra_af[i], true);
   }
   if (request->action == 'A' || request->action == 'B' || request->action == 'D')
      event_emit_message(&(rr_event_message_t){.name = RRCLIENT_AUDIO_SNAPSHOT_REQUEST});
}
static bool tuning_default_add(GKeyFile *file, const char *member, const char *group) {
   if (g_key_file_has_key(file, "members", member, NULL) ||
       g_key_file_has_key(file, "rf-targets", member, NULL)) return false;
   g_key_file_set_string(file, "members", member, group);
   return true;
}
static void tuning_default_group(void) {
   const rrclient_vfo_panel_state_t *only = NULL;
   unsigned controllers = 0;
   ExtraVfo *controller = NULL;
   for (unsigned i = 0; i < EXTRA_VFO_LIMIT; i++) {
      if (extra_vfos[i]) {
         controllers++;
         controller = extra_vfos[i];
      }
   }
   if (controllers > 1 || (controllers && room_vfo_panel &&
       gtk_widget_get_visible(rr_floating_panel_widget(room_vfo_panel)))) return;
   for (guint i = 0; extra_vfo_rows && i < extra_vfo_rows->len; i++) {
      const rrclient_vfo_panel_state_t *row = &g_array_index(extra_vfo_rows, rrclient_vfo_panel_state_t, i);
      if (!row->target.room[0]) continue;
      if (only) {
         only = NULL;
         break;
      }
      only = row;
   }
   /* With one controller, follow its selection; with just one available
    * receiver, the same automatic group also works before a panel opens. */
   if (!only && !controller && !room_vfo_panel) return;
   GKeyFile *file = tuning_groups_get();
   char member[64];
   char *group = NULL;
   if (controller) {
      extra_vfo_member(controller->slot, member);
      group = tuning_group_id(member);
      if (!group && g_key_file_has_key(file, "members", member, NULL)) return;
   }
   if (!group) group = g_strdup("00000000-0000-4000-8000-000000000001");
   bool changed = false;
   if (controller) {
      extra_vfo_member(controller->slot, member);
      changed |= tuning_default_add(file, member, group);
   }
   for (unsigned i = 0; i < EXTRA_RF_LIMIT; i++) {
      if (!extra_rf[i]) continue;
      extra_rf_id(i, member);
      changed |= tuning_default_add(file, member, group);
   }
   for (unsigned i = 0; i < RR_AUDIO_UTILITY_MAX; i++) {
      if (!extra_af[i]) continue;
      extra_af_id(i, member);
      changed |= tuning_default_add(file, member, group);
   }
   if (room_rf_strip) changed |= tuning_default_add(file, "rf-spectrum", group);
   if (changed) {
      if (!g_key_file_has_group(file, group)) {
         g_key_file_set_string(file, group, "name", "Default tuning group");
         g_key_file_set_string(file, group, "target", controller ? controller->assignment : "follow");
      }
      /* Save once; tuning_groups_save refreshes synchronously. */
      tuning_groups_save();
   }
   g_free(group);
}
static void tuning_groups_refresh(void) {
   static bool assigning_defaults;
   if (!assigning_defaults) {
      assigning_defaults = true;
      tuning_default_group();
      assigning_defaults = false;
   }
   for (unsigned i = 0; i < EXTRA_VFO_LIMIT; i++) extra_vfo_refresh(extra_vfos[i]);
   for (unsigned i = 0; i < EXTRA_RF_LIMIT; i++) {
      if (extra_rf[i]) rr_gtk_spectrum_refresh_group(extra_rf[i]->view);
   }
   if (room_rf_strip) rr_gtk_spectrum_refresh_group(room_rf_strip);
}
void gtk_vfo_instances_shutdown(void) {
   if (extra_vfo_timer) {
      g_source_remove(extra_vfo_timer);
      extra_vfo_timer = 0;
   }
   for (unsigned i = 0; i < EXTRA_VFO_LIMIT; i++) extra_vfo_destroy(extra_vfos[i], false);
   for (unsigned i = 0; i < EXTRA_RF_LIMIT; i++) extra_rf_destroy(extra_rf[i], false);
   for (unsigned i = 0; i < RR_AUDIO_UTILITY_MAX; i++) extra_af_destroy(extra_af[i], false);
   g_clear_pointer(&extra_vfo_rows, g_array_unref);
   g_clear_pointer(&tuning_groups, g_key_file_unref);
}
/* Return true for radio hotkeys focused within an independent panel so
 * none can fall through to a different rig's singleton controls. */
bool gtk_vfo_instance_hotkey(const char *action, GtkWidget *focus) {
   if (!focus || !action) return false;
   for (unsigned i = 0; i < EXTRA_VFO_LIMIT; i++) {
      ExtraVfo *p = extra_vfos[i];
      if (!p || (focus != p->body && !gtk_widget_is_ancestor(focus, p->body))) continue;
      if (!strcmp(action, "radio.frequency")) {
         if (gtk_widget_get_sensitive(p->frequency))
            gtk_freq_entry_focus_digit(GTK_FREQ_ENTRY(p->frequency), gtk_freq_entry_num_digits(GTK_FREQ_ENTRY(p->frequency)) - 1);
      } else if (!strcmp(action, "radio.mode") || !strcmp(action, "radio.width")) {
         GtkWidget *combo = !strcmp(action, "radio.mode") ? p->mode : p->width;
         if (gtk_widget_get_sensitive(combo)) {
            gtk_widget_grab_focus(combo);
            gtk_combo_box_popup(GTK_COMBO_BOX(combo));
         }
      } else if (!strcmp(action, "radio.power")) {
         if (gtk_widget_is_sensitive(p->power)) gtk_widget_grab_focus(p->power);
      } else if (!strcmp(action, "radio.ptt") || !strcmp(action, "radio.rx_codec") || !strcmp(action, "radio.tx_codec") || !strcmp(action, "radio.rf_gain")) {
         Log(LOG_INFO, "vfo.panel", "Use primary radio/audio controls for %s; independent TX/audio ownership is not assigned", action);
      } else return false;
      return true;
   }
   return false;
}

static gboolean room_vfo_title_clicked(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;

   if (!event || event->type != GDK_BUTTON_RELEASE || event->button != GDK_BUTTON_PRIMARY || !main_notebook) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   GtkNotebook *notebook = GTK_NOTEBOOK(main_notebook);
   for (gint page_idx = 0, count = gtk_notebook_get_n_pages(notebook); page_idx < count; page_idx++) {
      GtkWidget *page = gtk_notebook_get_nth_page(notebook, page_idx);
      GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

      if (!room_vfo_tab_has_controls(tab)) {
         continue;
      }
      uint32_t mask = room_vfo_available_mask(tab->room);
      char active = rrclient_room_active_vfo(tab->room);

      for (unsigned i = 0; i < 26; i++) {
         if (!(mask & (UINT32_C(1) << i))) {
            continue;
         }
         char vfo = (char)('A' + i);
         gboolean selected = !g_strcmp0(room_vfo_title_room, tab->room) && vfo == active;
         const char *uuid = rrclient_media_vfo_uuid(tab->room, vfo);
         const dict *freq_property = uuid ? rrclient_object_property(uuid, "frequency") : NULL;
         const dict *mode_property = uuid ? rrclient_object_property(uuid, "mode") : NULL;
         long freq =
            freq_property && dict_get_bool((dict *)freq_property, "property.known", false) ? dict_get_long((dict *)freq_property, "property.value", 0) : 0;
         const char *mode =
            mode_property && dict_get_bool((dict *)mode_property, "property.known", false) ? dict_get((dict *)mode_property, "property.value", "---") : "---";
         char local_mode[16] = {0};

         if (!g_ascii_strcasecmp(tab->room, "&local-sdr")) {
            rr_local_bridge_ui_state_t local = {0};

            if (rrclient_local_bridge_ui_state_vfo(vfo, &local)) {
               freq = (long)local.frequency_hz;
               g_strlcpy(local_mode, local.mode, sizeof(local_mode));
               mode = local_mode;
            }
         }
         gchar *label = freq > 0 ? g_strdup_printf("%s%s / %s — VFO %c — %ld.%03ld kHz — %s", selected ? "● " : "", tab->server[0] ? tab->server : "Local",
                                                   tab->room, vfo, freq / 1000, freq % 1000, mode ? mode : "---")
                                 : g_strdup_printf("%s%s / %s — VFO %c", selected ? "● " : "", tab->server[0] ? tab->server : "Local", tab->room, vfo);
         GtkWidget *entry = gtk_menu_item_new_with_label(label);
         g_free(label);
         VfoMenuTarget *target = g_new0(VfoMenuTarget, 1);
         g_strlcpy(target->server, tab->server, sizeof(target->server));
         g_strlcpy(target->room, tab->room, sizeof(target->room));
         target->vfo = vfo;
         g_object_set_data_full(G_OBJECT(entry), "rr-vfo-target", target, g_free);
         g_signal_connect(entry, "activate", G_CALLBACK(room_vfo_title_menu_activate), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
      }
   }

   GtkWidget *add = gtk_menu_item_new_with_label("Add VFO widget");
   g_signal_connect(add, "activate", G_CALLBACK(extra_vfo_add_menu), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
   GtkWidget *separator = gtk_separator_menu_item_new();
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), separator);
   GtkWidget *follow = gtk_check_menu_item_new_with_label("Follow chat room");
   gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(follow), room_vfo_follow_chat);
   g_signal_connect(follow, "toggled", G_CALLBACK(room_vfo_follow_changed), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), follow);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   GdkWindow *window = gtk_widget_get_window(widget);

   if (window) {
      GdkRectangle at = {(int)event->x, (int)event->y, 1, 1};
      gtk_menu_popup_at_rect(GTK_MENU(menu), window, &at, GDK_GRAVITY_SOUTH, GDK_GRAVITY_NORTH, NULL);
   } else {
      gtk_menu_popup_at_widget(GTK_MENU(menu), widget, GDK_GRAVITY_SOUTH, GDK_GRAVITY_NORTH, NULL);
   }

   return TRUE;
}

/* One in-client overlay panel follows the selected rig; it is not a toplevel window and cannot be docked into an individual chat tab. */
/* Reflect server-acknowledged VFO selection in the title, including changes initiated outside this popup. */
static gboolean room_vfo_title_tick(gpointer unused) {
   (void)unused;

   if (!main_notebook) {
      return G_SOURCE_REMOVE;
   }

   if (!room_vfo_panel || !room_vfo_title_room[0]) {
      return G_SOURCE_CONTINUE;
   }
   char active = rrclient_room_active_vfo(room_vfo_title_room);
   bool switched = room_vfo_last_active != active || g_strcmp0(room_vfo_last_room, room_vfo_title_room);
   if (switched) {
      room_vfo_last_active = active;
      g_strlcpy(room_vfo_last_room, room_vfo_title_room, sizeof(room_vfo_last_room));
      /* A VFO switch must not inherit an edit-in-progress delay from the
       * previous VFO's mode/width control. */
      modebox_vfo_switched();
      if (g_ascii_strcasecmp(room_vfo_title_room, "&local-sdr")) {
         vfo_update_ui();
      }
   }
   rr_local_bridge_ui_state_t local = {0};
   bool local_room = !g_ascii_strcasecmp(room_vfo_title_room, "&local-sdr");
   bool online = local_room && rrclient_local_bridge_ui_state_vfo(active, &local);
   char *title = local_room
                    ? g_strdup_printf("local.sdr.%c — %s", active >= 'A' && active <= 'Z' ? active : '?',
                                      online ? (local.receiver_name[0] ? local.receiver_name : "Connected") : "Offline")
                    : g_strdup_printf("%s — VFO %c", room_vfo_title_room, active >= 'A' && active <= 'Z' ? active : '?');
   rr_floating_panel_set_title(room_vfo_panel, title);
   g_free(title);

   if (local_room && freq_entry) {
      GtkFreqEntry *fe = GTK_FREQ_ENTRY(freq_entry);
      if (switched || !online) gtk_freq_entry_set_unavailable(fe);
      gtk_widget_set_sensitive(freq_entry, online);
      if (online && local.frequency_hz && !gtk_freq_entry_is_editing(fe) &&
          gtk_freq_entry_get_frequency(fe) != (unsigned long)local.frequency_hz)
         gtk_freq_entry_set_frequency(fe, (unsigned long)local.frequency_hz);
      modebox_update_state(local.mode, 0);
   } else if (freq_entry) {
      gtk_widget_set_sensitive(freq_entry, TRUE);
   }

   return G_SOURCE_CONTINUE;
}

/* The core posts client.vfo.changed on the GTK domain immediately after
 * acknowledging selection; refresh without waiting for the title timer. */
static void room_vfo_selection_event(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   room_vfo_title_tick(NULL);
}

/* AF is a single, graph-wide floating tool, not one copy per chat tab. The widget owns its listener and GTK event tokens for its lifetime. */
/* The same RF panel hosts local bridges and subscribed remote RF channels. */
static void room_rf_panel_refresh(void) {
   gboolean available = FALSE;

   for (char vfo = 'A'; vfo <= 'Z'; vfo++) {
      rr_local_bridge_ui_state_t candidate = {0};

      if (rrclient_local_bridge_ui_state_vfo(vfo, &candidate) && candidate.waterfall) {
         available = TRUE;
         break;
      }
   }

   rr_remote_rf_source_t remote[RR_REMOTE_RF_SOURCES_MAX] = {0};
   size_t remote_count = rrclient_media_remote_rf_snapshot(remote, G_N_ELEMENTS(remote));
   gboolean remote_available = FALSE;

   for (size_t i = 0; i < remote_count && i < G_N_ELEMENTS(remote); i++) {
      if (remote[i].joined) {
         remote_available = TRUE;
         break;
      }
   }

   if (!available && !remote_available) {
      if (room_rf_panel) {
         rr_floating_panel_hide(room_rf_panel);
      }

      return;
   }

   if (!room_rf_panel) {
      GtkWidget *root = gtk_bin_get_child(GTK_BIN(main_window));

      if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
         return;
      }
      room_rf_panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "rf-spectrum", "RF Spectrum");

      if (!room_rf_panel) {
         return;
      }
      /* A saved RF panel from a larger monitor can otherwise cover the
       * entire workspace and leave its drag header out of reach. */
      rr_floating_panel_cap_restored_size(room_rf_panel, 80);
      rr_floating_panel_set_default_dimensions(room_rf_panel, 680, 320);
      rr_floating_panel_set_resizable(room_rf_panel, TRUE);
      rr_floating_panel_set_minimizable(room_rf_panel, TRUE);
      rr_floating_panel_set_closable(room_rf_panel, FALSE);
      room_rf_strip = rr_gtk_rf_spectrum_new();
      rr_gtk_spectrum_set_member(room_rf_strip, "rf-spectrum");
      g_object_set_data_full(G_OBJECT(room_rf_strip), "rr-title-member", g_strdup("rf-spectrum"), g_free);
      rr_floating_panel_set_title_click(room_rf_panel, G_CALLBACK(rf_title_clicked), room_rf_strip);
      g_object_add_weak_pointer(G_OBJECT(room_rf_strip), (gpointer *)&room_rf_strip);
      /* The spectrum grows with its floating panel; 420x190 is a default,
       * not a permanent minimum that blocks user resizing. */
      gtk_widget_set_size_request(room_rf_strip, 180, 100);
      gtk_widget_set_hexpand(room_rf_strip, TRUE);
      gtk_widget_set_vexpand(room_rf_strip, TRUE);
      gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(room_rf_panel)), room_rf_strip, TRUE, TRUE, 0);
   }
   char *title = g_strdup(available && remote_available ? "RF Spectrum — Local and Remote Receivers"
                          : remote_available            ? "RF Spectrum — Remote Receivers"
                                                        : "RF Spectrum — Local Receivers");
   rr_floating_panel_set_title(room_rf_panel, title);
   g_free(title);

   /* State reports may be frequent; do not continually raise this panel above other utilities merely because a receiver sent an update. */
   if (!rr_floating_panel_is_minimized(room_rf_panel) && !gtk_widget_get_visible(rr_floating_panel_widget(room_rf_panel))) {
      rr_floating_panel_show(room_rf_panel);
   }
}

static void room_vfo_show(const char *name) {
   if (!room_vfo_panel) {
      GtkWidget *root = gtk_bin_get_child(GTK_BIN(main_window));

      if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
         return;
      }
      room_vfo_panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "rig-vfo", "VFO");

      if (!room_vfo_panel) {
         return;
      }
      /* Only the VFO panel loses outer padding; frequency entry geometry
       * and all other floating panels retain their existing CSS. */
      GtkWidget *vfo_frame = rr_floating_panel_widget(room_vfo_panel);
      gtk_style_context_add_class(gtk_widget_get_style_context(vfo_frame), "rr-vfo-compact-panel");
      GtkCssProvider *vfo_padding = gtk_css_provider_new();
      gtk_css_provider_load_from_data(vfo_padding, ".rr-floating-panel.rr-vfo-compact-panel { padding: 3px; }", -1, NULL);
      gtk_style_context_add_provider(gtk_widget_get_style_context(vfo_frame), GTK_STYLE_PROVIDER(vfo_padding), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
      g_object_unref(vfo_padding);
      rr_floating_panel_set_closable(room_vfo_panel, FALSE);
      /* VFO is a compact control palette, not a resizable canvas.
       * Ignore saved floating dimensions; only its position and zoom persist. */
      rr_floating_panel_set_content_sized(room_vfo_panel);
      rr_floating_panel_set_title_click(room_vfo_panel, G_CALLBACK(room_vfo_title_clicked), NULL);
      room_vfo_box = create_vfo_box();
      rr_floating_panel_set_min_width_widget(room_vfo_panel, freq_entry);
      g_object_add_weak_pointer(G_OBJECT(room_vfo_box), (gpointer *)&room_vfo_box);
      gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(room_vfo_panel)), room_vfo_box, FALSE, FALSE, 0);
   }
   g_strlcpy(room_vfo_title_room, name ? name : "", sizeof(room_vfo_title_room));

   char active = rrclient_room_active_vfo(room_vfo_title_room);
   char *title = name && !g_ascii_strcasecmp(name, "&local-sdr")
                    ? g_strdup_printf("&local-sdr — local.sdr.%c", active >= 'A' && active <= 'Z' ? active : '?')
                    : g_strdup_printf("%s — VFO %c", name && *name ? name : "Rig", active >= 'A' && active <= 'Z' ? active : '?');
   rr_floating_panel_set_title(room_vfo_panel, title);
   g_free(title);
   vfo_controls_set_local_sdr(name && !g_ascii_strcasecmp(name, "&local-sdr"));
   /* Content sizing always follows the actual visible VFO controls. */
   rr_floating_panel_show(room_vfo_panel);
   room_rf_panel_refresh();
}

// A single control box follows the selected rig room.  The site lobby and
// query tabs never own radio widgets; creating one per rig would overwrite
// the GTK module's shared frequency/PTT widget pointers.
static void gtk_chat_update_vfo_controls(GtkRoomTab *tab) {
   gboolean has_vfos = room_vfo_tab_has_controls(tab);

   if (!has_vfos) {
      /* An ordinary chat tab changes conversation focus, not the current operating resource. Keep the VFO panel visible while chatting. */
      return;
   }
   room_vfo_show(tab->room);
   vfo_controls_set_rx_only(!rrclient_room_tx_control(tab->room));

   if (!g_ascii_strcasecmp(tab->room, "&local-sdr")) {
      room_vfo_title_tick(NULL);
   } else {
      vfo_update_ui();
   }
}

/* The VFO is shared by rig tabs, not owned by a particular chat page. Reconcile it after PART, tab removal and room capability changes. */
static void room_vfo_reconcile(const char *changed_room) {
   if (!main_notebook) {
      return;
   }
   GtkNotebook *notebook = GTK_NOTEBOOK(main_notebook);
   GtkRoomTab *current = NULL, *bound = NULL, *fallback = NULL;
   gint selected = gtk_notebook_get_current_page(notebook);

   for (gint i = 0, n = gtk_notebook_get_n_pages(notebook); i < n; ++i) {
      GtkWidget *page = gtk_notebook_get_nth_page(notebook, i);
      GtkRoomTab *tab = page ? g_object_get_data(G_OBJECT(page), "rr-room-tab") : NULL;

      if (!room_vfo_tab_has_controls(tab)) {
         continue;
      }

      if (!fallback) {
         fallback = tab;
      }

      if (i == selected) {
         current = tab;
      }

      if (room_vfo_title_room[0] && !g_strcmp0(tab->room, room_vfo_title_room)) {
         bound = tab;
      }
   }

   if (!fallback) {
      /* Ordinary chat/status tabs cannot keep an orphaned operating panel alive after the final rig tab closes. Preserve panel layout for the next rig rather
       * than destroying its saved geometry. */
      if (room_vfo_panel) {
         rr_floating_panel_hide(room_vfo_panel);
      }
      room_vfo_title_room[0] = '\0';

      return;
   }

   GtkRoomTab *target = room_vfo_follow_chat && current ? current : bound;

   if (!target) {
      target = current ? current : fallback;
   }

   if (!room_vfo_panel || !bound || g_strcmp0(room_vfo_title_room, target->room) || (changed_room && !g_strcmp0(changed_room, target->room))) {
      gtk_chat_update_vfo_controls(target);
   }
}

void gtk_chat_room_vfos_changed(const char *room) {
   userlist_room_vfos_changed(room);
   room_vfo_reconcile(room);
}

/* Chat is a wrapped viewport: no replay line may pan its left edge away. */
static void chat_horizontal_keep_left(GtkAdjustment *adjustment, gpointer unused) {
   (void)unused;
   double left = gtk_adjustment_get_lower(adjustment);

   if (gtk_adjustment_get_value(adjustment) != left) {
      gtk_adjustment_set_value(adjustment, left);
   }
}

/* GtkTextView can report a content-driven natural width before its initial allocation, even with GTK_WRAP_CHAR. A long replay line then widens the GtkNotebook
 * page and both ends of the room layout are clipped. This subclass provides a narrow width requisition while still allowing GTK to allocate the full viewport
 * and wrap its text normally. No resize feedback callbacks and no modification to the displayed chat data. */
typedef struct {
   GtkTextView parent;
} RRWrappingChatView;
typedef struct {
   GtkTextViewClass parent;
} RRWrappingChatViewClass;
G_DEFINE_TYPE(RRWrappingChatView, rr_wrapping_chat_view, GTK_TYPE_TEXT_VIEW)
static void rr_wrapping_chat_view_preferred_width(GtkWidget *widget, gint *minimum, gint *natural) {
   (void)widget;
   *minimum = 1;
   *natural = 1;
}

static void rr_wrapping_chat_view_class_init(RRWrappingChatViewClass *klass) {
   GTK_WIDGET_CLASS(klass)->get_preferred_width = rr_wrapping_chat_view_preferred_width;
}

static void rr_wrapping_chat_view_init(RRWrappingChatView *self) {
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(self), GTK_WRAP_CHAR);
}

static GtkWidget *create_chat_box_for_room(bool is_rig, const char *room, bool is_query) {
   GtkWidget *chat_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   /* A replay line must never establish the notebook page minimum width. */
   gtk_widget_set_size_request(chat_box, 1, -1);

   if (!chat_box) {
      // XXX: throw OOM warning

      return NULL;
   }

   if (!room || !*room) {
      GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      gtk_box_pack_start(GTK_BOX(tools), rr_connect_button_new(), FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(rr_main_toolbar), tools, FALSE, FALSE, 0);
   }
   (void)is_rig; /* Historical hint is not room-type authority. */

   GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
   /* The workspace can shrink vertically when bottom/top docks grow.
    * Never give the transcript a hard 200px minimum: that makes GtkBox
    * allocate the entry and Send button outside the visible center pane.
    * Scrolling, rather than the page height, owns chat history overflow. */
   gtk_widget_set_size_request(scrolled, -1, 1);
   gtk_widget_set_vexpand(scrolled, TRUE);
   gtk_widget_set_valign(scrolled, GTK_ALIGN_FILL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   /* Text wraps at the viewport allocation, not at the text view's natural width. Keep a small usable chat minimum while the roster grows. */
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scrolled), 160);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scrolled), FALSE);
   g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled)), "value-changed", G_CALLBACK(chat_horizontal_keep_left), NULL);

   // Chat view. Font (monospace) comes from the #chat-view CSS rule in [gtk-css]
   chat_textview = g_object_new(rr_wrapping_chat_view_get_type(), NULL);
   gtk_widget_set_name(chat_textview, "chat-view");
   gtk_widget_add_events(chat_textview, GDK_POINTER_MOTION_MASK);
   g_signal_connect(chat_textview, "key-press-event", G_CALLBACK(gtk_chat_view_keypress), NULL);
   g_signal_connect(chat_textview, "copy-clipboard", G_CALLBACK(gtk_chat_view_copy), NULL);
   text_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_textview));
   g_object_set_data(G_OBJECT(chat_textview), "rr-follow-bottom", GINT_TO_POINTER(1));
   gtk_widget_add_events(scrolled, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
   g_signal_connect(scrolled, "scroll-event", G_CALLBACK(gtk_chat_follow_scroll), chat_textview);
   /* TextView can consume wheel events before they reach the scroller. */
   gtk_widget_add_events(chat_textview, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
   g_signal_connect(chat_textview, "scroll-event", G_CALLBACK(gtk_chat_follow_scroll), chat_textview);
   GtkWidget *scrollbar = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scrolled));
   g_signal_connect(scrollbar, "button-release-event", G_CALLBACK(gtk_chat_follow_scrollbar_release), chat_textview);
   g_signal_connect(chat_textview, "key-release-event", G_CALLBACK(gtk_chat_follow_key_release), chat_textview);
   g_object_set_data_full(G_OBJECT(chat_textview), "rr-server-name", room ? g_strdup(gtk_chat_profile()) : NULL, g_free);
   gtk_chat_links_attach(chat_textview);
   gtk_text_view_set_editable(GTK_TEXT_VIEW(chat_textview), FALSE);
   gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(chat_textview), FALSE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_textview), GTK_WRAP_CHAR);
   /* The size request is a minimum, not an allocation: GTK still fills the scrolled viewport and wraps text there. Never derive this from text. */
   gtk_widget_set_size_request(chat_textview, 1, -1);
   gtk_widget_set_hexpand(chat_textview, TRUE);
   gtk_widget_set_halign(chat_textview, GTK_ALIGN_FILL);
   gtk_container_add(GTK_CONTAINER(scrolled), chat_textview);

   /* A small microphone button floats in the transcript's top-right corner. */
   if (room && *room && !is_query &&
       rr_room_voice_eligible(room, rrclient_room_has_vfos(room))) {
      GtkWidget *overlay = gtk_overlay_new();
      gtk_container_add(GTK_CONTAINER(overlay), scrolled);
      GtkWidget *mute = gtk_button_new();
      gtk_widget_set_halign(mute, GTK_ALIGN_END);
      gtk_widget_set_valign(mute, GTK_ALIGN_START);
      gtk_widget_set_margin_top(mute, 5);
      gtk_widget_set_margin_end(mute, 18);
      g_object_set_data_full(G_OBJECT(mute), "rr-voice-room", g_strdup(room), g_free);
      gtk_overlay_add_overlay(GTK_OVERLAY(overlay), mute);
      g_signal_connect(mute, "clicked", G_CALLBACK(gtk_chat_voice_clicked), NULL);
      gtk_chat_voice_refresh(mute);
      guint timer = g_timeout_add(400, gtk_chat_voice_tick, mute);
      g_signal_connect(mute, "destroy", G_CALLBACK(gtk_chat_voice_timer_stop),
                       GUINT_TO_POINTER(timer));
      scrolled = overlay;
   }

   /* Every room owns its detachable roster, including authoritative rooms on different servers. Private query tabs stay chat-only. */
   if ((is_rig || (!is_query && room && *room)) && !(room && !g_ascii_strcasecmp(room, "&local-sdr"))) {
      GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
      gtk_box_pack_start(GTK_BOX(chat_box), paned, TRUE, TRUE, 0);
      /* Both children must be shrinkable: otherwise the chat view's preferred width clamps the handle and prevents the roster from expanding again. */
      gtk_paned_pack1(GTK_PANED(paned), scrolled, TRUE, TRUE);

      userlist_dock_room_into(GTK_PANED(paned), room);
   } else {
      gtk_box_pack_start(GTK_BOX(chat_box), scrolled, TRUE, TRUE, 0);
   }

   // Chat INPUT
   chat_entry = gtk_entry_new();
   g_object_set_data(G_OBJECT(chat_entry), "rr-chat-input", GINT_TO_POINTER(1));
   g_object_set_data_full(G_OBJECT(chat_entry), "rr-room-name", g_strdup(room ? room : ""), g_free);
   g_object_set_data(G_OBJECT(chat_textview), "rr-chat-entry", chat_entry);
   GtkWidget *color_popover = gtk_popover_new(chat_entry);
   gtk_popover_set_position(GTK_POPOVER(color_popover), GTK_POS_TOP);
   gtk_popover_set_modal(GTK_POPOVER(color_popover), FALSE);
   g_object_set_data(G_OBJECT(chat_entry), "rr-color-popover", color_popover);
   g_signal_connect(chat_entry, "changed", G_CALLBACK(gtk_chat_entry_changed), NULL);
   g_signal_connect(chat_entry, "paste-clipboard", G_CALLBACK(gtk_chat_entry_paste), NULL);
   g_signal_connect(chat_entry, "copy-clipboard", G_CALLBACK(gtk_chat_entry_copy), NULL);
   // Explicitly span the full width of the box; with fill=FALSE packing an
   // entry can end up right-aligned once other widgets (vfo box) are packed
   // around it.
   gtk_widget_set_halign(chat_entry, GTK_ALIGN_FILL);
   gtk_widget_set_hexpand(chat_entry, TRUE);
   // expand must be FALSE vertically, otherwise the box splits extra space
   // between the entry and the chat view, leaving a gap below the entry
   gtk_box_pack_start(GTK_BOX(chat_box), chat_entry, FALSE, FALSE, 0);
   g_signal_connect(chat_entry, "activate", G_CALLBACK(on_send_button_clicked), chat_entry);
   g_signal_connect(chat_entry, "key-press-event", G_CALLBACK(on_chat_entry_keypress), NULL);
   /* GtkEntry handles Return/space itself, so register the global shortcut handler directly on each chat input as well as the main window. */
   gui_hotkey_register(chat_entry);

   // SEND the command/message
   GtkWidget *button = gtk_button_new_with_label("Send");
   /* The status send button includes the selected server name; truncate its display rather than letting a long name expand the entire notebook. */
   GtkWidget *send_label = gtk_bin_get_child(GTK_BIN(button));

   if (GTK_IS_LABEL(send_label)) {
      gtk_label_set_ellipsize(GTK_LABEL(send_label), PANGO_ELLIPSIZE_END);
      gtk_label_set_max_width_chars(GTK_LABEL(send_label), 32);
   }
   gtk_box_pack_start(GTK_BOX(chat_box), button, FALSE, FALSE, 0);
   g_signal_connect(button, "clicked", G_CALLBACK(on_send_button_clicked), chat_entry);

   if (!room || !*room) {
      status_send_button = button;
      gtk_chat_server_selected(NULL, NULL, NULL, NULL);
   }

   return chat_box;
}

GtkWidget *create_chat_box(void) {
   return create_chat_box_for_room(true, ws_authoritative_room(), false);
}

static void gtk_chat_select_existing_tab(GtkRoomTab *tab) {
   gint page = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), tab->page);

   /* Incoming chat ensures the tab exists on every message. Re-grabbing GtkEntry focus selects the draft again, so the next key replaces it. */
   if (page < 0 || page == gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook))) {
      return;
   }
   gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), page);

   if (tab->entry && GTK_IS_WIDGET(tab->entry)) {
      gtk_widget_grab_focus(tab->entry);
   }
}

/* Menu actions use the same command path as Enter, without serializing, clearing, or recording the user's draft in the input widget. */
bool gtk_chat_execute_command(const char *window, const char *command) {
   GtkRoomTab *tab = window && room_tabs ? g_hash_table_lookup(room_tabs, window) : NULL;

   if (window && !tab) {
      return false;
   }

   if (tab) {
      rrclient_connection_select(tab->server);
      gtk_chat_select_existing_tab(tab);
   }

   return parse_chat_input_real(command);
}

/* Resolve this page's current server/room, then reuse common close semantics. */
static void gtk_chat_tab_close(GtkWidget *page, gboolean force) {
   GtkRoomTab *tab = g_object_get_data(G_OBJECT(page), "rr-room-tab");

   if (!tab || tab == status_room_tab) {
      return;
   }

   /* A disconnected server may no longer be selectable. Force-close must still remove the exact page, even if the room name is shared elsewhere. */
   if (!rrclient_connection_select(tab->server)) {
      if (!force) {
         return;
      }
      char *room = g_strdup(tab->room);

      if (room && (room[0] == '#' || room[0] == '&')) {
         rrclient_room_part(room);
         rrclient_media_room_parted(room);
      }

      if (room_tabs) {
         GHashTableIter iter;
         gpointer key, value;
         g_hash_table_iter_init(&iter, room_tabs);
         while (g_hash_table_iter_next(&iter, &key, &value)) {
            if (value == tab) {
               g_hash_table_iter_remove(&iter);
               break;
            }
         }
      }
      gint index = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), page);

      if (index >= 0) {
         gtk_notebook_remove_page(GTK_NOTEBOOK(main_notebook), index);
      }
      g_free(room);

      return;
   }
   char *window = g_strdup(gtk_chat_window_name(tab->room));

   if (window) {
      gtk_chat_execute_command(window, force ? "/win close -force" : "/win close");
   }
   g_free(window);
}

static void gtk_chat_tab_add(const char *room, bool is_query, bool select) {
   if (!room || !*room || !main_notebook) {
      return;
   }

   if (!room_tabs) {
      room_tabs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   GtkRoomTab *existing = g_hash_table_lookup(room_tabs, gtk_chat_window_name(room));

   if (existing) {
      if (is_query && !existing->is_query) {
         existing->is_query = true;
         userlist_remove_room_view(existing->room);
      }

      if (!select || !gtk_chat_context_selected()) {
         return;
      }
      gtk_chat_select_existing_tab(existing);

      return;
   }
   GtkWidget *active_view = chat_textview, *active_entry = chat_entry;
   GtkTextBuffer *active_buffer = text_buffer;
   GtkRoomTab *tab = g_new0(GtkRoomTab, 1);
   tab->is_query = is_query;
   snprintf(tab->room, sizeof(tab->room), "%s", room);
   snprintf(tab->server, sizeof(tab->server), "%s", gtk_chat_profile() ? gtk_chat_profile() : "");
   tab->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
   GtkWidget *box = create_chat_box_for_room(!is_query && !strcasecmp(room, ws_authoritative_room()), room, is_query);
   g_object_set_data(G_OBJECT(tab->page), "rr-chat-box", box);
   tab->view = chat_textview;
   tab->entry = chat_entry;
   g_object_set_data_full(G_OBJECT(tab->entry), "rr-server-name", g_strdup(tab->server), g_free);
   /* The shared main workspace owns edge docks; this page owns only chat. */
   g_object_set_data_full(G_OBJECT(tab->page), "rr-chat-name", g_strdup(tab->room), g_free);
   g_object_set_data_full(G_OBJECT(tab->page), "rr-chat-server", g_strdup(tab->server), g_free);
   gtk_box_pack_start(GTK_BOX(tab->page), box, TRUE, TRUE, 0);
   g_object_set_data(G_OBJECT(tab->page), "rr-room-tab", tab);
   /* The dock manager follows the selected channel and server, not merely whichever page happened to be active when a panel was created. */
   g_object_set_data_full(G_OBJECT(tab->page), "rr-server-name", g_strdup(tab->server), g_free);
   gtk_tabs_page_set_close_func(tab->page, gtk_chat_tab_close);
   GtkWidget *label = gtk_label_new(room);
   gtk_widget_show_all(label);
   gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), tab->page, label);
   g_hash_table_insert(room_tabs, g_strdup(gtk_chat_window_name(room)), tab);
   gtk_widget_show_all(tab->page);

   if (is_query) {
      gtk_chat_note_activity(room, true);
   }

   if (!select) {
      chat_textview = active_view;
      chat_entry = active_entry;
      text_buffer = active_buffer;

      return;
   }

   // Background servers create tabs without stealing the active conversation.
   if (!gtk_chat_context_selected()) {
      chat_textview = active_view;
      chat_entry = active_entry;
      text_buffer = active_buffer;
      return;
   }
   // A successful JOIN changes the active conversation. Select the new tab
   // so the join notice and subsequent input are directed to this room.
   gint page = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), tab->page);

   if (page >= 0) {
      gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), page);
   }

   if (tab->entry && GTK_IS_WIDGET(tab->entry)) {
      gtk_widget_grab_focus(tab->entry);
   }
}

/* Nickname boundaries avoid highlighting a name embedded in a longer nickname. */
static bool gtk_chat_nick_character(unsigned char c) {
   return g_ascii_isalnum(c) || (c && strchr("_-[]\\`^{}|", c));
}

/* Incoming traffic ensures a tab exists while preserving selection and draft focus. */
void gtk_chat_incoming(const char *room, bool query, const char *text, const char *nickname) {
   bool irc_query = gtk_chat_context_irc() && room && room[0] != '#' && room[0] != '&';
   gtk_chat_tab_add(room, query || irc_query, false);
   GtkRoomTab *tab = room && room_tabs ? g_hash_table_lookup(room_tabs, gtk_chat_window_name(room)) : NULL;
   bool mention = false;
   size_t length = nickname ? strlen(nickname) : 0;

   for (const char *p = text; p && *p && length; p++) {
      if ((p == text || !gtk_chat_nick_character((unsigned char)p[-1])) && !g_ascii_strncasecmp(p, nickname, length) &&
          !gtk_chat_nick_character((unsigned char)p[length])) {
         mention = true;
         break;
      }
   }

   if (tab) {
      GtkTextBuffer *buffer = NULL;

      if (gtk_chat_room_widgets(room, &buffer, NULL) && buffer) {
         g_object_set_data(G_OBJECT(buffer), "rr-highlight-prefix", GINT_TO_POINTER(mention));
      }
   }

   if (tab && text) {
      if (mention) {
         gtk_chat_note_activity(room, false);
      }
      gtk_tabs_page_activity(GTK_NOTEBOOK(main_notebook), tab->page, mention);
   }
}

void gtk_chat_room_add(const char *room) {
   /* IRC NOTICE/ACTION and diagnostic paths can ensure a nick tab through room_add. Only actual channels own rosters on an IRC connection. */
   bool query = gtk_chat_context_irc() && room && room[0] != '#' && room[0] != '&';
   gtk_chat_tab_add(room, query, true);
}

void gtk_chat_query_add(const char *user) {
   gtk_chat_tab_add(user, true, true);
}

void gtk_chat_show_status(void) {
   if (!main_notebook || !status_tab) {
      return;
   }
   gint page = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), status_tab);

   if (page >= 0) {
      gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), page);
   }

   if (status_room_tab && status_room_tab->entry && GTK_IS_WIDGET(status_room_tab->entry)) {
      gtk_widget_grab_focus(status_room_tab->entry);
   }
}

void gtk_chat_room_remove(const char *room) {
   if (!room_tabs || !room) {
      return;
   }
   GtkRoomTab *tab = g_hash_table_lookup(room_tabs, gtk_chat_window_name(room));

   if (!tab) {
      return;
   }
   gint page = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), tab->page);
   userlist_remove_room_view(room);

   if (page >= 0) {
      gtk_notebook_remove_page(GTK_NOTEBOOK(main_notebook), page);
   }
   g_hash_table_remove(room_tabs, gtk_chat_window_name(room));
   /* Removing the selected room does not necessarily emit a notebook switch signal; explicitly re-evaluate the shared floating VFO panel. */
   gtk_chat_room_vfos_changed(NULL);
}

void gtk_chat_room_set_topic(const char *room, const char *topic) {
   if (!room || !*room) {
      return;
   }

   if (!room_tabs || !main_notebook) {
      return;
   }
   GtkRoomTab *tab = g_hash_table_lookup(room_tabs, gtk_chat_window_name(room));

   if (tab && tab->page) {
      gtk_tabs_page_set_topic(GTK_NOTEBOOK(main_notebook), tab->page, topic);
   }
}

void gtk_chat_set_authoritative_room(const char *room) {
   if (!room || !*room || !main_notebook) {
      return;
   }
   /* Keep status independent of server rooms, including across reconnects. */
   gtk_chat_tab_add(room, false, true);
}

/* E-STOP is a separate top-level bound to the room/profile selected when summoned. Changing tabs cannot redirect an already open emergency switch. */
static GtkWidget *estop_window, *estop_status, *estop_button;
static char estop_room[128], estop_profile[512];

static void estop_dispatch(const char *action) {
   if (!estop_profile[0] || !estop_room[0]) {
      return;
   }
   dict *request = dict_new();
   dict_add(request, "profile", estop_profile);
   dict_add(request, "room", estop_room);
   dict_add(request, "action", action);
   char *json = dict2json(request);

   if (json) {
      event_emit("client.estop.send-request", NULL, json);
      free(json);
   }
   dict_free(request);

   if (estop_status) {
      gtk_label_set_text(GTK_LABEL(estop_status), "Sending — awaiting transport result");
   }
}

static void estop_send_status(const char *event, const char *message, rrconn_t *client, void *unused) {
   (void)event;
   (void)client;
   (void)unused;

   if (!estop_status || !message) {
      return;
   }
   const char *separator = strrchr(message, '|');

   if (!separator || (size_t)(separator - message) != strlen(estop_profile) || strncmp(message, estop_profile, strlen(estop_profile))) {
      return;
   }
   bool sent = !strcmp(separator + 1, "sent");
   gtk_label_set_text(GTK_LABEL(estop_status), sent ? "Request sent — check server acknowledgment" : "OFFLINE — NOT CONFIRMED");
}

static void estop_notice_event(const char *event, const char *message, rrconn_t *client, void *user) {
   (void)event;
   (void)user;

   (void)client;

   if (!estop_window || !message || !estop_room[0]) {
      return;
   }
   dict *notice = json2dict(message);

   if (!notice) {
      return;
   }
   const char *source = dict_get(notice, "profile", "");

   if (strcmp(source, estop_profile)) {
      dict_free(notice);

      return;
   }
   message = dict_get(notice, "message", "");
   const char *id = NULL;
   bool reset = false;

   if (!strncmp(message, "Rig E-STOP reset: ", 18)) {
      id = message + 18;
      reset = true;
   } else if (!strncmp(message, "Rig E-STOP latched: ", 20)) {
      id = message + 20;
   } else {
      dict_free(notice);

      return;
   }

   /* Server reports the canonical rig ID, while the window is bound to a room. Confirm that the notice describes this room before updating. */
   if (strcmp(id, estop_room) && strcmp(id, estop_room[0] == '#' ? estop_room + 1 : estop_room)) {
      dict_free(notice);

      return;
   }
   gtk_button_set_label(GTK_BUTTON(estop_button), reset ? "ESTOP" : "HALTED");
   gtk_label_set_text(GTK_LABEL(estop_status), reset ? "Reset confirmed by server — ready" : "HALTED — confirmed by server");
   dict_free(notice);
}

static void estop_pressed(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   /* Only the originating server's acknowledgment confirms E-STOP. Do not make the UI claim success before the core send result arrives. */
   estop_dispatch("estop-trip");
}

static void gtk_chat_zoom_event(const char *event, const char *percent_text, rrconn_t *client, void *user) {
   (void)event;
   (void)client;
   (void)user;

   if (!percent_text) {
      return;
   }
   unsigned percent = (unsigned)strtoul(percent_text, NULL, 10);

   if (percent >= 25 && percent <= 300) {
      gtk_ui_zoom_set(percent);
   }
}

static void estop_request_event(const char *event, const char *action, rrconn_t *client, void *user) {
   (void)event;
   (void)client;
   (void)user;

   if (!action) {
      return;
   }

   if (!strcasecmp(action, "off")) {
      if (estop_window) {
         gtk_widget_hide(estop_window);
      }

      return;
   }

   if (!strcasecmp(action, "reset")) {
      if (!estop_room[0]) {
         ui_print(ui_active_window_name(), "Open /estop on for the target rig before resetting");

         return;
      }
      estop_dispatch("estop-reset");

      return;
   }

   if (strcasecmp(action, "on")) {
      return;
   }
   const char *room = rrclient_media_active_room();
   const char *profile = rrclient_selected_server();

   if (!room || !strstr(room, "-rig") || !profile || !*profile) {
      ui_print(ui_active_window_name(), "Select a rig room before /estop on");

      return;
   }

   if (estop_window && gtk_widget_get_visible(estop_window) && (strcmp(estop_room, room) || strcmp(estop_profile, profile))) {
      ui_print(ui_active_window_name(), "Close the existing E-STOP window before selecting another rig");

      return;
   }
   g_strlcpy(estop_room, room, sizeof(estop_room));
   g_strlcpy(estop_profile, profile, sizeof(estop_profile));

   if (!estop_window) {
      estop_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
      gtk_window_set_title(GTK_WINDOW(estop_window), "RustyRig Emergency Stop");
      gtk_window_set_decorated(GTK_WINDOW(estop_window), FALSE);
      gtk_window_set_keep_above(GTK_WINDOW(estop_window), TRUE);
      gtk_window_set_skip_taskbar_hint(GTK_WINDOW(estop_window), TRUE);
      gtk_window_set_resizable(GTK_WINDOW(estop_window), FALSE);
      gtk_window_set_type_hint(GTK_WINDOW(estop_window), GDK_WINDOW_TYPE_HINT_NORMAL);
      g_signal_connect(estop_window, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
      GtkWidget *container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
      gtk_container_set_border_width(GTK_CONTAINER(container), 15);
      gtk_container_add(GTK_CONTAINER(estop_window), container);
      GtkWidget *grid_label = gtk_label_new("Grid unknown");
      GtkWidget *rig_label = gtk_label_new("");
      g_object_set_data(G_OBJECT(estop_window), "estop-grid", grid_label);
      g_object_set_data(G_OBJECT(estop_window), "estop-rig", rig_label);
      gtk_box_pack_start(GTK_BOX(container), grid_label, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(container), rig_label, FALSE, FALSE, 0);
      GtkWidget *button = gtk_button_new_with_label("ESTOP");
      gtk_widget_set_name(button, "rr-emergency-stop");
      gtk_widget_set_size_request(button, 200, 200);
      gtk_box_pack_start(GTK_BOX(container), button, FALSE, FALSE, 0);
      g_signal_connect(button, "clicked", G_CALLBACK(estop_pressed), NULL);
      estop_status = gtk_label_new("Ready — not halted");
      rr_gtk_status_watch(estop_status,"gtk.estop",LOG_INFO);
      gtk_box_pack_start(GTK_BOX(container), estop_status, FALSE, FALSE, 0);
      GtkCssProvider *css = gtk_css_provider_new();
      gtk_css_provider_load_from_data(css,
                                      "#rr-emergency-stop { background: #ba101b; color: white; font-size: 2.5em; font-weight: bold; border: 5px solid #ff515b; "
                                      "border-radius: 105px; min-width: 190px; min-height: 190px; }"
                                      "#rr-emergency-stop:hover { background: #e01826; }",
                                      -1, NULL);
      gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(estop_window), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      g_object_unref(css);
   }
   char *display = g_strdup(estop_room[0] == '#' ? estop_room + 1 : estop_room);
   gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(estop_window), "estop-rig")), display);
   g_free(display);
   rr_location_t position;
   const char *coordinates = rrclient_media_rig_coordinates(estop_room);
   const char *grid = rr_location_resolve(coordinates, NULL, &position) ? position.locator : NULL;
   gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(estop_window), "estop-grid")), grid && *grid ? grid : "Grid unknown");
   gtk_label_set_text(GTK_LABEL(estop_status), "Ready — not halted");
   gtk_widget_show_all(estop_window);
   gtk_window_present(GTK_WINDOW(estop_window));
}

/* Separate, fixed-size always-on-top VFO locator. It is deliberately not a child of the fullscreen client and exists only while a server is online. */
static GtkWidget *vfo_locator_window, *vfo_locator_frame, *vfo_locator_label, *vfo_locator_frequency, *vfo_locator_mode, *vfo_locator_ptt;
static char locator_tx_identity[256];
static gint64 locator_tx_started;
static gint locator_opacity = 100;
static gboolean locator_on_top = TRUE;

static void vfo_locator_settings_save(void) {
   rrclient_window_state_t state = {.opacity = locator_opacity, .pinned = locator_on_top};
   rrclient_database_window_save("vfo-locator", &state);
}

static void vfo_locator_opacity_changed(GtkRange *scale, gpointer unused) {
   (void)unused;
   locator_opacity = (gint)gtk_range_get_value(scale);

   if (vfo_locator_window) {
      gtk_widget_set_opacity(vfo_locator_window, locator_opacity / 100.0);
   }
   vfo_locator_settings_save();
}

static void vfo_locator_on_top_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   locator_on_top = gtk_toggle_button_get_active(button);

   if (vfo_locator_window) {
      gtk_window_set_keep_above(GTK_WINDOW(vfo_locator_window), locator_on_top);
   }
   vfo_locator_settings_save();
}

/* This is an independent toplevel, not a GtkPopover child. A popover on the tiny undecorated locator is clipped to that window's allocation. */
static GtkWidget *vfo_locator_settings_window;
static gboolean vfo_locator_settings_focus_out(GtkWidget *widget, GdkEventFocus *event, gpointer unused) {
   (void)event;
   (void)unused;
   gtk_widget_destroy(widget);

   return FALSE;
}

static gboolean vfo_locator_settings_key(GtkWidget *widget, GdkEventKey *event, gpointer unused) {
   (void)unused;

   if (event->keyval == GDK_KEY_Escape) {
      gtk_widget_destroy(widget);

      return TRUE;
   }

   return FALSE;
}

static void vfo_locator_minimize(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;

   if (vfo_locator_settings_window) {
      gtk_widget_destroy(vfo_locator_settings_window);
   }

   if (vfo_locator_window) {
      gtk_window_iconify(GTK_WINDOW(vfo_locator_window));
   }
}

static void vfo_locator_popup(GdkEventButton *event) {
   if (!vfo_locator_window) {
      return;
   }

   if (vfo_locator_settings_window) {
      gtk_widget_destroy(vfo_locator_settings_window);
   }

   GtkWidget *popup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
   vfo_locator_settings_window = popup;
   g_object_add_weak_pointer(G_OBJECT(popup), (gpointer *)&vfo_locator_settings_window);
   gtk_window_set_title(GTK_WINDOW(popup), "VFO status settings");
   gtk_window_set_decorated(GTK_WINDOW(popup), FALSE);
   gtk_window_set_type_hint(GTK_WINDOW(popup), GDK_WINDOW_TYPE_HINT_UTILITY);
   gtk_window_set_transient_for(GTK_WINDOW(popup), GTK_WINDOW(vfo_locator_window));
   gtk_window_set_skip_taskbar_hint(GTK_WINDOW(popup), TRUE);
   gtk_window_set_skip_pager_hint(GTK_WINDOW(popup), TRUE);
   gtk_window_set_resizable(GTK_WINDOW(popup), FALSE);
   gtk_window_set_keep_above(GTK_WINDOW(popup), TRUE);
   g_signal_connect(popup, "focus-out-event", G_CALLBACK(vfo_locator_settings_focus_out), NULL);
   g_signal_connect(popup, "key-press-event", G_CALLBACK(vfo_locator_settings_key), NULL);

   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_container_set_border_width(GTK_CONTAINER(box), 8);
   gtk_container_add(GTK_CONTAINER(popup), box);
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Opacity"), FALSE, FALSE, 0);
   GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 30, 100, 5);
   gtk_widget_set_size_request(scale, 125, -1);
   gtk_range_set_value(GTK_RANGE(scale), locator_opacity);
   gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
   gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
   g_signal_connect(scale, "value-changed", G_CALLBACK(vfo_locator_opacity_changed), NULL);

   GtkWidget *on_top = gtk_check_button_new_with_label("Always on top");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(on_top), locator_on_top);
   gtk_box_pack_start(GTK_BOX(box), on_top, FALSE, FALSE, 0);
   g_signal_connect(on_top, "toggled", G_CALLBACK(vfo_locator_on_top_changed), NULL);

   GtkWidget *minimize = gtk_button_new_with_label("Minimize");
   gtk_button_set_relief(GTK_BUTTON(minimize), GTK_RELIEF_NONE);
   gtk_box_pack_start(GTK_BOX(box), minimize, FALSE, FALSE, 0);
   g_signal_connect(minimize, "clicked", G_CALLBACK(vfo_locator_minimize), NULL);

   /* Position beside the cursor, independently of the locator's allocation, and keep the complete settings window inside the active monitor. */
   GtkRequisition minimum, natural;
   gtk_widget_show_all(box);
   gtk_widget_get_preferred_size(box, &minimum, &natural);
   gtk_window_resize(GTK_WINDOW(popup), MAX(1, natural.width), MAX(1, natural.height));
   gint x = (gint)event->x_root, y = (gint)event->y_root + 8;
   GdkDisplay *display = gtk_widget_get_display(vfo_locator_window);
   GdkMonitor *monitor = gdk_display_get_monitor_at_point(display, x, y);

   if (monitor) {
      GdkRectangle work;
      gdk_monitor_get_workarea(monitor, &work);
      x = CLAMP(x, work.x, MAX(work.x, work.x + work.width - natural.width));

      if (y + natural.height > work.y + work.height) {
         y = (gint)event->y_root - natural.height - 8;
      }
      y = CLAMP(y, work.y, MAX(work.y, work.y + work.height - natural.height));
   }
   gtk_window_move(GTK_WINDOW(popup), x, y);
   gtk_widget_show_all(popup);
   gtk_window_present(GTK_WINDOW(popup));
}

/* Drag the undecorated top-level with primary click; secondary click opens status settings. */
static gboolean vfo_locator_drag(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)widget;
   (void)unused;

   if (!vfo_locator_window) {
      return FALSE;
   }

   if (event->button == GDK_BUTTON_SECONDARY && event->type == GDK_BUTTON_PRESS) {
      vfo_locator_popup(event);

      return TRUE;
   }

   if (event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }

   /* An undecorated top-level has no native minimize button. Preserve single-click dragging, but iconify on double-click. */
   if (event->type == GDK_2BUTTON_PRESS) {
      gtk_window_iconify(GTK_WINDOW(vfo_locator_window));

      return TRUE;
   }

   if (event->type != GDK_BUTTON_PRESS) {
      return FALSE;
   }
   gtk_window_begin_move_drag(GTK_WINDOW(vfo_locator_window), event->button, (gint)event->x_root, (gint)event->y_root, event->time);

   return TRUE;
}

/* The locator tracks a rig in its owning connection context, not whichever chat/IRC tab happens to be displayed in the main notebook. */
static char vfo_locator_profile[512];
/* GTK renders an immutable core snapshot; no connection context or core-owned rrconn_t/userlist/VFO state is read by this timer. */
static void vfo_locator_snapshot_event(const char *event, const void *data, size_t size, rrconn_t *conn, void *unused) {
   (void)event;
   (void)conn;
   (void)unused;

   if (!main_notebook || size != sizeof(rrclient_locator_snapshot_t) || !data) {
      return;
   }
   const rrclient_locator_snapshot_t *snap = data;

   if (!memchr(snap->profile, 0, sizeof(snap->profile)) || !memchr(snap->room, 0, sizeof(snap->room)) || !memchr(snap->grid, 0, sizeof(snap->grid)) ||
       !memchr(snap->mode, 0, sizeof(snap->mode)) || !memchr(snap->holder, 0, sizeof(snap->holder))) {
      return;
   }

   if (!snap->online) {
      locator_tx_identity[0] = 0;
      locator_tx_started = 0;

      if (vfo_locator_window) {
         gtk_widget_hide(vfo_locator_window);
      }

      return;
   }
   g_strlcpy(vfo_locator_profile, snap->profile, sizeof(vfo_locator_profile));

   if (!vfo_locator_window) {
      rrclient_window_state_t saved = {0};

      if (rrclient_database_window_load("vfo-locator", &saved)) {
         locator_opacity = CLAMP(saved.opacity, 30, 100);
         locator_on_top = saved.pinned;
      }
      vfo_locator_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
      gtk_widget_set_opacity(vfo_locator_window, locator_opacity / 100.0);
      gtk_window_set_title(GTK_WINDOW(vfo_locator_window), "RustyRig VFO");
      gtk_window_set_decorated(GTK_WINDOW(vfo_locator_window), FALSE);
      /* An independent normal top-level avoids window-manager utility/transient grouping that can iconify it along with the main window. */
      gtk_window_set_type_hint(GTK_WINDOW(vfo_locator_window), GDK_WINDOW_TYPE_HINT_NORMAL);
      gtk_window_set_resizable(GTK_WINDOW(vfo_locator_window), FALSE);
      /* Independent desktop-level window: taskbar entry, native minimization, and always-on-top stacking without system decorations. */
      gtk_window_set_keep_above(GTK_WINDOW(vfo_locator_window), locator_on_top);
      gtk_window_set_skip_taskbar_hint(GTK_WINDOW(vfo_locator_window), FALSE);
      gtk_window_set_skip_pager_hint(GTK_WINDOW(vfo_locator_window), FALSE);
      /* A native undecorated top-level, with the same lightweight border treatment as in-window floating panels. The frame owns PTT styling. */
      vfo_locator_frame = gtk_event_box_new();
      gtk_widget_set_tooltip_text(vfo_locator_frame, "Double-click to hide (minimize); right-click for settings");
      gtk_widget_add_events(vfo_locator_frame, GDK_BUTTON_PRESS_MASK);
      g_signal_connect(vfo_locator_frame, "button-press-event", G_CALLBACK(vfo_locator_drag), NULL);
      gtk_widget_set_name(vfo_locator_frame, "rr-vfo-locator");
      GtkWidget *lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      gtk_widget_set_margin_top(lines, 6);
      gtk_widget_set_margin_bottom(lines, 6);
      gtk_widget_set_margin_start(lines, 9);
      gtk_widget_set_margin_end(lines, 9);
      vfo_locator_label = gtk_label_new(NULL);
      vfo_locator_frequency = gtk_label_new(NULL);
      vfo_locator_mode = gtk_label_new(NULL);
      vfo_locator_ptt = gtk_label_new("PTT Off");
      gtk_label_set_xalign(GTK_LABEL(vfo_locator_label), 0);
      gtk_label_set_xalign(GTK_LABEL(vfo_locator_frequency), 0);
      gtk_label_set_xalign(GTK_LABEL(vfo_locator_mode), 0);
      gtk_label_set_xalign(GTK_LABEL(vfo_locator_ptt), 0);
      /* Status is informational only; VFO selection belongs to the room's VFO controls, not this floating indicator. */
      gtk_box_pack_start(GTK_BOX(lines), vfo_locator_label, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(lines), vfo_locator_frequency, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(lines), vfo_locator_mode, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(lines), vfo_locator_ptt, FALSE, FALSE, 0);
      gtk_container_add(GTK_CONTAINER(vfo_locator_frame), lines);
      gtk_container_add(GTK_CONTAINER(vfo_locator_window), vfo_locator_frame);
      GtkCssProvider *provider = gtk_css_provider_new();
      gtk_css_provider_load_from_data(provider,
                                      "#rr-vfo-locator { background-color: #20252b; border: 1px solid #687480; border-radius: 7px; padding: 8px 12px; } "
                                      "#rr-vfo-locator label { color: #f0f2f4; } "
                                      "#rr-vfo-locator.rr-vfo-ptt { background-color: #b00020; border-color: #ff6677; } "
                                      "#rr-vfo-locator.rr-vfo-ptt label { color: white; }",
                                      -1, NULL);
      gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(vfo_locator_window), GTK_STYLE_PROVIDER(provider),
                                                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      g_object_unref(provider);
      g_signal_connect(vfo_locator_window, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
   }

   char path[256], label[360];
   const char *rig = strstr(snap->room, "-rig");

   if (rig && rig[4] >= '0' && rig[4] <= '9') {
      g_snprintf(path, sizeof(path), "%.*s.%s.%c", (int)(rig - snap->room - (snap->room[0] == '#')), snap->room + (snap->room[0] == '#'), rig + 1, snap->vfo);
   } else {
      g_snprintf(path, sizeof(path), "%s.%c", snap->room[0] ? snap->room : snap->profile, snap->vfo);
   }
   g_snprintf(label, sizeof(label), "%s\n%s", path, snap->grid[0] ? snap->grid : "—");
   gtk_label_set_text(GTK_LABEL(vfo_locator_label), label);
   gtk_window_set_title(GTK_WINDOW(vfo_locator_window), path);
   char freq[96], mode[96], tx[256];

   if (snap->frequency > 0) {
      g_snprintf(freq, sizeof(freq), "Freq: %.3f kHz", snap->frequency / 1000.0);
   } else {
      g_strlcpy(freq, "Freq: —", sizeof(freq));
   }

   if (snap->width > 0) {
      g_snprintf(mode, sizeof(mode), "Mode: %s (%ld Hz)", snap->mode[0] ? snap->mode : "—", snap->width);
   } else {
      g_snprintf(mode, sizeof(mode), "Mode: %s", snap->mode[0] ? snap->mode : "—");
   }
   gtk_label_set_text(GTK_LABEL(vfo_locator_frequency), freq);
   gtk_label_set_text(GTK_LABEL(vfo_locator_mode), mode);
   char identity[256] = "";

   if (snap->transmitting && snap->holder[0]) {
      g_snprintf(identity, sizeof(identity), "%s/%s/%c", snap->profile, snap->holder, snap->vfo);
   }
   gint64 now = g_get_monotonic_time();

   if (strcmp(identity, locator_tx_identity)) {
      g_strlcpy(locator_tx_identity, identity, sizeof(locator_tx_identity));
      locator_tx_started = snap->transmitting && snap->holder[0] ? now : 0;
   }
   char power[64] = "";

   if (snap->watts > 0 && isfinite(snap->watts)) {
      g_snprintf(power, sizeof(power), snap->watts < 1 ? " %.3g mW" : " %.3g W", snap->watts < 1 ? snap->watts * 1000 : snap->watts);
   }

   if (snap->transmitting && snap->holder[0]) {
      g_snprintf(tx, sizeof(tx), "TX: %.150s (%lu s)%s", snap->holder,
                 locator_tx_started && now >= locator_tx_started ? (unsigned long)((now - locator_tx_started) / G_USEC_PER_SEC) : 0, power);
   } else {
      g_snprintf(tx, sizeof(tx), "%s%s", snap->transmitting ? "PTT On (holder unknown)" : "PTT Off", power);
   }
   gtk_label_set_text(GTK_LABEL(vfo_locator_ptt), tx);
   GtkStyleContext *style = gtk_widget_get_style_context(vfo_locator_frame);

   if (snap->transmitting) {
      gtk_style_context_add_class(style, "rr-vfo-ptt");
   } else {
      gtk_style_context_remove_class(style, "rr-vfo-ptt");
   }
   gtk_widget_show_all(vfo_locator_frame);
   /* A non-resizable toplevel still retains its previous allocation when
    * the TX holder or mode text becomes shorter. Fit the current contents. */
   GtkRequisition natural;
   gtk_widget_get_preferred_size(vfo_locator_frame, NULL, &natural);
   int width, height;
   gtk_window_get_size(GTK_WINDOW(vfo_locator_window), &width, &height);
   if (width != natural.width || height != natural.height) {
      gtk_window_resize(GTK_WINDOW(vfo_locator_window), MAX(1, natural.width), MAX(1, natural.height));
   }
   gtk_widget_show(vfo_locator_window);
}

static gboolean vfo_locator_tick(gpointer unused) {
   (void)unused;

   if (!main_notebook) {
      return G_SOURCE_REMOVE;
   }
   event_emit(RRCLIENT_LOCATOR_REQUEST_EVENT, NULL, vfo_locator_profile);

   return G_SOURCE_CONTINUE;
}

/* Compact per-selected-server transport rates. Counts wire RX/TX for both IRC and WebSocket; the selection is not tied to the current chat tab. */
static GtkWidget *status_network_label, *status_server_label;
static gboolean status_network_tick(gpointer unused) {
   (void)unused;

   if (!status_network_label || !status_server_label) {
      return G_SOURCE_REMOVE;
   }
   static uint64_t previous_rx, previous_tx, previous_rtp_rx, previous_rtp_tx;
   static uint64_t previous_kiwi_rx, previous_kiwi_tx;
   static gint64 previous_time;
   static char previous_server[512];
   const char *server = rrclient_selected_server();
   gboolean online = server && rrclient_connection_state(server) == 1;
   uint64_t rx = 0, tx = 0, rtp_rx = 0, rtp_tx = 0;
   uint64_t kiwi_rx = 0, kiwi_tx = 0;
   rrclient_local_bridge_traffic(&kiwi_rx, &kiwi_tx);
   gboolean known = server && rrclient_connection_traffic(server, &rx, &tx);
   rrconn_t *connection = server ? rrclient_connection_find(server) : NULL;
   gboolean rtp_active = connection && rrclient_direct_traffic(connection, &rtp_rx, &rtp_tx);
   gtk_label_set_text(GTK_LABEL(status_server_label), server && *server ? server : "No server");
   gtk_widget_set_tooltip_text(status_server_label, server && *server ? server : "No server selected");
   gint64 now_us = g_get_monotonic_time();

   /* The selected server and locally spawned Kiwi bridges are distinct transports. Report both; never add RTP into the WebSocket total. */
   if ((!known || !online) && !kiwi_rx && !kiwi_tx) {
      gtk_label_set_text(GTK_LABEL(status_network_label), "RX —  TX —");
      previous_time = 0;
      previous_server[0] = '\0';

      return G_SOURCE_CONTINUE;
   }

   if (!online || !known) {
      rx = tx = rtp_rx = rtp_tx = 0;
      rtp_active = FALSE;
   }

   if (!previous_time || strcmp(previous_server, server ? server : "") || now_us <= previous_time || rx < previous_rx || tx < previous_tx ||
       rtp_rx < previous_rtp_rx || rtp_tx < previous_rtp_tx || kiwi_rx < previous_kiwi_rx || kiwi_tx < previous_kiwi_tx) {
      g_strlcpy(previous_server, server ? server : "", sizeof(previous_server));
      previous_rx = rx;
      previous_tx = tx;
      previous_rtp_rx = rtp_rx;
      previous_rtp_tx = rtp_tx;
      previous_kiwi_rx = kiwi_rx;
      previous_kiwi_tx = kiwi_tx;
      previous_time = now_us;
      gtk_label_set_text(GTK_LABEL(status_network_label), rtp_active ? "RX 0.0 (0.0)  TX 0.0 (0.0) kb/s" : "RX 0.0  TX 0.0 kb/s");

      return G_SOURCE_CONTINUE;
   }
   double scale = 8.0 * 1000000.0 / (1000.0 * (now_us - previous_time));
   char label[160];

   if (rtp_active) {
      g_snprintf(label, sizeof(label), "RX %.1f (%.1f)  TX %.1f (%.1f) kb/s", ((rx - previous_rx) + (kiwi_rx - previous_kiwi_rx)) * scale,
                 (rtp_rx - previous_rtp_rx) * scale, ((tx - previous_tx) + (kiwi_tx - previous_kiwi_tx)) * scale, (rtp_tx - previous_rtp_tx) * scale);
   } else {
      g_snprintf(label, sizeof(label), "RX %.1f  TX %.1f kb/s", ((rx - previous_rx) + (kiwi_rx - previous_kiwi_rx)) * scale,
                 ((tx - previous_tx) + (kiwi_tx - previous_kiwi_tx)) * scale);
   }
   gtk_label_set_text(GTK_LABEL(status_network_label), label);
   previous_rx = rx;
   previous_tx = tx;
   previous_rtp_rx = rtp_rx;
   previous_rtp_tx = rtp_tx;
   previous_kiwi_rx = kiwi_rx;
   previous_kiwi_tx = kiwi_tx;
   previous_time = now_us;

   return G_SOURCE_CONTINUE;
}

static void room_rf_source_changed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   room_rf_panel_refresh();
   room_vfo_title_tick(NULL);
}

static void status_volume_clicked(GtkButton *button, gpointer unused) {
   (void)unused;
   gtk_volume_toggle_at(GTK_WIDGET(button));
}

/* Core->GTK voice invitation notifications: one prompt per peer/call,
 * never automatic microphone activation. Both rrprotocol and IRC supported. */
typedef struct {
   char *nick, *profile, *id;
   gboolean rrprotocol;
} GtkVoiceOffer;
static GHashTable *voice_pending;
static guint voice_prompt_source;
static void voice_offer_free(gpointer data) {
   GtkVoiceOffer *o = data;
   if (!o) {
      return;
   }
   g_free(o->nick);
   g_free(o->profile);
   g_free(o->id);
   g_free(o);
}
static void voice_accept_core(void *data) {
   parse_chat_input_real((const char *)data);
}
static gboolean voice_prompt_idle(gpointer user) {
   (void)user;
   voice_prompt_source = 0;
   if (!voice_pending) {
      return G_SOURCE_REMOVE;
   }
   GHashTableIter it;
   gpointer key, value;
   GPtrArray *pending = g_ptr_array_new_with_free_func(voice_offer_free);
   g_hash_table_iter_init(&it, voice_pending);
   while (g_hash_table_iter_next(&it, &key, &value)) {
      GtkVoiceOffer *o = value;
      GtkVoiceOffer *copy = g_new0(GtkVoiceOffer, 1);
      copy->nick = g_strdup(o->nick);
      copy->profile = g_strdup(o->profile);
      copy->id = g_strdup(o->id);
      copy->rrprotocol = o->rrprotocol;
      g_ptr_array_add(pending, copy);
   }
   g_hash_table_remove_all(voice_pending);
   for (guint i = 0; i < pending->len; i++) {
      GtkVoiceOffer *o = g_ptr_array_index(pending, i);
      GtkWidget *dialog = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s wants to start a voice call", o->nick);
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
                                               "Server: %s\nAccepting enables microphone audio. "
                                               "You can hang up from the user's context menu.",
                                               o->profile);
      gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Decline", GTK_RESPONSE_REJECT, "_Accept", GTK_RESPONSE_ACCEPT, NULL);
      gtk_window_set_title(GTK_WINDOW(dialog), "Incoming voice call");
      gtk_widget_show_all(dialog);
      gint choice = gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
      rrconn_t *conn = rrclient_connection_find(o->profile);
      if (conn && conn->authenticated && conn->is_ws == o->rrprotocol) {
         char *cmd = o->rrprotocol ? g_strdup_printf("/voice %s %s", choice == GTK_RESPONSE_ACCEPT ? "accept" : "decline", o->id)
                                   : g_strdup_printf("/dcc audio %s %s", choice == GTK_RESPONSE_ACCEPT ? "accept" : "close", o->nick);
         rrclient_input_dispatch(conn, NULL, voice_accept_core, cmd);
         g_free(cmd);
      }
   }
   g_ptr_array_unref(pending);
   return G_SOURCE_REMOVE;
}
static void voice_offer_gtk(const rr_event_message_t *message, void *user) {
   (void)user;
   if (!message || !message->payload || message->length != sizeof(rr_voice_offer_ui_t)) {
      return;
   }
   const rr_voice_offer_ui_t *offer = message->payload;
   if (!memchr(offer->profile, 0, sizeof(offer->profile)) || !memchr(offer->peer, 0, sizeof(offer->peer)) || !memchr(offer->id, 0, sizeof(offer->id)) ||
       !offer->profile[0] || !offer->peer[0]) {
      return;
   }
   if (!voice_pending) {
      voice_pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, voice_offer_free);
   }
   char *key = g_strdup_printf("%s:%s:%s", offer->profile, offer->peer, offer->rrprotocol ? offer->id : "dcc");
   if (!g_hash_table_contains(voice_pending, key)) {
      GtkVoiceOffer *o = g_new0(GtkVoiceOffer, 1);
      o->nick = g_strdup(offer->peer);
      o->profile = g_strdup(offer->profile);
      o->id = g_strdup(offer->id);
      o->rrprotocol = offer->rrprotocol;
      g_hash_table_insert(voice_pending, key, o);
   } else {
      g_free(key);
   }
   if (!voice_prompt_source) {
      voice_prompt_source = g_timeout_add(200, voice_prompt_idle, NULL);
   }
}
bool chat_init(void) {
   typing_shutting_down = FALSE;
   extern bool rr_module_token_add(rr_event_token_t token);
   rr_module_token_add(event_on_domain_token("client.server.selected", gtk_chat_server_selected, NULL, "gtk"));
   rr_module_token_add(event_on_message_domain_token(RR_VOICE_OFFER_UI_EVENT, voice_offer_gtk, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.vfo.changed", room_vfo_selection_event, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.local-bridge.vfo", room_rf_source_changed, NULL, "gtk"));
   /* Capabilities may arrive after the VFO goes online; do not wait for another room/VFO switch before displaying the RF spectrum panel. */
   rr_module_token_add(event_on_domain_token("client.local-bridge.capabilities", room_rf_source_changed, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token(RR_REMOTE_RF_SOURCE_CHANGED, room_rf_source_changed, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.estop", estop_request_event, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.estop.notice.owned", estop_notice_event, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.estop.send-status", estop_send_status, NULL, "gtk"));
   rr_module_token_add(event_on_domain_token("client.zoom", gtk_chat_zoom_event, NULL, "gtk"));
   rr_module_token_add(event_on_binary_domain_token(RRCLIENT_LOCATOR_SNAPSHOT_EVENT, vfo_locator_snapshot_event, NULL, "gtk"));
   rr_module_token_add(event_on_binary_domain_token(RRCLIENT_VFO_PANELS_SNAPSHOT, extra_vfo_snapshot, NULL, "gtk"));
   rr_module_token_add(event_on_message_domain_token(RRCLIENT_AUDIO_GRAPH_RESULT, radio_widgets_graph, NULL, "gtk"));
   rr_module_token_add(event_on_message_domain_token(RR_AUDIO_UTILITY_APPLIED_EVENT, radio_widgets_changed, NULL, "gtk"));
   room_tabs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   status_tab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
   GtkWidget *status_tab_label = gtk_label_new(NULL);
   char tab_desc[64];
   memset(tab_desc, 0, sizeof(tab_desc));
   snprintf(tab_desc, sizeof(tab_desc), "(<u>%d</u>) status", next_chat_tab);
   gtk_label_set_markup(GTK_LABEL(status_tab_label), tab_desc);
   gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), status_tab, status_tab_label);
   input_history = g_ptr_array_new_with_free_func(g_free);
   g_object_set_data_full(G_OBJECT(main_notebook), "rr-shared-input-history", input_history, (GDestroyNotify)g_ptr_array_unref);

   status_room_tab = g_new0(GtkRoomTab, 1);
   status_room_tab->page = status_tab;
   g_object_set_data(G_OBJECT(status_tab), "rr-room-tab", status_room_tab);
   /* Status keeps its own command input and output buffer after login. The authoritative lobby is created as a separate room tab. */
   GtkWidget *status_box = create_chat_box_for_room(false, NULL, false);

   if (status_box) {
      gtk_box_pack_start(GTK_BOX(status_tab), status_box, TRUE, TRUE, 0);
      status_room_tab->view = chat_textview;
      status_room_tab->entry = chat_entry;
   }
   GtkWidget *network_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   status_server_label = gtk_label_new("No server");
   rr_gtk_status_watch(status_server_label,"gtk.status.server",LOG_CRAZY);
   gtk_label_set_ellipsize(GTK_LABEL(status_server_label), PANGO_ELLIPSIZE_MIDDLE);
   gtk_label_set_max_width_chars(GTK_LABEL(status_server_label), 12);
   gtk_label_set_width_chars(GTK_LABEL(status_server_label), 0);
   /* Server identity belongs to the normal toolbar; keep the overlay's right-hand edge exclusively for RX/TX so the TX value cannot be pushed out of the
    * visible window by the server name. */
   gtk_box_pack_start(GTK_BOX(rr_main_toolbar), status_server_label, FALSE, FALSE, 2);
   status_network_label = gtk_label_new("RX —  TX —");
   rr_gtk_status_watch(status_network_label,"gtk.status.network",LOG_BLITZKREIG);
   gtk_widget_set_tooltip_text(
      status_network_label,
      "RX/TX kb/s: selected server IRC/WebSocket plus local KiwiSDR audio/waterfall socket traffic. Parenthesized values show RTP separately.");
   gtk_widget_set_halign(status_network_label, GTK_ALIGN_START);
   gtk_box_pack_start(GTK_BOX(network_row), status_network_label, FALSE, FALSE, 0);
   gtk_widget_set_halign(status_network_label, GTK_ALIGN_END);
   /* Keep the counters visible: shorten the server name and the optional room title first, never chop off the TX rate at the right edge. */
   /* This label lives on an overlay; its natural width must not enlarge the overlay beyond the visible window. Keep the rightmost TX figures readable when RTP
    * adds parenthesized rate figures. */
   gtk_label_set_ellipsize(GTK_LABEL(status_network_label), PANGO_ELLIPSIZE_START);
   gtk_label_set_max_width_chars(GTK_LABEL(status_network_label), 33);
   gtk_label_set_xalign(GTK_LABEL(status_network_label), 1.0);
   /* Volume lives immediately left of the clock; toggles the floating panel without affecting the active notebook page. */
   GtkWidget *volume_button = rr_icon_button("volume");
   gtk_button_set_relief(GTK_BUTTON(volume_button), GTK_RELIEF_NONE);
   gtk_widget_set_tooltip_text(volume_button, "Show or hide Volume");
   g_signal_connect(volume_button, "clicked", G_CALLBACK(status_volume_clicked), NULL);
   gtk_widget_set_margin_start(volume_button, 0);
   gtk_widget_set_margin_end(volume_button, 0);
   /* Volume and clock join the fixed right cluster; gui_init() adds Quit once after chat_init(). */
   /* RX/TX text expands after connection (especially with RTP rates). Keep it inside the left toolbar's horizontal clipping viewport: it must never increase
    * the width of the fixed clock/Quit cluster. */
   gtk_widget_set_valign(network_row, GTK_ALIGN_CENTER);
   gtk_box_pack_end(GTK_BOX(rr_main_toolbar), network_row, FALSE, FALSE, 0);

   GtkWidget *toolbar_right = g_object_get_data(G_OBJECT(main_window), "rr-main-toolbar-right");
   GtkWidget *status_clock = gtk_clock_status_new();

   if (GTK_IS_BOX(toolbar_right)) {
      /* Compact right status cluster remains visible regardless of the clipped, variable-width room toolbar. */
      gtk_box_pack_start(GTK_BOX(toolbar_right), volume_button, FALSE, FALSE, 0);

      if (status_clock) {
         gtk_widget_set_valign(status_clock, GTK_ALIGN_CENTER);
         gtk_box_pack_start(GTK_BOX(toolbar_right), status_clock, FALSE, FALSE, 0);
      }

      gtk_widget_show_all(toolbar_right);
   } else {
      /* Fallback for alternative frontends without the split toolbar. */
      gtk_box_pack_end(GTK_BOX(rr_main_toolbar), volume_button, FALSE, FALSE, 0);

      if (status_clock) {
         gtk_box_pack_end(GTK_BOX(rr_main_toolbar), status_clock, FALSE, FALSE, 0);
      }
   }
   g_object_add_weak_pointer(G_OBJECT(status_network_label), (gpointer *)&status_network_label);
   g_timeout_add_seconds(1, status_network_tick, NULL);
   status_network_tick(NULL);
   g_timeout_add_seconds(1, vfo_locator_tick, NULL);
   g_timeout_add_seconds(1, room_vfo_title_tick, NULL);
   vfo_locator_tick(NULL);
   event_emit_message(&(rr_event_message_t){.name = RRCLIENT_AUDIO_SNAPSHOT_REQUEST});
   if (!extra_vfo_timer) extra_vfo_timer = g_timeout_add_seconds(1, extra_vfo_tick, NULL);
   g_signal_connect_after(main_notebook, "switch-page", G_CALLBACK(gtk_chat_select_tab), NULL);
   userlist_redraw_gtk();

   return false;
}

static void gtk_chat_parse_origin(void *message) {
   parse_chat_input_real(message);
}

struct gtk_chat_input_check {
   const char *text;
   bool blocked;
};
static void gtk_chat_check_origin(void *data) {
   struct gtk_chat_input_check *check = data;
   check->blocked = rrclient_chat_input_blocked(check->text);
}

bool parse_chat_input_gtk(GtkButton *button, gpointer entry) {
   const char *profile = g_object_get_data(G_OBJECT(entry), "rr-server-name");
   if (!profile || !*profile) {
      profile = rrclient_selected_server();
   }
   const gchar *text = gtk_entry_get_text(GTK_ENTRY(entry));
   const char *entry_room = g_object_get_data(G_OBJECT(entry), "rr-room-name");
   rrconn_t *connection = profile && *profile ? rrclient_connection_find(profile) : NULL;
   if (profile && *profile && !connection && text && *text && *text != '/') {
      ui_print("status", "Selected server is disconnected; draft retained");
      return true;
   }
   struct gtk_chat_input_check check = {.text = text};

   if (entry_room) {
      rrclient_input_dispatch(connection, *entry_room ? entry_room : NULL, gtk_chat_check_origin, &check);
   } else {
      rrclient_input_dispatch(connection, NULL, gtk_chat_check_origin, &check);
   }

   if (check.blocked) {
      ui_print(entry_room ? entry_room : gtk_chat_current_room(), "Room is OFFLINE; draft retained");

      return true;
   }

   if (text && *text) {
      // Copy before clearing/dispatch: commands may change tabs or destroy
      // the originating entry. Never retain GtkEntry's borrowed text pointer.
      char *message = gtk_chat_serialize_entry(GTK_WIDGET(entry));
      GPtrArray *lines;
      GtkInputHistory *history = entry_history(GTK_WIDGET(entry), &lines);

      // PARITY: browser chat_history_add() in js/webui.chat.completion.js;
      // TUI history is owned by librustyaxe/tui.keys.c. Shared is the default.
      if (lines && (!lines->len || strcmp(g_ptr_array_index(lines, lines->len - 1), text))) {
         if (lines->len >= HISTORY_LINES) {
            g_ptr_array_remove_index(lines, 0);
         }
         g_ptr_array_add(lines, g_strdup(message));
      }
      history->index = -1;
      g_clear_pointer(&history->draft, g_free);
      gtk_entry_set_text(GTK_ENTRY(entry), "");
      GtkFormatState *format = gtk_chat_format_state(GTK_WIDGET(entry));
      g_ptr_array_set_size(format->undo, 0);
      g_ptr_array_set_size(format->redo, 0);
      g_object_set_data(G_OBJECT(entry), "rr-color-active", NULL);
      gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(entry), "rr-color-popover")));
      /* The entry owns the destination. Focus, incoming traffic and notebook reordering may change the selected page while its callback runs. */
      char *room = g_strdup(entry_room);

      if (entry_room) {
         rrclient_input_dispatch(connection, room && *room ? room : NULL, gtk_chat_parse_origin, message);
      } else {
         rrclient_input_dispatch(connection, NULL, gtk_chat_parse_origin, message);
      }
      g_free(room);
      g_free(message);
   }

   return false;
}
