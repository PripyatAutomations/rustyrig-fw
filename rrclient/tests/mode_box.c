// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include <assert.h>
#include "rrclient/gtk/gtk.mode-box.c"

bool dying, restarting;
time_t now;
rrconn_t *ws_conn;
int cfg_ui_edit_delay;

/* No connected server or local SDR in this widget-only fixture. */
bool rrclient_media_sdr_vfo(const char *room, char *slice, size_t capacity, uint32_t *frequency, uint32_t *center, const char **mode) {
   (void)room;
   (void)slice;
   (void)capacity;
   (void)frequency;
   (void)center;
   (void)mode;
   return false;
}
bool rrclient_media_sdr_tune(const char *room, uint32_t frequency, const char *mode) {
   (void)room;
   (void)frequency;
   (void)mode;
   assert(!"unexpected SDR tuning in mode widget test");
   return false;
}

rrconn_t *rrclient_active_connection(void) {
   return ws_conn;
}
const char *gtk_chat_controls_room(void) {
   return gtk_chat_current_room();
}
bool rrclient_local_bridge_request_tune(rr_local_tune_kind_t kind, char vfo, uint64_t hz, const char *value) {
   (void)kind;
   (void)vfo;
   (void)hz;
   (void)value;
   assert(!"unexpected local SDR tuning in mode widget test");
   return false;
}
void set_combo_box_text_active_by_string(GtkComboBoxText *combo, const char *text) {
   GtkTreeModel *model = gtk_combo_box_get_model(GTK_COMBO_BOX(combo));
   GtkTreeIter iter;
   if (!gtk_tree_model_get_iter_first(model, &iter)) {
      return;
   }
   int index = 0;
   do {
      char *label = NULL;
      gtk_tree_model_get(model, &iter, 0, &label, -1);
      bool match = label && !strcmp(label, text);
      g_free(label);
      if (match) {
         gtk_combo_box_set_active(GTK_COMBO_BOX(combo), index);
         return;
      }
      index++;
   } while (gtk_tree_model_iter_next(model, &iter));
}
static unsigned mode_sends, width_sends;
char vfo_state_get_active(void) {
   return 'A';
}

static const char *test_room = "#station-rig0";
static const char *test_bridge_modes = "";
bool rrclient_local_bridge_ui_state(rr_local_bridge_ui_state_t *out) {
   memset(out, 0, sizeof(*out));
   if (!*test_bridge_modes) {
      return false;
   }
   out->connected = true;
   g_strlcpy(out->rx_modes, test_bridge_modes, sizeof(out->rx_modes));
   g_strlcpy(out->mode, "WFM", sizeof(out->mode));
   return true;
}
const char *gtk_chat_current_room(void) {
   return test_room;
}

bool ws_send_mode_cmd_in_room(rrconn_t *c, const char *vfo, const char *mode, const char *room) {
   mode_sends++;

   return true;
}

bool ws_send_width_cmd_in_room(rrconn_t *c, const char *vfo, const char *width, const char *room) {
   width_sends++;

   return true;
}

void fm_dialog_show(void) {
}

void fm_dialog_hide(void) {
}

gui_window_t *gui_find_window(GtkWidget *widget, const char *name) {
   return NULL;
}

gboolean focus_main_later(gpointer data) {
   return FALSE;
}

static void selected(GtkWidget *combo, const char *expected) {
   gchar *text = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo));

   if (!text || strcmp(text, expected)) {
      fprintf(stderr, "expected %s, selected %s\n", expected, text ? text : "<none>");
   }
   assert(text && !strcmp(text, expected));
   g_free(text);
}

static bool key(GtkWidget *combo, guint letter, guint modifiers) {
   GdkEventKey event = {.keyval = letter, .state = modifiers};

   return combo == mode_combo ? on_mode_keypress(combo, &event, combo) : on_width_keypress(combo, &event, combo);
}

static unsigned width_model_mutations;
static void width_row_inserted(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer data) {
   width_model_mutations++;
}

static void width_row_deleted(GtkTreeModel *model, GtkTreePath *path, gpointer data) {
   width_model_mutations++;
}

int main(int argc, char **argv) {
   if (!gtk_init_check(&argc, &argv)) {
      puts("SKIP: GTK mode widget test needs a display");

      return 77;
   }
   GtkWidget *box = create_mode_box();
   g_object_ref_sink(box);
   /* The VFO selector keeps modulation families together, without headers. */
   static const char *const grouped_modes[] = {"AM",  "AMN", "AMW", "QAM",  "SAL",  "SAM", "SAS", "SAU", "CW",  "CWN", "D-L", "D-U",
                                               "DFM", "FM",  "MFM", "NBFM", "NNFM", "IQ",  "LSB", "LSN", "M-L", "M-U", "USB", "USN"};
   GtkTreeModel *mode_model = gtk_combo_box_get_model(GTK_COMBO_BOX(mode_combo));
   assert(gtk_tree_model_iter_n_children(mode_model, NULL) == (int)G_N_ELEMENTS(grouped_modes));
   for (guint i = 0; i < G_N_ELEMENTS(grouped_modes); i++) {
      GtkTreeIter iter;
      char *label = NULL;
      assert(gtk_tree_model_iter_nth_child(mode_model, &iter, NULL, (int)i));
      gtk_tree_model_get(mode_model, &iter, 0, &label, -1);
      assert(label && !strcmp(label, grouped_modes[i]));
      g_free(label);
   }
   modebox_update_state("LSB", 2700);
   selected(mode_combo, "LSB");
   selected(width_combo, "2700 Hz");
   assert(mode_sends == 0 && width_sends == 0);
   GtkTreeModel *width_model = gtk_combo_box_get_model(GTK_COMBO_BOX(width_combo));
   g_signal_connect(width_model, "row-inserted", G_CALLBACK(width_row_inserted), NULL);
   g_signal_connect(width_model, "row-deleted", G_CALLBACK(width_row_deleted), NULL);
   gint64 started = g_get_monotonic_time();

   for (int i = 0; i < 1000; i++) {
      modebox_update_state("LSB", 2700);
   }

   printf("Repeated idle width updates: %u model mutations in %.2f ms\n", width_model_mutations, (g_get_monotonic_time() - started) / 1000.0);
   assert(!width_model_mutations && !mode_sends && !width_sends);

   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "D-L");
   assert(key(mode_combo, GDK_KEY_D, GDK_SHIFT_MASK));
   selected(mode_combo, "D-U");
   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "DFM");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(mode_combo), "DSB");
   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "DSB");
   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "D-L");
   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "D-U");
   assert(key(mode_combo, GDK_KEY_d, 0));
   selected(mode_combo, "DFM");
   assert(key(mode_combo, GDK_KEY_l, 0));
   selected(mode_combo, "LSB");
   connect_popup_keys(GTK_COMBO_BOX(mode_combo));
   connect_popup_keys(GTK_COMBO_BOX(mode_combo)); // Reopening must not duplicate handlers.
   AtkObject *accessible = gtk_combo_box_get_popup_accessible(GTK_COMBO_BOX(mode_combo));
   GtkWidget *popup = gtk_accessible_get_widget(GTK_ACCESSIBLE(accessible));
   GdkEventKey popup_key = {.type = GDK_KEY_PRESS, .keyval = GDK_KEY_d};
   gboolean handled = FALSE;
   g_signal_emit_by_name(popup, "event", &popup_key, &handled);
   assert(handled);
   /* Appended modes are included in cycling, even after grouped defaults. */
   selected(mode_combo, "DSB");
   assert(key(mode_combo, GDK_KEY_l, 0));
   unsigned before = mode_sends;
   assert(!key(mode_combo, GDK_KEY_u, GDK_CONTROL_MASK));
   selected(mode_combo, "LSB");
   assert(!key(mode_combo, GDK_KEY_z, 0));
   assert(mode_sends == before);
   assert(key(width_combo, GDK_KEY_A, GDK_SHIFT_MASK));
   selected(width_combo, "NARR");
   assert(key(width_combo, GDK_KEY_n, 0));
   selected(width_combo, "NORM");
   assert(key(width_combo, GDK_KEY_w, 0));
   selected(width_combo, "WIDE");
   assert(width_sends == 3);
   connect_popup_keys(GTK_COMBO_BOX(width_combo));
   accessible = gtk_combo_box_get_popup_accessible(GTK_COMBO_BOX(width_combo));
   popup = gtk_accessible_get_widget(GTK_ACCESSIBLE(accessible));
   popup_key.keyval = GDK_KEY_a;
   g_signal_emit_by_name(popup, "event", &popup_key, &handled);
   assert(handled);
   selected(width_combo, "NARR");
   assert(width_sends == 4);
   modebox_update_state("AM", 6000);
   selected(mode_combo, "AM");
   selected(width_combo, "6000 Hz");
   assert(mode_sends == before && width_sends == 4);
   assert(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(width_combo)), NULL) == 4);
   /* FM-DX announces only WFM; generic rig modes must disappear and
    * capability-only modes absent from the fallback list must appear. */
   test_room = "&local-sdr";
   test_bridge_modes = "WFM";
   modebox_update_state("WFM", 0);
   selected(mode_combo, "WFM");
   assert(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(mode_combo)), NULL) == 1);
   assert(mode_sends == before && width_sends == 4);
   test_bridge_modes = "AM NFM FM";
   modebox_update_state("NFM", 0);
   selected(mode_combo, "NFM");
   assert(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(mode_combo)), NULL) == 3);
   test_room = "#station-rig0";
   modebox_update_state("USB", 0);
   selected(mode_combo, "USB");
   assert(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(mode_combo)), NULL) == (int)G_N_ELEMENTS(grouped_modes));
   assert(mode_sends == before && width_sends == 4);
   gtk_widget_destroy(box);
   g_object_unref(box);
   mode_combo = width_combo = NULL;
   modebox_update_state("USB", 3000); // Safe before creation and after destruction.
   puts("PASS: GTK mode/width observations, no command echo, letter cycling and preset shortcuts");

   return 0;
}
