// SPDX-License-Identifier: GPL-2.0-only
/* Headless speaker-bus integration: real IQ demod -> 16 kHz PCM ->
 * the exact client/server mixer with identical left/right output. */
#include <rrbridge/iq.dsp.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../../rrclient/audio.engine.c"

#define RF_RATE 240000u
#define RF_CENTER UINT64_C(100012500)
#define VFO_HZ UINT64_C(100000000)
#define TWO_PI 6.2831853071795864769
static void put16(uint8_t *p, int16_t n) {
   uint16_t u = (uint16_t)n;
   p[0] = (uint8_t)u;
   p[1] = (uint8_t)(u >> 8);
}
int main(void) {
   rr_audio_engine_t *mix = rr_audio_engine_new(NULL, NULL);
   assert(mix && rr_audio_engine_add_stream(mix, "local.sdr.A"));
   rr_bridge_iq_dsp_t dsp = {0};
   assert(rr_bridge_iq_dsp_configure(&dsp, RF_RATE, RF_CENTER, VFO_HZ, "AM"));
   /* 25 IQ frames give >80 ms of 16k PCM, enough to prime the
    * actual 20ms production mixer without a running sound card. */
   for (unsigned block = 0; block < 25; block++) {
      rrp_bridge_iq_frame_t frame = {0};
      frame.rate = RF_RATE;
      frame.center_hz = RF_CENTER;
      frame.format = RRP_BRIDGE_IQ_CS16;
      frame.count = RRP_BRIDGE_IQ_SAMPLES;
      for (unsigned j = 0; j < RRP_BRIDGE_IQ_SAMPLES; j++) {
         double t = (double)((size_t)block * RRP_BRIDGE_IQ_SAMPLES + j) / RF_RATE;
         double envelope = 0.5 + 0.3 * sin(TWO_PI * 1000 * t);
         double phase = -TWO_PI * 12500 * t;
         int16_t re = (int16_t)lrint(30000 * envelope * cos(phase));
         int16_t im = (int16_t)lrint(30000 * envelope * sin(phase));
         put16(frame.samples + j * 4u, re);
         put16(frame.samples + j * 4u + 2u, im);
      }
      int16_t mono[RRP_BRIDGE_IQ_SAMPLES];
      size_t n = rr_bridge_iq_dsp_process(&dsp, &frame, mono, RRP_BRIDGE_IQ_SAMPLES);
      if (n) {
         assert(rr_audio_engine_push(mix, "local.sdr.A", mono, n));
      }
   }
   int16_t speaker[AUDIO_BLOCK * 2] = {0};
   bool active = false;
   tick(mix, speaker, &active);
   assert(active);
   long left_energy = 0, right_energy = 0;
   for (unsigned j = 0; j < AUDIO_BLOCK; j++) {
      left_energy += labs(speaker[2 * j]);
      right_energy += labs(speaker[2 * j + 1]);
      assert(speaker[2 * j] == speaker[2 * j + 1]);
   }
   printf("speaker AM left=%ld right=%ld\n", left_energy, right_energy);
   assert(left_energy > 320 * 100 && right_energy == left_energy);
   rr_audio_engine_free(mix);
   puts("PASS: native receiver IQ reaches both speaker mixer channels");
   return 0;
}
