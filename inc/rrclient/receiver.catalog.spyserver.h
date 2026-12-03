// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RECEIVER_CATALOG_SPYSERVER_H
#define RRCLIENT_RECEIVER_CATALOG_SPYSERVER_H
#include <stdbool.h>
bool rrclient_spyserver_catalog_request(bool force);
void rrclient_spyserver_catalog_init(void);
void rrclient_spyserver_catalog_shutdown(void);
#endif
