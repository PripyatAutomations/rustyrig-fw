// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RRR_URI_H
#define RRCLIENT_RRR_URI_H
#include <stdbool.h>
/* Incoming desktop links are receive-only. Frequency is in kHz for freq=. */
bool rrclient_rrr_validate(const char *uri);
bool rrclient_rrr_forward(const char *uri);
void rrclient_rrr_listen(void);
bool rrclient_rrr_open(const char *uri);
void rrclient_rrr_shutdown(void);
#endif
