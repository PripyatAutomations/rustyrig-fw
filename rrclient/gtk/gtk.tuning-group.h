/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RRCLIENT_GTK_TUNING_GROUP_H
#define RRCLIENT_GTK_TUNING_GROUP_H
#include <gtk/gtk.h>
#include <rrclient/vfo.snapshot.h>
/* GTK owner thread. Group IDs are independent of names and window geometry. */
void gtk_tuning_group_menu_append(GtkWidget *menu, const char *member);
bool gtk_tuning_group_member(const char *member);
bool gtk_tuning_group_state(const char *member, rrclient_vfo_panel_state_t *state);
/* RF viewers may retain an independent target while remaining group members. */
bool gtk_tuning_rf_bound(const char *member);
bool gtk_tuning_rf_state(const char *member, rrclient_vfo_panel_state_t *state);
void gtk_tuning_group_remove_member(const char *member);
#endif
