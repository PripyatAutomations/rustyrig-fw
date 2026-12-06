// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_MAP_H
#define RRCLIENT_GTK_MAP_H
#include <gtk/gtk.h>
/* The decoded-spot listener is active independently of map visibility. */
void rr_gtk_map_init(void);
/* One-time station setup; saves callsign/grid locally, including mobile empty grid. */
void rr_gtk_map_station_setup_prompt(void);
/* Open callsign and station-grid settings from Config. */
void rr_gtk_map_station_settings_show(void);
/* Present the full-size map in the main notebook, not in a floating window. */
void rr_gtk_map_show(void);
/* Apply live Theme-tab palette changes to the existing map. */
void rr_gtk_map_theme_refresh(void);
void rr_gtk_map_shutdown(void);
#endif
