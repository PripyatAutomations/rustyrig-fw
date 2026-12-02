// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_MAP_H
#define RRCLIENT_GTK_MAP_H
#include <gtk/gtk.h>
/* Add an independently scrollable offline map with decoder spots. */
void rr_gtk_map_add_page(GtkNotebook *book);
void rr_gtk_map_shutdown(void);
#endif
