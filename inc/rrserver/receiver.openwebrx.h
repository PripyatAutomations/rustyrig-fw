// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_RECEIVER_OPENWEBRX_H
#define RRSERVER_RECEIVER_OPENWEBRX_H
#include <stdbool.h>
/* Independent OpenWebRX catalog authority, not a live SDR stream. */
bool rrserver_receiver_openwebrx_init(void);
void rrserver_receiver_openwebrx_shutdown(void);
#endif
