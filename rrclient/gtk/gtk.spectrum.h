// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#ifndef RRCLIENT_GTK_SPECTRUM_H
#define RRCLIENT_GTK_SPECTRUM_H
#include <gtk/gtk.h>
/* A shallow room-owned, renderer-selectable AF visualization. */
GtkWidget *rr_gtk_rf_spectrum_new(void);
GtkWidget *rr_gtk_rf_spectrum_new_for_member(const char *member);
GtkWidget *rr_gtk_spectrum_panel_new(const char *server, const char *room);
/* Stable viewer identity used by the persistent tuning-group registry. */
void rr_gtk_spectrum_set_member(GtkWidget *view, const char *member);
void rr_gtk_spectrum_refresh_group(GtkWidget *view);
void rr_gtk_spectrum_bind_af_input(GtkWidget *view, const char *block);
void rr_gtk_spectrum_require_rf_owner(GtkWidget *view);
#endif
