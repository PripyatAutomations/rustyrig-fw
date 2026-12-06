// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_AUDIO_TEST_GENERATORS_H
#define RR_AUDIO_TEST_GENERATORS_H
/* Allocation-free PCM test sources, usable by server or client graph workers.
 * Produces signed interleaved 16-bit PCM. Generator output has no PTT side
 * effects; only an explicit PCM cable may carry samples to a destination.
 * Include in exactly one processing context per independent generator state. */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
   RR_TESTGEN_SINE,
   RR_TESTGEN_TWO_TONE,
   RR_TESTGEN_SWEEP,
   RR_TESTGEN_WHITE,
   RR_TESTGEN_PINK,
   RR_TESTGEN_SILENCE
} rr_testgen_kind_t;

typedef struct {
   rr_testgen_kind_t kind;
   unsigned rate, channels;
   double level, frequency, secondary_frequency, sweep_end, sweep_seconds;
   double phase, phase2, sweep_position;
   double pink[7];
   uint32_t random_state;
} rr_testgen_t;

static inline bool rr_testgen_init(rr_testgen_t *g, rr_testgen_kind_t kind,
                                   unsigned rate, unsigned channels) {
   if (!g || (rate != 16000 && rate != 44100 && rate != 48000) ||
       (channels != 1 && channels != 2) || kind > RR_TESTGEN_SILENCE)
      return false;
   *g = (rr_testgen_t){0};
   g->kind = kind;
   g->rate = rate;
   g->channels = channels;
   g->level = 0.10; /* intentionally quiet until an operator adjusts gain */
   g->frequency = 600.;
   g->secondary_frequency = 1000.;
   g->sweep_end = 3000.;
   g->sweep_seconds = 5.;
   g->random_state = 0x4a3c192du;
   return true;
}
static inline bool rr_testgen_configure(rr_testgen_t *g, double level,
                                        double frequency, double secondary,
                                        double sweep_end, double sweep_seconds) {
   if (!g || !g->rate || !isfinite(level) || level < 0. || level > 1. ||
       !isfinite(frequency) || frequency < 1. || frequency >= g->rate * .45 ||
       !isfinite(secondary) || secondary < 1. || secondary >= g->rate * .45 ||
       !isfinite(sweep_end) || sweep_end < 1. || sweep_end >= g->rate * .45 ||
       !isfinite(sweep_seconds) || sweep_seconds < .1 || sweep_seconds > 600.)
      return false;
   g->level = level;
   g->frequency = frequency;
   g->secondary_frequency = secondary;
   g->sweep_end = sweep_end;
   g->sweep_seconds = sweep_seconds;
   return true;
}
static inline double rr_testgen_white(rr_testgen_t *g) {
   g->random_state = g->random_state * UINT32_C(1664525) + UINT32_C(1013904223);
   return (double)(g->random_state >> 8) / 8388608. - 1.;
}
static inline double rr_testgen_sample(rr_testgen_t *g) {
   const double pi2 = 6.2831853071795864769;
   double v = 0.;
   switch (g->kind) {
   case RR_TESTGEN_SINE:
      v = sin(pi2 * g->phase);
      break;
   case RR_TESTGEN_TWO_TONE:
      v = .5 * (sin(pi2 * g->phase) + sin(pi2 * g->phase2));
      break;
   case RR_TESTGEN_SWEEP:
      v = sin(pi2 * g->phase);
      break;
   case RR_TESTGEN_WHITE:
      v = rr_testgen_white(g);
      break;
   case RR_TESTGEN_PINK: {
      /* Paul Kellet's economical pinking filter; scale conservatively. */
      const double w = rr_testgen_white(g);
      g->pink[0] = .99886 * g->pink[0] + w * .0555179;
      g->pink[1] = .99332 * g->pink[1] + w * .0750759;
      g->pink[2] = .96900 * g->pink[2] + w * .1538520;
      g->pink[3] = .86650 * g->pink[3] + w * .3104856;
      g->pink[4] = .55000 * g->pink[4] + w * .5329522;
      g->pink[5] = -.7616 * g->pink[5] - w * .0168980;
      v = (g->pink[0] + g->pink[1] + g->pink[2] + g->pink[3] +
           g->pink[4] + g->pink[5] + g->pink[6] + w * .5362) * .11;
      g->pink[6] = w * .115926;
      break;
   }
   case RR_TESTGEN_SILENCE:
      break;
   }
   if (g->kind == RR_TESTGEN_SINE || g->kind == RR_TESTGEN_TWO_TONE ||
       g->kind == RR_TESTGEN_SWEEP) {
      double hz = g->frequency;
      if (g->kind == RR_TESTGEN_SWEEP) {
         const double fraction = g->sweep_position / (g->sweep_seconds * g->rate);
         hz += (g->sweep_end - hz) * fraction;
         g->sweep_position += 1.;
         if (g->sweep_position >= g->sweep_seconds * g->rate)
            g->sweep_position = 0.;
      }
      g->phase += hz / g->rate;
      if (g->phase >= 1.)
         g->phase -= 1.;
      if (g->kind == RR_TESTGEN_TWO_TONE) {
         g->phase2 += g->secondary_frequency / g->rate;
         if (g->phase2 >= 1.)
            g->phase2 -= 1.;
      }
   }
   return v;
}
/* Caller provides frames * channels samples. Zero level still advances phase
 * and the noise filter, avoiding a discontinuity when level is restored. */
static inline bool rr_testgen_render(rr_testgen_t *g, int16_t *out, size_t frames) {
   if (!g || !g->rate || !out || (g->channels != 1 && g->channels != 2))
      return false;
   for (size_t i = 0; i < frames; ++i) {
      double value = rr_testgen_sample(g) * g->level;
      if (value > 1.) value = 1.;
      if (value < -1.) value = -1.;
      const int16_t pcm = (int16_t)lrint(value * 32767.);
      for (unsigned ch = 0; ch < g->channels; ++ch)
         out[i * g->channels + ch] = pcm;
   }
   return true;
}
#endif
