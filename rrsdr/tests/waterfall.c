// SPDX-License-Identifier: GPL-2.0-only
#include "../waterfall.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define RATE 2400000u
#define CENTER 145000000u
int main(void) {
   rrsdr_waterfall *wf = rrsdr_waterfall_new(CENTER, RATE);
   assert(wf);
   uint8_t iq[RRSDR_WF_BINS * 2], record[RRSDR_WF_RECORD_SIZE];
   for (unsigned i = 0; i < RRSDR_WF_BINS; i++) {
      const double a = 6.2831853071795864769 * 64.0 * i / RRSDR_WF_BINS;
      iq[2 * i] = (uint8_t)lrint(127.5 + 100.0 * cos(a));
      iq[2 * i + 1] = (uint8_t)lrint(127.5 + 100.0 * sin(a));
   }
   assert(!rrsdr_waterfall_feed(wf, iq, RRSDR_WF_BINS - 1, record, sizeof(record)));
   assert(rrsdr_waterfall_feed(wf, iq + 2 * (RRSDR_WF_BINS - 1), 1, record, sizeof(record)));
   assert(record[0] == 'W');
   assert(record[1] == (CENTER & 255));
   assert(record[5] == (RATE & 255));
   assert((unsigned)record[9] + ((unsigned)record[10] << 8) == RRSDR_WF_BINS);
   /* Positive-frequency tone sits 64 bins above the FFT-shifted center. */
   unsigned peak = 0;
   for (unsigned i = 1; i < RRSDR_WF_BINS; i++) {
      if (record[11 + i] > record[11 + peak]) {
         peak = i;
      }
   }
   assert(peak == RRSDR_WF_BINS / 2 + 64);
   /* One FFT per ~100ms, not one per USB read callback. */
   assert(!rrsdr_waterfall_feed(wf, iq, RRSDR_WF_BINS, record, sizeof(record)));
   rrsdr_waterfall_free(wf);
   puts("PASS: hardware-wide waterfall bin alignment and metadata");
   return 0;
}
