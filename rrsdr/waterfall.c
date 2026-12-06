// SPDX-License-Identifier: GPL-2.0-only
#include "waterfall.h"
#include <fftw3.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
struct rrsdr_waterfall {
   uint32_t center, rate;
   size_t filled;
   uint64_t skipped, interval;
   fftw_complex *in, *out;
   fftw_plan plan;
};
static void put32(uint8_t *p, uint32_t v) {
   for (unsigned i = 0; i < 4; i++) {
      p[i] = (uint8_t)(v >> (8 * i));
   }
}
rrsdr_waterfall *rrsdr_waterfall_new(uint32_t center, uint32_t rate) {
   if (!center || !rate) {
      return NULL;
   }
   rrsdr_waterfall *w = calloc(1, sizeof(*w));
   if (!w) {
      return NULL;
   }
   w->center = center;
   w->rate = rate;
   w->interval = rate / 10u;
   if (w->interval < RRSDR_WF_BINS) {
      w->interval = RRSDR_WF_BINS;
   }
   w->in = fftw_alloc_complex(RRSDR_WF_BINS);
   w->out = fftw_alloc_complex(RRSDR_WF_BINS);
   if (w->in && w->out) {
      w->plan = fftw_plan_dft_1d(RRSDR_WF_BINS, w->in, w->out, FFTW_FORWARD, FFTW_ESTIMATE);
   }
   if (!w->plan) {
      rrsdr_waterfall_free(w);
      return NULL;
   }
   return w;
}
void rrsdr_waterfall_free(rrsdr_waterfall *w) {
   if (!w) {
      return;
   }
   if (w->plan) {
      fftw_destroy_plan(w->plan);
   }
   if (w->in) {
      fftw_free(w->in);
   }
   if (w->out) {
      fftw_free(w->out);
   }
   free(w);
}
bool rrsdr_waterfall_feed(rrsdr_waterfall *w, const uint8_t *iq, size_t n, uint8_t *record, size_t capacity) {
   if (!w || !iq || !record || capacity < RRSDR_WF_RECORD_SIZE) {
      return false;
   }
   bool ready = false;
   for (size_t k = 0; k < n; k++) {
      if (w->skipped) {
         w->skipped--;
         continue;
      }
      /* Hann window suppresses spectral leakage; IQ is centered at 127.5. */
      double win = 0.5 - 0.5 * cos(6.2831853071795864769 * (double)w->filled / (double)(RRSDR_WF_BINS - 1));
      w->in[w->filled][0] = ((double)iq[2 * k] - 127.5) * win / 128.0;
      w->in[w->filled][1] = ((double)iq[2 * k + 1] - 127.5) * win / 128.0;
      if (++w->filled == RRSDR_WF_BINS) {
         fftw_execute(w->plan);
         record[0] = 'W';
         put32(record + 1, w->center);
         put32(record + 5, w->rate);
         record[9] = (uint8_t)RRSDR_WF_BINS;
         record[10] = (uint8_t)(RRSDR_WF_BINS >> 8);
         for (size_t j = 0; j < RRSDR_WF_BINS; j++) {
            /* FFT shift: low frequencies at left, high at right.
             * 0..255 represents approximately -120..0 dBFS. */
            size_t bin = (j + RRSDR_WF_BINS / 2) % RRSDR_WF_BINS;
            double re = w->out[bin][0], im = w->out[bin][1];
            double power = (re * re + im * im) / ((double)RRSDR_WF_BINS * (double)RRSDR_WF_BINS);
            double db = 10.0 * log10(power + 1e-14);
            double scaled = (db + 120.0) * 255.0 / 120.0;
            record[11 + j] = (uint8_t)(scaled <= 0 ? 0 : scaled >= 255 ? 255 : scaled);
         }
         w->filled = 0;
         w->skipped = w->interval - RRSDR_WF_BINS;
         ready = true;
      }
   }
   return ready;
}
