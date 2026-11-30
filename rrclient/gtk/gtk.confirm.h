// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_CONFIRM_H
#define RRCLIENT_GTK_CONFIRM_H
#include <gtk/gtk.h>
#include <librustyui/confirm.h>
/* Presents the toolkit-neutral specification as a modal GTK consent dialog.
 * No privilege is elevated here; the server must authorize every request. */
gboolean rr_gtk_confirm_operation(GtkWindow *parent,
                                   const rrui_confirm_spec_t *spec);
#endif
