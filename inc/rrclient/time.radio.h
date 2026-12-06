// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_TIME_RADIO_H
#define RRCLIENT_TIME_RADIO_H
#include <stdbool.h>
#include <stdint.h>

/* Radio UTC is attached to sample indices, NOT to the decoder event's
 * delivery time. Consecutive frames must agree in both UTC and PCM time. */
static inline bool rr_radio_time_frames_consecutive(int64_t previous_utc_us, uint64_t previous_sample, int64_t utc_us, uint64_t sample, unsigned rate) {
   if (!rate || sample <= previous_sample || utc_us - previous_utc_us != INT64_C(60000000)) {
      return false;
   }
   uint64_t delta = sample - previous_sample;
   return delta >= (uint64_t)rate * 59u && delta <= (uint64_t)rate * 61u;
}

/* An explicit, approximate receiver-to-client UTC offset. The caller must
 * require consistent full frames and inform the operator of unmeasured RF,
 * buffering and network latency. Monotonic extrapolation follows the latest
 * observed PCM marker instead of resetting at the next minute boundary.
 * The OS clock is never changed. A separate policy bounds the correction. */
static inline bool rr_radio_time_estimate_offset_us(int64_t utc_anchor_us, uint64_t anchor_sample, uint64_t latest_sample, unsigned rate,
                                                    int64_t marker_received_mono_us, int64_t now_mono_us, int64_t now_realtime_us, int64_t *offset_us) {
   if (!offset_us || (rate != 16000 && rate != 44100 && rate != 48000) || utc_anchor_us < INT64_C(946684800000000) ||
       utc_anchor_us > INT64_C(4102444800000000) || latest_sample < anchor_sample || marker_received_mono_us <= 0 || now_mono_us < marker_received_mono_us ||
       now_mono_us - marker_received_mono_us > INT64_C(3000000)) {
      return false;
   }
   uint64_t delta = latest_sample - anchor_sample;
   if (delta > (uint64_t)rate * 180u) {
      return false;
   }
   int64_t audio_elapsed_us = (int64_t)(delta * UINT64_C(1000000) / rate);
   int64_t elapsed_mono_us = now_mono_us - marker_received_mono_us;
   *offset_us = utc_anchor_us + audio_elapsed_us + elapsed_mono_us - now_realtime_us;
   return true;
}
#endif
