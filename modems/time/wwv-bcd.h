// SPDX-License-Identifier: GPL-2.0-only
/* WWV/WWVH 60-second 100-Hz BCD frame. No host-clock dependencies.
 * Symbols: 0, 1, 2 (position marker), -1 (unavailable).
 * See NIST SP 250-67, WWV/WWVH digital time code.
 */
#ifndef RR_WWV_BCD_H
#define RR_WWV_BCD_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
   int year_2digit, day_of_year, hour, minute;
   int dst_start, dst_end, leap_warning, dut1_tenths;
} rr_wwv_utc_t;

static inline int rr_wwv_weighted(const signed char bits[60], const unsigned char positions[], const unsigned short weights[], unsigned count) {
   int result = 0;
   for (unsigned j = 0; j < count; j++) {
      int bit = bits[positions[j]];
      if (bit != 0 && bit != 1) {
         return -1;
      }
      if (bit) {
         result += weights[j];
      }
   }
   return result;
}
#define WWV_GROUP(bits, positions, weights) rr_wwv_weighted((bits), (positions), (weights), sizeof(positions) / sizeof((positions)[0]))

static inline bool rr_wwv_decode_frame(const signed char bits[60], rr_wwv_utc_t *out) {
   if (!bits || !out) {
      return false;
   }
   const unsigned char markers[] = {9, 19, 29, 39, 49, 59};
   const unsigned char reserved[] = {1, 8, 14, 18, 24, 27, 28, 34, 42, 43, 44, 45, 46, 47, 48};
   for (unsigned i = 0; i < sizeof(markers); i++) {
      if (bits[markers[i]] != 2) {
         return false;
      }
   }
   for (unsigned i = 0; i < sizeof(reserved); i++) {
      if (bits[reserved[i]] != 0) {
         return false;
      }
   }
   const unsigned char mu[] = {10, 11, 12, 13}, mt[] = {15, 16, 17};
   const unsigned char hu[] = {20, 21, 22, 23}, ht[] = {25, 26};
   const unsigned char du[] = {30, 31, 32, 33}, dt[] = {35, 36, 37, 38};
   const unsigned char dh[] = {40, 41};
   const unsigned char yu[] = {4, 5, 6, 7}, yt[] = {51, 52, 53, 54};
   const unsigned short b4[] = {1, 2, 4, 8}, b3[] = {1, 2, 4}, b2[] = {1, 2};
   int minute_ones = WWV_GROUP(bits, mu, b4), minute_tens = WWV_GROUP(bits, mt, b3);
   int hour_ones = WWV_GROUP(bits, hu, b4), hour_tens = WWV_GROUP(bits, ht, b2);
   int day_ones = WWV_GROUP(bits, du, b4), day_tens = WWV_GROUP(bits, dt, b4);
   int day_hundreds = WWV_GROUP(bits, dh, b2);
   int year_ones = WWV_GROUP(bits, yu, b4), year_tens = WWV_GROUP(bits, yt, b4);
   if (minute_ones > 9 || minute_ones < 0 || minute_tens > 5 || minute_tens < 0 || hour_ones > 9 || hour_ones < 0 || hour_tens > 2 || hour_tens < 0 ||
       day_ones > 9 || day_ones < 0 || day_tens > 9 || day_tens < 0 || day_hundreds > 3 || day_hundreds < 0 || year_ones > 9 || year_ones < 0 ||
       year_tens > 9 || year_tens < 0) {
      return false;
   }
   int minute = minute_tens * 10 + minute_ones;
   int hour = hour_tens * 10 + hour_ones;
   int day = day_hundreds * 100 + day_tens * 10 + day_ones;
   int year = year_tens * 10 + year_ones;
   if (hour > 23 || minute > 59 || day < 1 || day > 366) {
      return false;
   }
   // The 2-digit year has no century information. Assume 2000-2099 for
   // calendar validation, but tell consumers that the century is assumed.
   int leap = ((2000 + year) % 4 == 0 && ((2000 + year) % 100 != 0 || (2000 + year) % 400 == 0));
   if (day == 366 && !leap) {
      return false;
   }
   const unsigned char control[] = {2, 3, 50, 55, 56, 57, 58};
   for (unsigned i = 0; i < sizeof(control); i++) {
      if (bits[control[i]] != 0 && bits[control[i]] != 1) {
         return false;
      }
   }
   *out = (rr_wwv_utc_t){.year_2digit = year,
                         .day_of_year = day,
                         .hour = hour,
                         .minute = minute,
                         .dst_start = bits[2],
                         .dst_end = bits[55],
                         .leap_warning = bits[3],
                         .dut1_tenths = (bits[50] ? 1 : -1) * (bits[56] + 2 * bits[57] + 4 * bits[58])};
   return true;
}
#undef WWV_GROUP
#endif
