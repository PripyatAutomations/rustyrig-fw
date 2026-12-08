// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#ifndef RRCLIENT_GTK_LOGVIEW_H
#define RRCLIENT_GTK_LOGVIEW_H
#include <gtk/gtk.h>
#include <librustyaxe/logger.h>

typedef struct GtkLogView GtkLogView;
GtkLogView *gtk_logview_new(unsigned limit);
GtkWidget *gtk_logview_widget(GtkLogView *view);
void gtk_logview_append(GtkLogView *view, gboolean host, const char *source, logpriority_t level, const char *subsys, const char *message);
void gtk_logview_clear(GtkLogView *view);
/* Open the existing dialog on the GTK owner context. */
void gtk_logview_settings_open(GtkLogView *view);
void gtk_log_settings_open(void);
#endif
