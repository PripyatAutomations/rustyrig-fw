// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_SOUNDBOARD_H
#define RR_GTK_SOUNDBOARD_H
#include <gtk/gtk.h>
/* Open a board's button panel. create=true creates a new patchbay source. */
void gtk_soundboard_open(unsigned slot,gboolean create);
void gtk_soundboard_add(void);
#endif
