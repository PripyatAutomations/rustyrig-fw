/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RRBRIDGE_KIWI_IQ_H
#define RRBRIDGE_KIWI_IQ_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
/* Kiwi SND stereo/IQ frames: 10-byte ordinary header, 10-byte GNSS
 * timing extension, then interleaved BE16 I, Q sample pairs. Converting
 * pairs never changes their order or the receiver-supplied sample clock.
 * Reject malformed or truncated packets before forwarding anything. */
#define RR_KIWI_IQ_OFFSET 20u
static inline size_t rr_kiwi_iq_frame_pairs(const uint8_t *data, size_t length) {
   if (!data || length < RR_KIWI_IQ_OFFSET + 4 ||
       data[0] != 'S' || data[1] != 'N' || data[2] != 'D' ||
       !(data[3] & 0x08) || (length - RR_KIWI_IQ_OFFSET) % 4) {
      return 0;
   }
   return (length - RR_KIWI_IQ_OFFSET) / 4;
}
static inline bool rr_kiwi_iq_decode_cs16le(const uint8_t *data, size_t length,
                                            size_t first, uint8_t *output,
                                            size_t capacity, size_t count) {
   size_t available = rr_kiwi_iq_frame_pairs(data, length);
   if (!available || first > available || count > available - first ||
       !output || count > capacity / 4) {
      return false;
   }
   for (size_t i = 0; i < count; i++) {
      const uint8_t *pair = data + RR_KIWI_IQ_OFFSET + (first + i) * 4;
      output[4 * i] = pair[1];
      output[4 * i + 1] = pair[0];
      output[4 * i + 2] = pair[3];
      output[4 * i + 3] = pair[2];
   }
   return true;
}
#endif
