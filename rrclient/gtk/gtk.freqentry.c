//
// rrclient/gtk/gtk.freqentry.c: Modulation mode/width widget
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <librustyaxe/dict.h>
#include <librustyaxe/logger.h>
#include <rrclient/gtk/gtk.core.h>
#include <rrclient/gtk/gtk.chat.h>
#include <rrclient/vfo.h>
#include <rrclient/media.h>
#include <rrclient/local.bridge.h>
#include <rrclient/rooms.h>
#include <rrclient/ui.h>
#include <rrclient/gtk/gtk.freqentry.h>

#define MAX_DIGITS 10
extern dict *cfg;
extern time_t now;

extern bool ws_send_freq_cmd(rrconn_t *cptr, const char *vfo, long freq);

// XXX: This should be made less ugly; we need to block CAT polling momentarily when widget
// XXX: is actively being changed, so the server and client aren't fighting each other
extern time_t poll_block_expire, poll_block_delay;

// Timestamp of the last freq command sent by the entry; vfo_update_ui()
// suppresses freq updates for a couple seconds after a local send, since
// the server's poll echo may still carry the pre-change frequency.
time_t freqentry_last_send = 0;

// This should be private. Use the accessor functions below in Public API
struct _GtkFreqEntry {
   GtkBox parent_instance;

   GtkWidget **digits;
   GtkWidget **up_buttons;
   GtkWidget **down_buttons;
   int num_digits;

   double scroll_divider;
   unsigned long freq;
   unsigned long prev_freq;
   gboolean editing;
   gboolean updating_digits;
   guint digit_hold_source;
   int digit_hold_index;
   gboolean digit_hold_fired;

   int last_focused_idx;
   double scroll_accum_y;
   double scroll_accum_x;
   GtkFreqTuneFunc tune_callback;
   void *tune_user;
};
void gtk_freq_entry_set_tune_callback(GtkFreqEntry *fe, GtkFreqTuneFunc fn, void *user) {
   if (!fe) {
      return;
   }
   fe->tune_callback = fn;
   fe->tune_user = user;
}

G_DEFINE_TYPE(GtkFreqEntry, gtk_freq_entry, GTK_TYPE_BOX)
enum { PROP_0, PROP_NUM_DIGITS, N_PROPERTIES };

static GParamSpec *obj_properties[N_PROPERTIES] = {
   NULL,
};

static void gtk_freq_entry_set_property(GObject *object, guint property_id, const GValue *value, GParamSpec *pspec);
static void gtk_freq_entry_get_property(GObject *object, guint property_id, GValue *value, GParamSpec *pspec);

int gtk_freq_entry_num_digits(GtkFreqEntry *fi) {
   if (!fi) {
      return -1;
   }

   return fi->num_digits;
}

bool gtk_freq_entry_focus_digit(GtkFreqEntry *fi, int digit) {
   if (!fi) {
      return NULL;
   }

   if (digit < 0 || digit >= fi->num_digits) {
      return true;
   }
   gtk_widget_grab_focus(GTK_WIDGET(fi->digits[digit]));

   return false;
}

static inline gpointer cast_func_to_gpointer(void (*f)(GtkToggleButton *, gpointer)) {
   if (!f) {
      return NULL;
   }
   union {
      void (*func)(GtkToggleButton *, gpointer);
      gpointer ptr;
   } u = {.func = f};

   return u.ptr;
}

gulong freq_changed_handler_id;

// fwd decl
static void freqentry_finalize(GtkFreqEntry *fe);

static GtkWidget *get_prev_widget(GtkWidget *widget) {
   if (!widget) {
      return NULL;
   }
   GtkWidget *parent = gtk_widget_get_parent(widget);

   if (!GTK_IS_CONTAINER(parent)) {
      return NULL;
   }
   GList *children = gtk_container_get_children(GTK_CONTAINER(parent));

   for (GList *l = children; l != NULL; l = l->next) {
      if (l->data == widget) {
         GtkWidget *prev = (l->prev) ? l->prev->data : NULL;
         g_list_free(children);

         return prev;
      }
   }

   g_list_free(children);

   return NULL;
}

static GtkWidget *get_next_widget(GtkWidget *widget) {
   if (!widget) {
      return NULL;
   }
   GtkWidget *parent = gtk_widget_get_parent(widget);

   if (!GTK_IS_CONTAINER(parent)) {
      return NULL;
   }
   GList *children = gtk_container_get_children(GTK_CONTAINER(parent));

   for (GList *l = children; l != NULL; l = l->next) {
      if (l->data == widget) {
         GtkWidget *next = (l->next) ? l->next->data : NULL;
         g_list_free(children);

         return next;
      }
   }

   g_list_free(children);

   return NULL;
}

/* Change a decimal place in one transaction. Recursive button/key events used to finalize intermediate carry states (e.g. 7999 -> 8999). */
static unsigned long freqentry_read_value(GtkFreqEntry *fe);
/* Zero the selected place and every less significant digit in one tune,
 * rather than sending one frequency command for each GtkEntry. */
static void freqentry_clear_from(GtkFreqEntry *fe, int idx) {
   if (!fe || idx < 0 || idx >= fe->num_digits) {
      return;
   }
   unsigned long divisor = 1;
   for (int i = idx; i < fe->num_digits; i++) {
      divisor *= 10;
   }
   unsigned long old = freqentry_read_value(fe);
   unsigned long value = (old / divisor) * divisor;
   fe->updating_digits = TRUE;
   gtk_freq_entry_set_value(fe, value);
   fe->updating_digits = FALSE;
   fe->editing = TRUE;
   if (!fe->tune_callback) poll_block_expire = now + 1;
   freqentry_finalize(fe);
}
static gboolean freqentry_hold_timeout(gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   fe->digit_hold_source = 0;
   if (fe->digit_hold_index >= 0) {
      fe->digit_hold_fired = TRUE;
      freqentry_clear_from(fe, fe->digit_hold_index);
   }
   return G_SOURCE_REMOVE;
}
static void freqentry_hold_cancel(GtkFreqEntry *fe) {
   if (fe->digit_hold_source) {
      g_source_remove(fe->digit_hold_source);
      fe->digit_hold_source = 0;
   }
   fe->digit_hold_index = -1;
}
static void freqentry_destroy(GtkWidget *widget, gpointer unused) {
   (void)unused;
   freqentry_hold_cancel(GTK_FREQ_ENTRY(widget));
}
static void freqentry_bump_digit(GtkFreqEntry *fe, int idx, int delta) {
   if (!fe || idx < 0 || idx >= fe->num_digits || !delta) {
      return;
   }

   unsigned long place = 1, limit = 1;

   for (int i = 0; i < fe->num_digits; ++i) {
      limit *= 10;

      if (i < fe->num_digits - idx - 1) {
         place *= 10;
      }
   }

   unsigned long value = freqentry_read_value(fe);
   unsigned long previous = value;

   if (delta > 0) {
      if (value > limit - 1 - place) {
         return; /* no overflow */
      }
      value += place;
   } else {
      if (value < place) {
         return; /* no underflow */
      }
      value -= place;
   }
   /* Updating individual GtkEntries can invoke focus/changed handlers. Never allow any such nested callback to finalize a partial carry. */
   fe->updating_digits = true;
   gtk_freq_entry_set_value(fe, value);
   fe->updating_digits = false;
   unsigned long displayed = freqentry_read_value(fe);

   if (displayed != value) {
      Log(LOG_WARN, "gtk.freqentry", "digit bump display mismatch: %lu -> %lu (idx=%d delta=%d)", value, displayed, idx, delta);

      return;
   }
   Log(LOG_DEBUG, "gtk.freqentry", "digit bump: %lu -> %lu (digit=%d step=%d)", previous, value, idx, delta);
   fe->editing = true;
   if (!fe->tune_callback) poll_block_expire = now + 1;
   freqentry_finalize(fe);
}

static gboolean on_freqentry_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer user_data) {
   if (!user_data) {
      return FALSE;
   }
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);

   // Find focused digit
   int idx = -1;

   for (int i = 0; i < fe->num_digits; i++) {
      if (gtk_widget_has_focus(fe->digits[i])) {
         idx = i;
         break;
      }
   }

   if (idx < 0) {
      return FALSE; // no digit focused, let event propagate
   }

   int delta = 0;

   if (event->direction == GDK_SCROLL_UP) {
      delta = 1;
   } else if (event->direction == GDK_SCROLL_DOWN) {
      delta = -1;
   } else if (event->direction == GDK_SCROLL_SMOOTH) {
      fe->scroll_accum_y += event->delta_y;

      if (fe->scroll_accum_y <= -fe->scroll_divider) {
         delta = 1;
         fe->scroll_accum_y += fe->scroll_divider;
      } else if (fe->scroll_accum_y >= fe->scroll_divider) {
         delta = -1;
         fe->scroll_accum_y -= fe->scroll_divider;
      }
   }

   if (delta != 0) {
      freqentry_bump_digit(fe, idx, delta);

      return TRUE;
   }

   return FALSE;
}

static gboolean on_digit_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data) {
   if (!widget || !user_data) {
      return FALSE;
   }
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   GtkEntry *entry = GTK_ENTRY(widget);
   /* Keyboard input supersedes a pending mouse hold. */
   freqentry_hold_cancel(fe);

   int idx = -1;

   for (int i = 0; i < fe->num_digits; i++) {
      if (fe->digits[i] == GTK_WIDGET(entry)) {
         idx = i;
         break;
      }
   }

   if (idx < 0) {
      return FALSE;
   }

   /* Num Lock generates KP_0..KP_9, not the ordinary digit keyvals. Normalize both so the one-character entries and focus advance behave identically for the
    * main keyboard and numeric keypad. */
   int digit = -1;

   if (event->keyval >= GDK_KEY_0 && event->keyval <= GDK_KEY_9) {
      digit = (int)(event->keyval - GDK_KEY_0);
   } else if (event->keyval >= GDK_KEY_KP_0 && event->keyval <= GDK_KEY_KP_9) {
      digit = (int)(event->keyval - GDK_KEY_KP_0);
   }

   if (event->keyval == GDK_KEY_Delete || event->keyval == GDK_KEY_KP_Delete) {
      freqentry_clear_from(fe, idx);

      return TRUE;
   } else if (event->keyval == GDK_KEY_BackSpace || event->keyval == GDK_KEY_Left || event->keyval == GDK_KEY_KP_Left) {
      int prev = (idx == 0) ? fe->num_digits - 1 : idx - 1;
      gtk_widget_grab_focus(fe->digits[prev]);
      gtk_editable_set_position(GTK_EDITABLE(fe->digits[prev]), -1);
      gtk_editable_select_region(GTK_EDITABLE(fe->digits[prev]), 0, -1);

      return TRUE;
   } else if (event->keyval == GDK_KEY_Right || event->keyval == GDK_KEY_KP_Right) {
      int next = (idx == fe->num_digits - 1) ? 0 : idx + 1;
      gtk_widget_grab_focus(fe->digits[next]);
      gtk_editable_set_position(GTK_EDITABLE(fe->digits[next]), -1);
      gtk_editable_select_region(GTK_EDITABLE(fe->digits[next]), 0, -1);

      return TRUE;
   } else if (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_KP_Up || event->keyval == GDK_KEY_plus || event->keyval == GDK_KEY_KP_Add) {
      freqentry_bump_digit(fe, idx, +1);

      return TRUE;
   } else if (event->keyval == GDK_KEY_Down || event->keyval == GDK_KEY_KP_Down || event->keyval == GDK_KEY_minus || event->keyval == GDK_KEY_KP_Subtract) {
      freqentry_bump_digit(fe, idx, -1);

      return TRUE;
   } else if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) {
      if (!fe->tune_callback) poll_block_expire = 0;

      return TRUE;
   } else if (event->keyval == GDK_KEY_Tab || event->keyval == GDK_KEY_ISO_Left_Tab) {
      if (!is_widget_or_descendant_focused(GTK_WIDGET(fe))) {
         return FALSE; /* ignore if focus is outside fe */
      }
      Log(LOG_DEBUG, "gtk.freqentry", "On Key down: %s", (event->state & GDK_SHIFT_MASK) ? "LeftTab" : "Tab");

      GtkDirectionType direction = (event->state & GDK_SHIFT_MASK) ? GTK_DIR_TAB_BACKWARD : GTK_DIR_TAB_FORWARD;
      GtkWidget *parent = gtk_widget_get_parent(GTK_WIDGET(fe));

      if (event->state & GDK_SHIFT_MASK) {
         gtk_widget_grab_focus(chat_entry);
      } else {
         gtk_widget_grab_focus(mode_combo);
      }

      return TRUE;
   } else if (digit >= 0) {
      char c = (char)('0' + digit);
      char buf[2] = {c, 0};

      // Zero is a place-clearing operation, including all digits to the
      // right; other numeric keys still replace only their own place.
      if (digit == 0) {
         freqentry_clear_from(fe, idx);
      } else {
         gtk_entry_set_text(entry, buf);
      }

      // Move focus to next entry
      if (idx + 1 < fe->num_digits) {
         gtk_widget_grab_focus(fe->digits[idx + 1]);
      }
      if (!fe->tune_callback) poll_block_expire = now + 1;
      freqentry_finalize(fe);

      // Prevent default GTK insertion
      return TRUE;
   }

   return FALSE; // Let GTK handle other keys
}

static unsigned long freqentry_read_value(GtkFreqEntry *fe) {
   if (!fe) {
      return 0;
   }
   char buf[MAX_DIGITS + 1] = {0};

   // Concatenate digits into a buffer
   for (int i = 0; i < fe->num_digits; i++) {
      const char *text = gtk_entry_get_text(GTK_ENTRY(fe->digits[i]));
      buf[i] = (text && *text >= '0' && *text <= '9') ? *text : '0';
   }

   unsigned long freq = strtoul(buf, NULL, 10);

   return freq;
}

static void freqentry_finalize(GtkFreqEntry *fe) {
   if (!fe || !fe->editing || fe->updating_digits) {
      return;
   }
   unsigned long freq = freqentry_read_value(fe);

   if (freq > 0 && fe->freq != freq) {
      Log(LOG_CRAZY, "gtk.freqentry", "finalize: %lu (prev %lu)", freq, fe->freq);
      char vfo[2] = {vfo_state_get_active(), '\0'};
      const char *room = gtk_chat_controls_room();

      bool bound_local = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(fe), "rr-local-sdr-vfo")) != 0;
      bool local_room = room && !g_ascii_strcasecmp(room, "&local-sdr");
      /* Never infer a local VFO from the absence of a server connection:
       * commands must explicitly target the local room or a bound panel. */
      bool local_only = bound_local || local_room;
      bool sent = false;

      if (fe->tune_callback) {
         sent = fe->tune_callback(freq, fe->tune_user);
      } else if (rrclient_media_sdr_vfo(room, NULL, 0, NULL, NULL, NULL)) {
         sent = freq <= UINT32_MAX ? rrclient_media_sdr_tune(room, (uint32_t)freq, NULL) : false;
      } else if (local_only) {
         sent = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_FREQUENCY, 0, freq, NULL);
      } else {
         sent = ws_send_freq_cmd_in_room(rrclient_active_connection(), vfo, freq, room);
      }

      if (!sent) {
         if (fe->tune_callback) fe->editing = false;
         Log(LOG_WARN, "gtk.freqentry", "Unable to send VFO %s frequency %lu Hz for room %s", vfo, freq, room ? room : "(none)");

         return;
      }
      fe->prev_freq = fe->freq;
      fe->freq = freq;
      fe->editing = false;
      // The rig takes a moment to apply the change; the next poll echo may
      // still carry the OLD frequency. Suppress UI updates briefly so the
      // entry doesn't get stomped back to the stale value.
      if (!fe->tune_callback) freqentry_last_send = now;
   }
}

static void on_button_clicked(GtkButton *button, gpointer user_data) {
   if (!user_data) {
      return;
   }
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "digit-index"));
   int delta = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "digit-delta"));
   freqentry_bump_digit(fe, idx, delta);
}

static void on_freq_digit_activate(GtkWidget *entry, gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);

   if (!fe) {
      return;
   }
   if (!fe->tune_callback) poll_block_expire = now + 3;
   freqentry_finalize(fe);
}

static gboolean on_freq_focus_in(GtkWidget *entry, GdkEventFocus *event, gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);

   if (!fe) {
      return FALSE;
   }
   gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);

   if (!fe->updating_digits) {
      fe->editing = true;
   }

   for (int i = 0; i < fe->num_digits; i++) {
      if (fe->digits[i] == entry) {
         fe->last_focused_idx = i;
         break;
      }
   }

   return FALSE;
}

/* Individual digit entries lose focus as the operator tabs across the
 * frequency. Defer the focus check until GTK has assigned the new focus,
 * otherwise crossing digits would prematurely release the debounce. */
static gboolean freqentry_focus_left_idle(gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(fe));
   GtkWidget *focused = GTK_IS_WINDOW(top) ? gtk_window_get_focus(GTK_WINDOW(top)) : NULL;
   if (focused && (focused == GTK_WIDGET(fe) || gtk_widget_is_ancestor(focused, GTK_WIDGET(fe)))) {
      return G_SOURCE_REMOVE;
   }
   fe->editing = FALSE;
   freqentry_hold_cancel(fe);
   /* Do not clear the pending tune's echo guard on blur. Switching to
    * another application causes this focus-out, often before the remote
    * CAT/bridge acknowledgement arrives. The next stale poll must not
    * repaint the previous frequency. The guard ends on observed ACK,
    * timeout or an explicit VFO/room selection change. */
   return G_SOURCE_REMOVE;
}

static gboolean on_freq_focus_out(GtkWidget *entry, GdkEventFocus *event, gpointer user_data) {
   (void)entry;
   (void)event;
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   if (!fe) {
      return FALSE;
   }
   /* Preserve the existing commit-on-blur behavior before releasing edit
    * state. An idle check distinguishes leaving the widget from changing
    * focus between its digit entries. */
   if (!fe->tune_callback) poll_block_expire = now + 1;
   freqentry_finalize(fe);
   g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, freqentry_focus_left_idle, g_object_ref(fe), g_object_unref);
   return FALSE;
}

static gboolean reset_entry_selection(gpointer data) {
   GtkWidget *entry = GTK_WIDGET(data);

   if (!entry) {
      return G_SOURCE_REMOVE;
   }
   gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
   gtk_editable_set_position(GTK_EDITABLE(entry), -1);

   return G_SOURCE_REMOVE;
}

static gboolean select_all_idle(GtkWidget *entry) {
   if (!entry) {
      return G_SOURCE_REMOVE;
   }
   gtk_widget_grab_focus(entry);
   gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);

   return G_SOURCE_REMOVE;
}

static gboolean on_freq_digit_button(GtkWidget *entry, GdkEventButton *event, gpointer user_data) {
   if (!event || !entry) {
      return FALSE;
   }

   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
   if (!fe || event->button != 1) {
      return FALSE;
   }
   if (event->type == GDK_2BUTTON_PRESS) {
      freqentry_hold_cancel(fe);
      int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "digit-index"));
      freqentry_clear_from(fe, idx);
      g_idle_add_full(G_PRIORITY_HIGH_IDLE, (GSourceFunc)select_all_idle, g_object_ref(entry), g_object_unref);
      return TRUE;
   }
   if (event->type == GDK_BUTTON_PRESS) {
      freqentry_hold_cancel(fe);
      fe->digit_hold_index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "digit-index"));
      fe->digit_hold_fired = FALSE;
      fe->digit_hold_source = g_timeout_add_full(G_PRIORITY_DEFAULT, 650, freqentry_hold_timeout, g_object_ref(fe), g_object_unref);
   }
   return FALSE;
}
static gboolean on_freq_digit_release(GtkWidget *entry, GdkEventButton *event, gpointer user_data) {
   (void)entry;
   if (event && event->button == 1) {
      GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);
      gboolean fired = fe->digit_hold_fired;
      freqentry_hold_cancel(fe);
      fe->digit_hold_fired = FALSE;
      return fired;
   }
   return FALSE;
}

static gboolean on_toplevel_scroll(GtkWidget *toplevel, GdkEventScroll *event, gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);

   if (!fe) {
      return FALSE;
   }
   int idx = fe->last_focused_idx;

   if (idx < 0) {
      return FALSE;
   }
   int step = 0;

   if (event->direction == GDK_SCROLL_UP) {
      step = +1;
   } else if (event->direction == GDK_SCROLL_DOWN) {
      step = -1;
   } else if (event->direction == GDK_SCROLL_SMOOTH) {
      fe->scroll_accum_y += event->delta_y;

      if (fe->scroll_accum_y <= -1.0) {
         step = +1;
         fe->scroll_accum_y = 0.0;
      } else if (fe->scroll_accum_y >= 1.0) {
         step = -1;
         fe->scroll_accum_y = 0.0;
      }
   }

   if (step != 0) {
      freqentry_bump_digit(fe, idx, step);

      return TRUE;
   }

   return FALSE;
}

static void on_freqentry_realize(GtkWidget *widget, gpointer user_data) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(user_data);

   if (!fe) {
      return;
   }
   // Hook up scroll events
   //   g_signal_connect(GTK_WIDGET(fe), "scroll-event",
   // G_CALLBACK(on_toplevel_scroll), fe);
}

//// Constructor
static void gtk_freq_entry_class_init(GtkFreqEntryClass *class) {
   GObjectClass *object_class = G_OBJECT_CLASS(class);

   object_class->set_property = gtk_freq_entry_set_property;
   object_class->get_property = gtk_freq_entry_get_property;

   obj_properties[PROP_NUM_DIGITS] = g_param_spec_int("num-digits", "Number of digits", "Number of digit entry fields shown in the widget", 1, /* minimum */
                                                      MAX_DIGITS,                                                                              /* maximum */
                                                      MAX_DIGITS,                                                                              /* default */
                                                      G_PARAM_READWRITE | G_PARAM_CONSTRUCT);

   g_object_class_install_property(object_class, PROP_NUM_DIGITS, obj_properties[PROP_NUM_DIGITS]);
}

static void gtk_freq_entry_set_property(GObject *object, guint property_id, const GValue *value, GParamSpec *pspec) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(object);

   switch (property_id) {
      case PROP_NUM_DIGITS: {
         fe->num_digits = g_value_get_int(value);

         if (fe->num_digits > MAX_DIGITS) {
            fe->num_digits = MAX_DIGITS;
         } else if (fe->num_digits < 1) {
            fe->num_digits = 1;
         }
         break;
      }
      default: {
         G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
         break;
      }
   }
}

static void gtk_freq_entry_get_property(GObject *object, guint property_id, GValue *value, GParamSpec *pspec) {
   GtkFreqEntry *fe = GTK_FREQ_ENTRY(object);

   switch (property_id) {
      case PROP_NUM_DIGITS: {
         g_value_set_int(value, fe->num_digits);
         break;
      }
      default: {
         G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
         break;
      }
   }
}

GtkWidget *gtk_freq_entry_new(int num_digits) {
   if (num_digits > MAX_DIGITS || num_digits <= 0) {
      num_digits = MAX_DIGITS;
   }
   // Pass num_digits via construct property
   GtkFreqEntry *fe = g_object_new(GTK_TYPE_FREQ_ENTRY, "num-digits", num_digits, NULL);

   return GTK_WIDGET(fe);
}

void gtk_freq_entry_init(GtkFreqEntry *fe) {
   if (!fe) {
      return;
   }
   gtk_orientable_set_orientation(GTK_ORIENTABLE(fe), GTK_ORIENTATION_HORIZONTAL);

   const char *gsd_s = cfg_get("ui.freqentry.scroll-divider");
   double global_scroll_divider = 1.0;
   float gsd_f = 1.0;

   if (gsd_s) {
      gsd_f = atof(gsd_s);
      global_scroll_divider = (double)gsd_f;

      Log(LOG_DEBUG, "gtk.freqentry", "scroll divider: %f", gsd_f);
   } else {
      Log(LOG_WARN, "gtk.freqentry", "ui.freqentry.scroll-divider should be set for proper operation");
   }

   // Default values
   if (fe->num_digits <= 0) {
      fe->num_digits = MAX_DIGITS;
   }
   // set default field to the lowest value digit
   fe->last_focused_idx = (fe->num_digits - 1);
   fe->scroll_accum_y = 0.0;
   fe->scroll_accum_x = 0.0;
   fe->scroll_divider = (global_scroll_divider ? global_scroll_divider : 1.0);
   fe->editing = false;
   fe->digit_hold_index = -1;
   g_signal_connect(fe, "destroy", G_CALLBACK(freqentry_destroy), NULL);

   // Allocate arrays
   fe->digits = g_new0(GtkWidget *, fe->num_digits);
   fe->up_buttons = g_new0(GtkWidget *, fe->num_digits);
   fe->down_buttons = g_new0(GtkWidget *, fe->num_digits);

   for (int i = 0; i < fe->num_digits; i++) {
      // Add a separator before this digit when there are 3 digits
      // remaining to the right, and we're not at the first digit.
      if (i > 0 && (fe->num_digits - i) % 3 == 0) {
         GtkWidget *sep = gtk_label_new(" ");
         gtk_box_pack_start(GTK_BOX(fe), sep, FALSE, FALSE, 4);
      }

      GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

      GtkWidget *up_button = gtk_button_new_with_label("+");
      gtk_widget_set_can_focus(up_button, FALSE);
      g_object_set_data(G_OBJECT(up_button), "digit-index", GINT_TO_POINTER(i));
      g_object_set_data(G_OBJECT(up_button), "digit-delta", GINT_TO_POINTER(1));

      GtkWidget *entry = gtk_entry_new();
      gtk_entry_set_max_length(GTK_ENTRY(entry), 1);
      gtk_entry_set_width_chars(GTK_ENTRY(entry), 1);
      gtk_entry_set_alignment(GTK_ENTRY(entry), 0.5);
      gtk_widget_set_size_request(entry, 20, 30);
      // Font (monospace) comes from the .freq-digit CSS class in [gtk-css]
      gtk_widget_set_name(entry, "freq-digit");
      gtk_entry_set_text(GTK_ENTRY(entry), "0"); // start zeroed
      g_object_set_data(G_OBJECT(entry), "digit-index", GINT_TO_POINTER(i));
      gtk_widget_add_events(entry, GDK_BUTTON_RELEASE_MASK);

      GtkWidget *down_button = gtk_button_new_with_label("-");
      gtk_widget_set_can_focus(down_button, FALSE);
      g_object_set_data(G_OBJECT(down_button), "digit-index", GINT_TO_POINTER(i));
      g_object_set_data(G_OBJECT(down_button), "digit-delta", GINT_TO_POINTER(-1));

      // Font (monospace) for the +/- buttons comes from the freq-digit
      // widget name selector in [gtk-css]
      gtk_widget_set_name(up_button, "freq-digit-button");
      gtk_widget_set_name(down_button, "freq-digit-button");

      /* Use matched GTK theme foreground/background colors in every state. */

      gtk_box_pack_start(GTK_BOX(vbox), up_button, TRUE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(vbox), entry, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(vbox), down_button, TRUE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(fe), vbox, FALSE, FALSE, 0);
      gtk_widget_show_all(vbox);

      fe->digits[i] = entry;
      fe->up_buttons[i] = up_button;
      fe->down_buttons[i] = down_button;

      g_signal_connect(up_button, "clicked", G_CALLBACK(on_button_clicked), fe);
      g_signal_connect(down_button, "clicked", G_CALLBACK(on_button_clicked), fe);
      g_signal_connect(entry, "key-press-event", G_CALLBACK(on_digit_key_press), fe);
      g_signal_connect(entry, "activate", G_CALLBACK(on_freq_digit_activate), fe);
      g_signal_connect(entry, "focus-in-event", G_CALLBACK(on_freq_focus_in), fe);
      g_signal_connect(entry, "focus-out-event", G_CALLBACK(on_freq_focus_out), fe);
      g_signal_connect(entry, "button-press-event", G_CALLBACK(on_freq_digit_button), fe);
      g_signal_connect(entry, "button-release-event", G_CALLBACK(on_freq_digit_release), fe);
      g_signal_connect(GTK_WIDGET(fe), "realize", G_CALLBACK(on_freqentry_realize), fe);
   }

   // XXX: what is this about?
   gtk_widget_add_events(GTK_WIDGET(fe), GDK_SCROLL_MASK);
   //   gtk_widget_add_events(GTK_WIDGET(fe), GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
   g_signal_connect(fe, "scroll-event", G_CALLBACK(on_freqentry_scroll), fe);
}

void gtk_freq_entry_set_value(GtkFreqEntry *fe, guint64 freq) {
   if (!fe) {
      return;
   }

   /* Assume digits are 0-9 and freq fits in num_digits */
   for (int i = fe->num_digits - 1; i >= 0; i--) {
      int digit = freq % 10;
      char digit_text[] = {'0' + digit, 0};

      if (strcmp(gtk_entry_get_text(GTK_ENTRY(fe->digits[i])), digit_text)) {
         gtk_entry_set_text(GTK_ENTRY(fe->digits[i]), digit_text);
      }
      freq /= 10;
   }
}

unsigned long gtk_freq_entry_get_value(GtkFreqEntry *fe) {
   if (!fe) {
      return 0;
   }
   char buf[MAX_DIGITS + 1] = {0};

   for (int i = 0; i < fe->num_digits; i++) {
      const char *text = gtk_entry_get_text(GTK_ENTRY(fe->digits[i]));
      buf[i] = (text[0] >= '0' && text[0] <= '9') ? text[0] : '0';
   }

   return strtoul(buf, NULL, 10);
}

void gtk_freq_entry_set_unavailable(GtkFreqEntry *fe) {
   if (!fe) {
      return;
   }
   /* An armed long-press must not tune the next assigned receiver. */
   freqentry_hold_cancel(fe);
   fe->scroll_accum_y = 0;

   for (int i = 0; i < fe->num_digits; i++) {
      if (strcmp(gtk_entry_get_text(GTK_ENTRY(fe->digits[i])), "-")) {
         gtk_entry_set_text(GTK_ENTRY(fe->digits[i]), "-");
      }
   }

   fe->freq = fe->prev_freq = 0;
   fe->editing = false;
}

void gtk_freq_entry_set_frequency(GtkFreqEntry *fe, unsigned long freq) {
   if (!fe || fe->num_digits <= 0) {
      return;
   }
   // Convert frequency to string with leading zeros
   char buf[MAX_DIGITS + 1];
   snprintf(buf, sizeof(buf), "%0*lu", fe->num_digits, freq);

   for (int i = 0; i < fe->num_digits; i++) {
      char digit_buf[2] = {buf[i], 0};

      if (strcmp(gtk_entry_get_text(GTK_ENTRY(fe->digits[i])), digit_buf)) {
         gtk_entry_set_text(GTK_ENTRY(fe->digits[i]), digit_buf);
      }
   }

   fe->freq = freq;
   fe->prev_freq = freq;
   fe->editing = false;
}

unsigned long gtk_freq_entry_get_frequency(GtkFreqEntry *fe) {
   if (!fe) {
      return 0;
   }

   return fe->freq;
}

bool gtk_freq_entry_is_editing(GtkFreqEntry *fe) {
   if (!fe) {
      return false;
   }

   return fe->editing;
}

GtkWidget *gtk_freq_entry_last_touched_digit(GtkFreqEntry *fe) {
   if (!fe) {
      Log(LOG_DEBUG, "gtk.freqentry", "gtk_freq_entry_get_last_touched_digit: fi == NULL! :(");

      return NULL;
   }
   int last_focused_idx = fe->last_focused_idx;

   if (last_focused_idx > 0) {
      Log(LOG_DEBUG, "gtk.freqentry", "gtk_freq_entry_get_last_touched_digit: returning idx %d @ <%p>", last_focused_idx, fe->digits[last_focused_idx]);

      return GTK_WIDGET(fe->digits[last_focused_idx]);
   }
   Log(LOG_DEBUG, "gtk.freqentry", "gtk_freq_entry_get_last_touched_digit: No return: %d", last_focused_idx);

   return NULL;
}
