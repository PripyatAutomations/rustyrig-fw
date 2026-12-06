// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDR_RTL_H
#define RRSDR_RTL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct rrsdr_rtl rrsdr_rtl;
typedef void (*rrsdr_iq_fn)(void *user, const uint8_t *iq, size_t complex_count);
/* One hardware owner. Callback executes on the acquisition thread. */
rrsdr_rtl *rrsdr_rtl_open(const char *serial, uint32_t center, int ppm, int gain_tenths, rrsdr_iq_fn fn, void *user);
bool rrsdr_rtl_running(rrsdr_rtl *r);
void rrsdr_rtl_close(rrsdr_rtl *r);
#endif
