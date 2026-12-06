//
// rrclient/gtk/gtk.fm-mode.c: FM mode dialog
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
#include <librrprotocol/rrprotocol.h>
#include <rrclient/gtk/gtk.core.h>
#include <rrclient/gtk/gtk.floating-panel.h>

extern dict *cfg;
GtkWidget *fm_mode_combo = NULL;
extern GtkWidget *main_window;
extern GtkWidget *main_notebook;
static RRFloatPanel *fm_panel = NULL;

/* Tone lists */
static const char *ctcss_tones[] = {"67.0",  "69.3",  "71.9",  "74.4",  "77.0",  "79.7",  "82.5",  "85.4",  "88.5",  "91.5",
                                    "94.8",  "97.4",  "100.0", "103.5", "107.2", "110.9", "114.8", "118.8", "123.0", "127.3",
                                    "131.8", "136.5", "141.3", "146.2", "151.4", "156.7", "162.2", "167.9", "173.8", "179.9",
                                    "186.2", "192.8", "203.5", "210.7", "218.1", "225.7", "233.6", "241.8", "250.3", NULL};

static const char *dcs_tones[] = {"023", "025", "026", "031", "032", "036", "043", "047", "051", "053", "054", "065", "071", "072", "073", "074", "114",
                                  "115", "116", "122", "125", "131", "132", "134", "143", "145", "152", "155", "156", "162", "165", "172", "174", "205",
                                  "212", "223", "225", "226", "243", "244", "245", "246", "251", "252", "255", "261", "263", "265", "266", "271", "274",
                                  "306", "311", "315", "325", "331", "332", "343", "346", "351", "356", "364", "365", "371", "411", "412", "413", "423",
                                  "431", "432", "445", "464", "465", "466", "503", "506", "516", "523", "526", "532", "546", "565", "606", "612", "624",
                                  "627", "631", "632", "645", "654", "662", "664", "703", "712", "723", "731", "732", "734", "743", "754", NULL};

static const char *fm_offsets[] = {"-25.0", "-20.0", "-15.0", "-10.0", "-7.6", "-5.0", "-1.6", "-1.0", "-0.7", "-0.6", "NONE",
                                   "0.6",   "0.7",   "1.0",   "1.6",   "5.0",  "7.6",  "10.0", "15.0", "20.0", "25.0"};

/* Static pointers to widgets */
static GtkWidget *tx_tone_combo = NULL;
static GtkWidget *rx_tone_combo = NULL;
static GtkWidget *tone_type_combo = NULL;

/* Utility to populate tone combos */
static void populate_tone_combo(GtkComboBoxText *combo, const char **tones) {
   gtk_combo_box_text_remove_all(combo);

   for (int i = 0; tones[i]; i++) {
      gtk_combo_box_text_append_text(combo, tones[i]);
   }

   gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
}

/* Update RX/TX tone combos enable state and contents */
static void update_tone_dropdowns(void) {
   const gchar *mode = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(fm_mode_combo));
   const gchar *tone_type = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(tone_type_combo));
   const char **tones = g_strcmp0(tone_type, "DCS") == 0 ? dcs_tones : ctcss_tones;

   gboolean rx_enabled = FALSE;
   gboolean tx_enabled = FALSE;

   if (mode) {
      if (g_strcmp0(mode, "RX") == 0 || g_strcmp0(mode, "RX/TX") == 0) {
         rx_enabled = TRUE;
      }

      if (g_strcmp0(mode, "TX") == 0 || g_strcmp0(mode, "RX/TX") == 0) {
         tx_enabled = TRUE;
      }
   }
   gtk_widget_set_sensitive(GTK_WIDGET(rx_tone_combo), rx_enabled);
   gtk_widget_set_sensitive(GTK_WIDGET(tx_tone_combo), tx_enabled);

   if (rx_enabled) {
      populate_tone_combo(GTK_COMBO_BOX_TEXT(rx_tone_combo), tones);
   } else {
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(rx_tone_combo));
   }

   if (tx_enabled) {
      populate_tone_combo(GTK_COMBO_BOX_TEXT(tx_tone_combo), tones);
   } else {
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(tx_tone_combo));
   }
}

/* Signal handlers */
static void on_mode_changed_inner(GtkComboBoxText *combo, gpointer user_data) {
   update_tone_dropdowns();
}

static void on_tone_type_changed(GtkComboBoxText *combo, gpointer user_data) {
   update_tone_dropdowns();
}

GtkWidget *fm_dialog_create(void) {
   if (fm_panel) {
      return rr_floating_panel_widget(fm_panel);
   }

   GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;

   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return NULL;
   }
   fm_panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "fm-mode", "FM Settings");

   if (!fm_panel) {
      return NULL;
   }
   /* Repeater controls are an ordinary utility panel: users may resize
    * them and dock them on any workspace edge. */
   rr_floating_panel_set_resizable(fm_panel, TRUE);
   rr_floating_panel_set_default_dimensions(fm_panel, 360, 280);

   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 8);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(fm_panel)), grid, FALSE, FALSE, 0);

   /* --- UI setup --- */

   /* Mode label */
   GtkWidget *mode_label = gtk_label_new("Tone mode:");
   gtk_widget_set_halign(mode_label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), mode_label, 0, 0, 1, 1);

   /* Mode combo */
   fm_mode_combo = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(fm_mode_combo, "Tone Squelch (CTCSS or DCS)");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fm_mode_combo), "Off");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fm_mode_combo), "RX");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fm_mode_combo), "TX");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fm_mode_combo), "RX/TX");
   gtk_combo_box_set_active(GTK_COMBO_BOX(fm_mode_combo), 0);
   g_signal_connect(fm_mode_combo, "changed", G_CALLBACK(on_mode_changed_inner), NULL);
   gtk_grid_attach(GTK_GRID(grid), fm_mode_combo, 1, 0, 1, 1);

   /* Tone type label */
   GtkWidget *tone_type_label = gtk_label_new("Tone Type:");
   gtk_widget_set_halign(tone_type_label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), tone_type_label, 0, 1, 1, 1);

   /* Tone type combo */
   tone_type_combo = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(tone_type_combo, "Choose CTCSS/PL or DCS");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(tone_type_combo), "CTCSS");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(tone_type_combo), "DCS");
   gtk_combo_box_set_active(GTK_COMBO_BOX(tone_type_combo), 0);
   g_signal_connect(tone_type_combo, "changed", G_CALLBACK(on_tone_type_changed), NULL);
   gtk_grid_attach(GTK_GRID(grid), tone_type_combo, 1, 1, 1, 1);

   /* RX tone label */
   GtkWidget *rx_label = gtk_label_new("RX Tone:");
   gtk_widget_set_halign(rx_label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), rx_label, 0, 2, 1, 1);

   /* RX tone combo */
   rx_tone_combo = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(rx_tone_combo, "Receive squelch tone");
   gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(rx_tone_combo), 1, 2, 1, 1);

   /* TX tone label */
   GtkWidget *tx_label = gtk_label_new("TX Tone:");
   gtk_widget_set_halign(tx_label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), tx_label, 0, 3, 1, 1);

   /* TX tone combo */
   tx_tone_combo = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(tx_tone_combo, "Transmit squelch tone");
   gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(tx_tone_combo), 1, 3, 1, 1);

   /* Repeater offset label */
   GtkWidget *offset_label = gtk_label_new("Rptr Offset (MHz):");
   gtk_widget_set_halign(offset_label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), offset_label, 0, 4, 1, 1);

#if 0
   /* Repeater offset combo (editable) */
   GtkWidget *offset_combo = gtk_combo_box_text_new_with_entry();
   gtk_widget_set_tooltip_text(offset_combo, "Repeater Offset in Mhz");

   for (int i = 0 ; fm_offsets[i] != NULL ; i++) {
      if (fm_offsets[i]) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(offset_combo), fm_offsets[i]);
      } else {
         fprintf(stderr, "fm_offsets empty\n");
      }
   }

   set_combo_box_text_active_by_string(GTK_COMBO_BOX_TEXT(offset_combo), "NONE");
   gtk_grid_attach(GTK_GRID(grid), offset_combo, 1, 4, 1, 1);
#endif
   /* Initialize combos based on default states */
   update_tone_dropdowns();

   gtk_widget_show_all(rr_floating_panel_widget(fm_panel));
   rr_floating_panel_hide(fm_panel);

   return rr_floating_panel_widget(fm_panel);
}

void fm_dialog_show(void) {
   if (!fm_panel && !fm_dialog_create()) {
      return;
   }
   rr_floating_panel_restore(fm_panel);
   rr_floating_panel_show(fm_panel);
}

void fm_dialog_hide(void) {
   if (fm_panel) {
      rr_floating_panel_hide(fm_panel);
   }
}
