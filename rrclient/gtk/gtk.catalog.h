// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#ifndef RRCLIENT_GTK_CATALOG_H
#define RRCLIENT_GTK_CATALOG_H
/* GTK catalog (formerly Resource Explorer) lifecycle. */
void gtk_resources_init(void);
void gtk_resources_shutdown(void);
/* Surface acknowledged mesh server lifecycle transitions in Explorer and Log. */
void gtk_resources_server_lifecycle_result(const char *profile, const char *owner, const char *operation);
/* Read-only projection of the already received, verified resource inventory.
 * Does not issue an inventory request or touch the network. */
typedef void (*GtkCatalogSdrVisit)(const char *profile, const char *name, const char *serial, const char *model, const char *identity, const char *site_name,
                                   void *user);
void gtk_resources_foreach_sdr_device(GtkCatalogSdrVisit visit, void *user);
/* Advertised SDR rooms are existing RX resources, not upstream SDR URLs.
 * Only rooms in an authenticated, already-loaded resource inventory appear. */
typedef void (*GtkCatalogSdrRoomVisit)(const char *profile, const char *room, const char *site_name, void *user);
void gtk_resources_foreach_sdr_room(GtkCatalogSdrRoomVisit visit, void *user);
/* Refresh missing/expired authenticated catalog inventory without opening Explorer. */
void gtk_resources_ensure_sdr_inventory(void);
#endif
