// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_MAP_H
#define RRCLIENT_GTK_MAP_H
#include <gtk/gtk.h>
/* The decoded-spot listener is active independently of map visibility. */
void rr_gtk_map_init(void);
/* One-time station setup; saves callsign/grid locally, including mobile empty grid. */
void rr_gtk_map_station_setup_prompt(void);
/* Open the offline map in a dockable floating panel, never a Terminal tab. */
void rr_gtk_map_show(void);
void rr_gtk_map_shutdown(void);
#endif
