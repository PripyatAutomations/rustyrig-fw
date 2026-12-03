// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RECEIVER_CATALOG_OPENWEBRX_H
#define RRCLIENT_RECEIVER_CATALOG_OPENWEBRX_H
#include <stdbool.h>
bool rrclient_openwebrx_catalog_request(bool force);
void rrclient_openwebrx_catalog_init(void);
void rrclient_openwebrx_catalog_shutdown(void);
#endif
