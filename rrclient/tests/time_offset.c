// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <rrclient/time.offset.h>
int main(void) {
   // 2026-12-04 UTC boundary: 23:59:59.900 -> next day at +200 ms.
   const int64_t day = 86400000000LL;
   const int64_t late = day - 100000;
   assert(rr_client_corrected_utc_us(late, 0) == late);
   assert(rr_client_corrected_utc_us(late, 200) == day + 100000);
   assert(rr_client_corrected_utc_us(100000, -200) == -100000);
   assert(rr_client_corrected_utc_us(day, 30000) == day + 30000000);
   assert(rr_client_corrected_utc_us(day, -30000) == day - 30000000);
   puts("PASS: zero, signed UTC offsets, midnight rollover and bounds");
   return 0;
}
