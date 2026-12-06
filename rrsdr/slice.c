// SPDX-License-Identifier: GPL-2.0-only
#include "slice.h"
#include <complex.h>
#include <liquid/liquid.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define DECIM 50u
#define CHANNEL_RATE (RRSDR_INPUT_RATE / DECIM)
struct rrsdr_slice {
   nco_crcf mixer;
   firdecim_crcf channel;
   firdecim_rrrf audio;
   float complex block[DECIM], previous;
   float af[3], dc;
   unsigned used, af_used;
   bool fm, have_previous;
};

bool rrsdr_slice_tune(rrsdr_slice *s, int64_t offset, const char *mode) {
   if (!s || !mode || offset < -1000000 || offset > 1000000 || (strcasecmp(mode, "AM") && strcasecmp(mode, "NFM"))) {
      return false;
   }
   s->fm = !strcasecmp(mode, "NFM");
   nco_crcf_reset(s->mixer);
   nco_crcf_set_frequency(s->mixer, 2.0f * 3.14159265358979323846f * (float)offset / RRSDR_INPUT_RATE);
   firdecim_crcf_reset(s->channel);
   firdecim_rrrf_reset(s->audio);
   s->used = s->af_used = 0;
   s->have_previous = false;
   s->dc = 0;
   return true;
}

rrsdr_slice *rrsdr_slice_create(int64_t offset, const char *mode) {
   rrsdr_slice *s = calloc(1, sizeof(*s));
   if (!s) {
      return NULL;
   }
   s->mixer = nco_crcf_create(LIQUID_NCO);
   /* Kaiser lowpass decimation; output channel rate 48 kHz. */
   s->channel = firdecim_crcf_create_kaiser(DECIM, 12, 70.0f);
   s->audio = firdecim_rrrf_create_kaiser(3, 12, 70.0f);
   if (!s->mixer || !s->channel || !s->audio || !rrsdr_slice_tune(s, offset, mode)) {
      rrsdr_slice_destroy(s);
      return NULL;
   }
   return s;
}
void rrsdr_slice_destroy(rrsdr_slice *s) {
   if (!s) {
      return;
   }
   if (s->mixer) {
      nco_crcf_destroy(s->mixer);
   }
   if (s->channel) {
      firdecim_crcf_destroy(s->channel);
   }
   if (s->audio) {
      firdecim_rrrf_destroy(s->audio);
   }
   free(s);
}

size_t rrsdr_slice_process(rrsdr_slice *s, const uint8_t *iq, size_t n, int16_t *pcm, size_t capacity) {
   if (!s || !iq || !pcm || capacity < n / 150 + 1) {
      return 0;
   }
   size_t out = 0;
   for (size_t i = 0; i < n; i++) {
      float complex x = ((float)iq[2 * i] - 127.5f) / 128.0f + I * ((float)iq[2 * i + 1] - 127.5f) / 128.0f;
      nco_crcf_mix_down(s->mixer, x, &s->block[s->used++]);
      nco_crcf_step(s->mixer);
      if (s->used != DECIM) {
         continue;
      }
      s->used = 0;
      float complex y;
      firdecim_crcf_execute(s->channel, s->block, &y);
      float a = cabsf(y);
      if (s->fm) {
         a = s->have_previous ? cargf(y * conjf(s->previous)) * CHANNEL_RATE / (2.0f * 3.14159265358979323846f * 5000.0f) : 0;
         s->previous = y;
         s->have_previous = true;
      }
      s->dc += 0.002f * (a - s->dc);
      s->af[s->af_used++] = a - s->dc;
      if (s->af_used != 3) {
         continue;
      }
      s->af_used = 0;
      firdecim_rrrf_execute(s->audio, s->af, &a);
      a = fmaxf(-1.0f, fminf(1.0f, a));
      pcm[out++] = (int16_t)lrintf(a * 32767.0f);
   }
   return out;
}
