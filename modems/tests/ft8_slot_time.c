// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../ft8/slot-time.h"

static void check(int64_t wall_ms, int offset_ms, time_t expected) {
   assert(rr_ft8_slot_utc_ms(wall_ms + (int64_t)offset_ms, 15) == expected);
}
int main(void) {
   check(15000, 0, 15);
   check(14999, 0, 0);
   check(14999, 1, 15);
   check(15000, -1, 0);
   check(30000, 0, 30);
   check(30000, -250, 15);
   check(30000, 250, 30);
   check(0, 0, 0);
   check(0, -1, -15);
   check(-15000, 0, -15);
   check(-15001, 0, -30);
   // The parity of successive 15-second FT8 windows flips normally.
   for (int64_t t = 0; t < 120000; t += 15000) {
      time_t slot = rr_ft8_slot_utc_ms(t, 15);
      assert(slot == t / 1000);
      assert((slot / 15) % 2 == (t / 15000) % 2);
   }
   assert(rr_ftx_slot_utc_ms(7500, 7500) == 7500);
   assert(rr_ftx_slot_utc_ms(7499, 7500) == 0);
   assert(rr_ftx_slot_utc_ms(15000, 7500) == 15000);
   assert(rr_ftx_slot_utc_ms(-1, 7500) == -7500);
   assert(rr_ftx_slot_utc_ms(-7501, 7500) == -15000);
   puts("PASS: corrected FT8/FT4 UTC slot boundaries");
   return 0;
}
