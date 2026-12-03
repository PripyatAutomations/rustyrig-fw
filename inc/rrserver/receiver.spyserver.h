// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_RECEIVER_SPYSERVER_H
#define RRSERVER_RECEIVER_SPYSERVER_H
#include <stdbool.h>
/* Server-owned, metadata-only SpyServer catalog. */
bool rrserver_receiver_spyserver_init(void);
void rrserver_receiver_spyserver_shutdown(void);
#endif
