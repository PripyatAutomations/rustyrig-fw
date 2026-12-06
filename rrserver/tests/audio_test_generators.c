// SPDX-License-Identifier: GPL-2.0-only
/* Standalone: cc -std=c11 -Wall -Wextra -pedantic -Iinc \
 * rrserver/tests/audio_test_generators.c -lm -o /tmp/audio-testgen && /tmp/audio-testgen */
#include <rrclient/audio.test-generators.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
   int16_t samples[480 * 2];
   for (unsigned kind = RR_TESTGEN_SINE; kind <= RR_TESTGEN_SILENCE; ++kind) {
      rr_testgen_t generator;
      assert(rr_testgen_init(&generator, (rr_testgen_kind_t)kind, 48000, 2));
      assert(!rr_testgen_configure(&generator, 1.01, 600, 1000, 3000, 5));
      assert(rr_testgen_configure(&generator, .10, 600, 1000, 3000, 5));
      bool nonzero = false;
      for (unsigned packet = 0; packet < 32; ++packet) {
         assert(rr_testgen_render(&generator, samples, 480));
         for (unsigned i = 0; i < 480; ++i) {
            assert(samples[i * 2] == samples[i * 2 + 1]);
            assert(samples[i * 2] >= -3277 && samples[i * 2] <= 3277);
            nonzero |= samples[i * 2] != 0;
         }
      }
      assert(nonzero == (kind != RR_TESTGEN_SILENCE));
   }
   rr_testgen_t a, b;
   assert(rr_testgen_init(&a, RR_TESTGEN_WHITE, 44100, 1));
   assert(rr_testgen_init(&b, RR_TESTGEN_WHITE, 44100, 1));
   int16_t x[128], y[128];
   assert(rr_testgen_render(&a, x, 128));
   assert(rr_testgen_render(&b, y, 128));
   assert(!memcmp(x, y, sizeof(x)));
   assert(!rr_testgen_init(&a, RR_TESTGEN_SINE, 12345, 2));
   puts("PASS: six PCM generator modes, stereo, bounds, deterministic noise");
   return 0;
}
