// SPDX-License-Identifier: GPL-2.0-only
/* Shared first virtual IQ slice. The connector owns transport; this
 * host-side slice creates independent 16k mono PCM for the existing graph.
 * More complex/fan-out DDC graphs can replace this without changing drivers.
 * All state is per source, not a process-global mixer. */
#ifndef RRBRIDGE_IQ_DSP_H
#define RRBRIDGE_IQ_DSP_H
#include <librrprotocol/bridge.iq.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

typedef struct rr_bridge_iq_dsp {
   uint32_t rate;
   uint64_t center_hz, tuned_hz;
   char mode[16];
   float osc_re, osc_im, step_re, step_im, lp[3][2], alpha;
   float last_re, last_im, dc, audio_sum;
   uint64_t phase;
   unsigned af_used, osc_count;
   bool have_previous;
} rr_bridge_iq_dsp_t;

static inline bool rr_bridge_iq_dsp_configure(rr_bridge_iq_dsp_t *d, uint32_t rate, uint64_t center, uint64_t tuned, const char *mode) {
   if (!d || rate < 48000 || rate > 40000000 || !center || !tuned || !mode ||
       (strcasecmp(mode, "AM") && strcasecmp(mode, "NFM") && strcasecmp(mode, "FM") && strcasecmp(mode, "USB") && strcasecmp(mode, "LSB") &&
        strcasecmp(mode, "CW"))) {
      return false;
   }
   if (d->rate == rate && d->center_hz == center && d->tuned_hz == tuned && !strcasecmp(d->mode, mode)) {
      return true;
   }
   /* Single-channel passband: do not silently tune outside the IQ span.
    * More slices will use independent NCO/filter state on this same source. */
   int64_t delta = (int64_t)tuned - (int64_t)center;
   if (delta < -(int64_t)rate / 2 + 12000 || delta > (int64_t)rate / 2 - 12000) {
      return false;
   }
   memset(d, 0, sizeof(*d));
   d->rate = rate;
   d->center_hz = center;
   d->tuned_hz = tuned;
   snprintf(d->mode, sizeof(d->mode), "%s", mode);
   /* NCO translates the selected VFO to baseband. Do NOT offset USB
    * or LSB by a voice-band frequency: doing so shifts every received
    * voice by that amount, making ordinary SSB unintelligible.
    * CW deliberately injects a 700 Hz beat note at the VFO. */
   double offset = (double)delta;
   if (!strcasecmp(mode, "CW")) {
      offset += 700.0;
   }
   double radians = -6.2831853071795864769 * offset / rate;
   d->osc_re = 1.0f;
   d->step_re = (float)cos(radians);
   d->step_im = (float)sin(radians);
   d->alpha = (float)(1.0 - exp(-6.2831853071795864769 * 8000.0 / rate));
   return true;
}
static inline size_t rr_bridge_iq_dsp_process(rr_bridge_iq_dsp_t *d, const rrp_bridge_iq_frame_t *frame, int16_t *pcm, size_t capacity) {
   if (!d || !frame || !pcm || !d->rate || frame->rate != d->rate || frame->center_hz != d->center_hz || !rrp_bridge_iq_sample_size(frame->format)) {
      return 0;
   }
   size_t output = 0;
   for (size_t j = 0; j < frame->count; j++) {
      float re = 0, im = 0;
      const uint8_t *src = frame->samples + j * rrp_bridge_iq_sample_size(frame->format);
      if (frame->format == RRP_BRIDGE_IQ_CU8) {
         re = ((float)src[0] - 127.5f) / 128.0f;
         im = ((float)src[1] - 127.5f) / 128.0f;
      } else if (frame->format == RRP_BRIDGE_IQ_CS16) {
         re = (float)(int16_t)((uint16_t)src[0] | (uint16_t)src[1] << 8) / 32768.0f;
         im = (float)(int16_t)((uint16_t)src[2] | (uint16_t)src[3] << 8) / 32768.0f;
      } else if (frame->format == RRP_BRIDGE_IQ_CF32) {
         /* The bridge wire format specifies little-endian IEEE754. */
         uint32_t r = (uint32_t)src[0] | (uint32_t)src[1] << 8 | (uint32_t)src[2] << 16 | (uint32_t)src[3] << 24;
         uint32_t i = (uint32_t)src[4] | (uint32_t)src[5] << 8 | (uint32_t)src[6] << 16 | (uint32_t)src[7] << 24;
         memcpy(&re, &r, 4);
         memcpy(&im, &i, 4);
         if (!isfinite(re) || !isfinite(im)) {
            continue;
         }
      } else {
         return output;
      }
      const float mixed_re = re * d->osc_re - im * d->osc_im;
      const float mixed_im = re * d->osc_im + im * d->osc_re;
      float next_re = d->osc_re * d->step_re - d->osc_im * d->step_im;
      d->osc_im = d->osc_re * d->step_im + d->osc_im * d->step_re;
      d->osc_re = next_re;
      if (++d->osc_count == 1024u) {
         float mag = sqrtf(d->osc_re * d->osc_re + d->osc_im * d->osc_im);
         if (mag > 0.01f) {
            d->osc_re /= mag;
            d->osc_im /= mag;
         }
         d->osc_count = 0;
      }
      float x = mixed_re, y = mixed_im;
      for (unsigned stage = 0; stage < 3; stage++) {
         d->lp[stage][0] += d->alpha * (x - d->lp[stage][0]);
         d->lp[stage][1] += d->alpha * (y - d->lp[stage][1]);
         x = d->lp[stage][0];
         y = d->lp[stage][1];
      }
      d->phase += 48000u;
      if (d->phase < d->rate) {
         continue;
      }
      d->phase -= d->rate;
      float af = 0;
      if (!strcasecmp(d->mode, "AM")) {
         af = hypotf(x, y);
      } else if (!strcasecmp(d->mode, "NFM") || !strcasecmp(d->mode, "FM")) {
         float real = x * d->last_re + y * d->last_im;
         float imag = y * d->last_re - x * d->last_im;
         af = d->have_previous ? atan2f(imag, real) * 48000.0f / (6.2831853071795864769f * 5000.0f) : 0;
      } else {
         af = x;
      }
      d->last_re = x;
      d->last_im = y;
      d->have_previous = true;
      d->dc += 0.002f * (af - d->dc);
      d->audio_sum += af - d->dc;
      if (++d->af_used < 3u) {
         continue;
      }
      float sample = d->audio_sum / 3.0f;
      d->audio_sum = 0;
      d->af_used = 0;
      if (output >= capacity) {
         return output;
      }
      if (sample > 1.0f) {
         sample = 1.0f;
      }
      if (sample < -1.0f) {
         sample = -1.0f;
      }
      pcm[output++] = (int16_t)lrintf(sample * 32767.0f);
   }
   return output;
}
#endif
