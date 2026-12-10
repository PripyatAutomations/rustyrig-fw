// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_ROOM_VOICE_MIX_H
#define RR_ROOM_VOICE_MIX_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
/* Exactly one 20ms mono 16kHz frame per server room mixer clock. A raw
 * native S16 bus requires no codec decode/re-encode. Self is subtracted
 * so the local microphone never comes back as a delayed echo. */
#define RR_ROOM_VOICE_SAMPLES 320u
static inline void rr_room_voice_mix_accumulate(int32_t sum[RR_ROOM_VOICE_SAMPLES],
                                                 const int16_t input[RR_ROOM_VOICE_SAMPLES]) {
   for (size_t i = 0; i < RR_ROOM_VOICE_SAMPLES; ++i) {
      sum[i] += input[i];
   }
}
static inline void rr_room_voice_mix_render_gain(uint8_t *out,
                                             const int32_t sum[RR_ROOM_VOICE_SAMPLES],
                                             const int16_t *self,
                                             unsigned gain_percent) {
   for (size_t i = 0; i < RR_ROOM_VOICE_SAMPLES; ++i) {
      int64_t sample = ((int64_t)sum[i] - (self ? self[i] : 0)) *
                       (int64_t)gain_percent / 100;
      if (sample > INT16_MAX) sample = INT16_MAX;
      if (sample < INT16_MIN) sample = INT16_MIN;
      out[i * 2] = (uint8_t)sample;
      out[i * 2 + 1] = (uint8_t)((uint32_t)sample >> 8);
   }
}
static inline void rr_room_voice_mix_render(uint8_t *out,
                                             const int32_t sum[RR_ROOM_VOICE_SAMPLES],
                                             const int16_t *self) {
   rr_room_voice_mix_render_gain(out, sum, self, 100);
}
#endif
