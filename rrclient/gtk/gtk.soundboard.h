// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_SOUNDBOARD_H
#define RR_GTK_SOUNDBOARD_H
#include <gtk/gtk.h>
/* Open a board's button panel. create=true creates a new patchbay source. */
/* Reusable native GTK control widget, suitable for any container or panel.
 * Each instance controls the same core-owned board by slot. */
GtkWidget *gtk_soundboard_widget_new(unsigned slot);
void gtk_soundboard_open(unsigned slot, gboolean create);
void gtk_soundboard_add(void);
void gtk_soundboard_restore_enabled(void);
#endif
