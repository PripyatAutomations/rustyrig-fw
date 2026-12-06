// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../time/wwv-bcd.h"

static void set(signed char bits[60], const int seconds[], unsigned count, int n) {
   for (unsigned j = 0; j < count; j++) {
      bits[seconds[j]] = (n >> j) & 1;
   }
}
#define SET(b, pos, n) set((b), (pos), sizeof(pos) / sizeof(pos[0]), (n))
int main(void) {
   signed char b[60] = {0};
   const int marker[] = {9, 19, 29, 39, 49, 59};
   for (unsigned i = 0; i < sizeof(marker) / sizeof(marker[0]); i++) {
      b[marker[i]] = 2;
   }
   const int yu[] = {4, 5, 6, 7}, yt[] = {51, 52, 53, 54};
   const int mu[] = {10, 11, 12, 13}, mt[] = {15, 16, 17};
   const int hu[] = {20, 21, 22, 23}, ht[] = {25, 26};
   const int du[] = {30, 31, 32, 33}, dt[] = {35, 36, 37, 38}, dh[] = {40, 41};
   SET(b, yu, 6);
   SET(b, yt, 2);
   SET(b, mu, 7);
   SET(b, mt, 3);
   SET(b, hu, 1);
   SET(b, ht, 2);
   SET(b, du, 8);
   SET(b, dt, 3);
   SET(b, dh, 3);
   rr_wwv_utc_t utc;
   assert(rr_wwv_decode_frame(b, &utc));
   assert(utc.year_2digit == 26 && utc.day_of_year == 338);
   assert(utc.hour == 21 && utc.minute == 37);
   b[19] = 1;
   assert(!rr_wwv_decode_frame(b, &utc));
   b[19] = 2;
   b[12] = -1;
   assert(!rr_wwv_decode_frame(b, &utc));
   b[12] = 1;
   b[42] = 1;
   assert(!rr_wwv_decode_frame(b, &utc));
   b[42] = 0;
   // 366 is impossible in 2026 (non-leap year).
   SET(b, du, 6);
   SET(b, dt, 6);
   SET(b, dh, 3);
   assert(!rr_wwv_decode_frame(b, &utc));
   puts("PASS: NIST WWV BCD year/day/hour/minute and rejection cases");
   return 0;
}
