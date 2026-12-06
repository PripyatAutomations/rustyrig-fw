// SPDX-License-Identifier: GPL-2.0-only
/* Regression: make sure real modulated IQ turns into intelligible AF,
 * including a correctly pitched USB tone and rtl_tcp zero-IF offset. */
#include <rrbridge/iq.dsp.h>
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IQ_RATE 240000u
#define AF_RATE 16000u
#define CARRIER_OFFSET (-12500.0)
#define PI 3.14159265358979323846
enum rf_mode { RF_AM, RF_NFM, RF_USB, RF_LSB, RF_CW };
static void put16(uint8_t *p, int16_t s) {
   uint16_t u = (uint16_t)s;
   p[0] = (uint8_t)u;
   p[1] = (uint8_t)(u >> 8);
}
static void verify_audio(enum rf_mode kind, const char *mode) {
   rr_bridge_iq_dsp_t dsp = {0};
   const uint64_t center = 100012500, tune = 100000000;
   assert(rr_bridge_iq_dsp_configure(&dsp, IQ_RATE, center, tune, mode));
   const unsigned blocks = IQ_RATE / RRP_BRIDGE_IQ_SAMPLES + 1;
   size_t total = 0, checked = 0;
   const double af_hz = kind == RF_CW ? 700.0 : 1000.0;
   double phase = 0, ss = 0, cc = 0, energy = 0;
   for (unsigned block = 0; block < blocks; block++) {
      rrp_bridge_iq_frame_t frame = {0};
      frame.rate = IQ_RATE;
      frame.center_hz = center;
      frame.format = RRP_BRIDGE_IQ_CS16;
      frame.count = RRP_BRIDGE_IQ_SAMPLES;
      for (unsigned j = 0; j < frame.count; j++) {
         size_t index = (size_t)block * frame.count + j;
         double time = (double)index / IQ_RATE;
         double tone = sin(2 * PI * 1000 * time);
         double envelope = kind == RF_AM ? 0.55 + 0.3 * tone : 0.75;
         double freq = CARRIER_OFFSET + (kind == RF_USB ? 1000. : kind == RF_LSB ? -1000. : kind == RF_NFM ? 2500. * tone : 0.);
         phase += 2 * PI * freq / IQ_RATE;
         if (phase > 2 * PI || phase < -2 * PI) {
            phase = remainder(phase, 2 * PI);
         }
         int16_t re = (int16_t)lrint(32767 * envelope * cos(phase));
         int16_t im = (int16_t)lrint(32767 * envelope * sin(phase));
         uint8_t *wire = frame.samples + j * 4u;
         put16(wire, re);
         put16(wire + 2, im);
      }
      int16_t pcm[RRP_BRIDGE_IQ_SAMPLES];
      size_t count = rr_bridge_iq_dsp_process(&dsp, &frame, pcm, RRP_BRIDGE_IQ_SAMPLES);
      for (size_t j = 0; j < count; j++, total++) {
         /* Ignore startup/LPF transients, compare actual 1k AF correlation
          * to energy: a shifted SSB pitch must fail even if nonzero PCM. */
         if (total < AF_RATE / 5) {
            continue;
         }
         double t = (double)total / AF_RATE;
         double x = (double)pcm[j] / 32768.;
         ss += x * sin(2 * PI * af_hz * t);
         cc += x * cos(2 * PI * af_hz * t);
         energy += x * x;
         checked++;
      }
   }
   assert(total > AF_RATE && checked > AF_RATE / 2);
   double rms = sqrt(energy / checked);
   double fundamental = 2 * hypot(ss, cc) / checked;
   printf("%s: output=%zu rms=%.4f fundamental=%.4f at %.0f Hz\n", mode, total, rms, fundamental, af_hz);
   assert(rms > 0.015 && rms < 0.95);
   assert(fundamental > 0.016);
   /* 1 kHz must dominate. USB previously got shifted by +2.1 kHz. */
   assert(fundamental > rms * 0.50);
}
int main(void) {
   verify_audio(RF_AM, "AM");
   verify_audio(RF_NFM, "NFM");
   verify_audio(RF_USB, "USB");
   verify_audio(RF_LSB, "LSB");
   verify_audio(RF_CW, "CW");
   puts("PASS: synthetic AM/NFM/USB/LSB/CW IQ produces correctly pitched audible PCM");
   return 0;
}
