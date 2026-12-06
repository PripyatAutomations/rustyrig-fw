// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_FT8_SLOT_TIME_H
#define RR_FT8_SLOT_TIME_H
#include <stdint.h>
#include <time.h>

/* Floor-divide corrected wall-clock milliseconds into UTC slot boundaries.
 * No clock_settime or host time modification. Callers validate the offset. */
static inline time_t rr_ft8_slot_utc_ms(int64_t corrected_ms, int slot_seconds) {
   int64_t period = (int64_t)slot_seconds * 1000;
   int64_t bucket = corrected_ms / period;
   if (corrected_ms < 0 && corrected_ms % period) {
      --bucket;
   }
   return (time_t)(bucket * slot_seconds);
}
/* FT4 has 7.5-second slots, which cannot be expressed as time_t.
 * Keep slot boundary computations in milliseconds. */
static inline int64_t rr_ftx_slot_utc_ms(int64_t corrected_ms, int64_t period_ms) {
   int64_t bucket = corrected_ms / period_ms;
   if (corrected_ms < 0 && corrected_ms % period_ms) {
      --bucket;
   }
   return bucket * period_ms;
}
#endif
