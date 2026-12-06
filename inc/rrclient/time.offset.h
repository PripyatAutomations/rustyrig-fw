// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_TIME_OFFSET_H
#define RRCLIENT_TIME_OFFSET_H
#include <stdint.h>
/* UTC correction is a display / decoder scheduling offset, not an
 * adjustment to CLOCK_REALTIME or CLOCK_MONOTONIC. */
static inline int64_t rr_client_corrected_utc_us(int64_t utc_us, int offset_ms) {
   return utc_us + (int64_t)offset_ms * 1000;
}
#endif
