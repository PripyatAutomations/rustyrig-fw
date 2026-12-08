// SPDX-License-Identifier: GPL-2.0-only
/* Standalone, no-GTK/no-audio-device tests for the soundboard polyphonic mixer. */
#include <rrclient/soundboard.mix.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static GBytes *tone(gint16 left, gint16 right, unsigned channels, unsigned frames) {
   gint16 *pcm = g_new(gint16, frames * channels);
   for (unsigned i = 0; i < frames; i++) {
      pcm[i * channels] = GINT16_TO_LE(left);
      if (channels == 2) pcm[i * 2 + 1] = GINT16_TO_LE(right);
   }
   return g_bytes_new_take(pcm, frames * channels * sizeof(gint16));
}
int main(void) {
   rr_soundboard_voices_t m = {0};
   gint16 l[320], r[320];
   GBytes *a = tone(2000, 0, 1, 640);
   GBytes *b = tone(3000, 0, 1, 640);
   GBytes *c = tone(4000, 0, 1, 640);
   assert(rr_soundboard_voices_limit(&m) == 16);
   assert(rr_soundboard_voices_start(&m, 1, a, 1, 640));
   assert(rr_soundboard_voices_start(&m, 2, b, 1, 640));
   assert(rr_soundboard_voices_count(&m) == 2);
   assert(rr_soundboard_voices_mix(&m, l, r, 320, FALSE));
   assert(l[200] == 5000 && r[200] == 0);
   assert(l[319] == 5000);
   /* Re-triggering a running pad adds an independent voice. */
   assert(rr_soundboard_voices_start(&m, 1, a, 1, 640));
   assert(rr_soundboard_voices_count(&m) == 3);
   assert(rr_soundboard_voices_mix(&m, l, r, 320, FALSE));
   assert(l[200] > 2000); /* Old voices fade while the retrigger continues. */
   assert(l[319] == 2000); /* Old voices have reached zero at EOF. */
   assert(rr_soundboard_voices_count(&m) == 1);
   /* Stop one pad without dropping the voices on other pads. */
   assert(rr_soundboard_voices_start(&m, 2, b, 1, 640));
   rr_soundboard_voices_stop_pad(&m, 2);
   assert(rr_soundboard_voices_count(&m) == 1);
   assert(rr_soundboard_voices_active(&m));
   rr_soundboard_voices_clear(&m);
   assert(!rr_soundboard_voices_active(&m));
   /* A voice cap steals the oldest voice instead of stopping the board. */
   rr_soundboard_voices_set_limit(&m, 2);
   assert(rr_soundboard_voices_start(&m, 1, a, 1, 640));
   assert(rr_soundboard_voices_start(&m, 2, b, 1, 640));
   assert(rr_soundboard_voices_start(&m, 3, c, 1, 640));
   assert(rr_soundboard_voices_count(&m) == 2);
   assert(rr_soundboard_voices_mix(&m, l, r, 320, TRUE));
   assert(l[200] == 7000);
   rr_soundboard_voices_clear(&m);
   /* Channels remain separate when the right output is routed. */
   GBytes *stereo = tone(2000, -1000, 2, 640);
   assert(rr_soundboard_voices_start(&m, 4, stereo, 2, 640));
   assert(rr_soundboard_voices_mix(&m, l, r, 320, TRUE));
   assert(l[200] == 2000 && r[200] == -1000);
   rr_soundboard_voices_clear(&m);
   assert(rr_soundboard_voices_start(&m, 4, stereo, 2, 640));
   assert(rr_soundboard_voices_mix(&m, l, r, 320, FALSE));
   assert(l[200] == 500);
   rr_soundboard_voices_clear(&m);
   /* Mixing loud voices must not overflow signed 16-bit PCM. */
   GBytes *loud = tone(30000, 0, 1, 640);
   rr_soundboard_voices_set_limit(&m, 16);
   for (unsigned i = 0; i < 16; i++)
      assert(rr_soundboard_voices_start(&m, i + 1, loud, 1, 640));
   assert(rr_soundboard_voices_mix(&m, l, r, 320, TRUE));
   assert(l[200] > 28000 && l[200] <= 32767);
   rr_soundboard_voices_clear(&m);
   g_bytes_unref(a);
   g_bytes_unref(b);
   g_bytes_unref(c);
   g_bytes_unref(stereo);
   g_bytes_unref(loud);
   puts("PASS: soundboard polyphonic mixing, retrigger, per-pad stop, voice cap, stereo, limiter");
   return 0;
}
