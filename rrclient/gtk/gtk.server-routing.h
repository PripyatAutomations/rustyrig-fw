// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_SERVER_ROUTING_H
#define RR_GTK_SERVER_ROUTING_H
#include <gtk/gtk.h>
#include <librustyaxe/core.h>
/* Shared safe patchbay snapshot file transport for GTK client/server editors. */
gchar *rr_gtk_patchbay_script_export(const char *kind, const char *snapshot);
gchar *rr_gtk_patchbay_script_import(const char *kind, const char *source);
gboolean rr_gtk_patchbay_file_dialog(gboolean save, const char *kind, gchar **contents);
void gtk_server_routing_auto_highlight_sync(gboolean enabled);
GtkWidget *gtk_server_routing_page(void);
GtkWidget *gtk_server_pipelines_page(void);
GtkWidget *gtk_server_routing_server_selector(void);
/* Open the graph editor for a direct profile or a signed mesh owner. */
gboolean gtk_server_routing_open_target(const char *profile, const char *owner, const char *label);
gboolean gtk_server_routing_result(const char *table, const char *action, dict *row, const char *profile);
#endif
