// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <rrclient/time.radio.h>

int main(void) {
   const int64_t utc = INT64_C(1796428800000000);
   const uint64_t rate = 16000, anchor = 1600;
   int64_t offset = 0;
   /* Two sequential full-minute frames agree in UTC and sample time. */
   assert(rr_radio_time_frames_consecutive(utc, anchor, utc + 60000000, anchor + 60 * rate, rate));
   assert(!rr_radio_time_frames_consecutive(utc, anchor, utc + 120000000, anchor + 60 * rate, rate));
   assert(!rr_radio_time_frames_consecutive(utc, anchor, utc + 60000000, anchor + 58 * rate, rate));
   /* A fresh marker 90 seconds after the decoded minute anchor tracks
    * the same reference through the next minute rollover. */
   assert(rr_radio_time_estimate_offset_us(utc, anchor, anchor + 90 * rate, rate, INT64_C(10000000), INT64_C(10500000), utc + INT64_C(90400000), &offset));
   assert(offset == INT64_C(100000));
   assert(rr_radio_time_estimate_offset_us(utc, anchor, anchor + 120 * rate, rate, INT64_C(20000000), INT64_C(20500000), utc + INT64_C(120400000), &offset));
   assert(offset == INT64_C(100000));
   assert(!rr_radio_time_estimate_offset_us(utc, anchor, anchor + 90 * rate, rate, INT64_C(10000000), INT64_C(14000000), utc + INT64_C(90000000),
                                            &offset));                                                                  /* stale marker */
   assert(!rr_radio_time_estimate_offset_us(utc, anchor, anchor - 1, rate, 10000000, 10000001, utc, &offset));          /* backwards PCM */
   assert(!rr_radio_time_estimate_offset_us(utc, anchor, anchor + 181 * rate, rate, 10000000, 10000001, utc, &offset)); /* old code */
   assert(!rr_radio_time_estimate_offset_us(utc, anchor, anchor + rate, 12345, 10000000, 10000001, utc, &offset));      /* unsupported rate */
   puts("PASS: WWV PCM/UTC tracking survives minute rollover and refuses stale observations");
   return 0;
}
