// SPDX-License-Identifier: GPL-2.0-only
/* Pure IQ -> I/Q sample splitter for graph blocks. Both output arrays share
 * the input frame's clock, sequence, and RF center: NEVER separate their
 * queueing or infer them from the VFO's demodulated PCM clock. */
#ifndef RRCLIENT_IQ_SPLIT_H
#define RRCLIENT_IQ_SPLIT_H
#include <librrprotocol/bridge.iq.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include <string.h>

typedef struct rr_iq_split_frame {
   uint64_t center_hz;
   uint32_t rate, sequence;
   uint16_t count;
   float i[RRP_BRIDGE_IQ_SAMPLES], q[RRP_BRIDGE_IQ_SAMPLES];
} rr_iq_split_frame_t;

/* Borrowed views avoid another copy when independently forwarding a
 * component through a typed output pin. Receivers must copy if queued. */
typedef enum { RR_IQ_COMPONENT_I = 0, RR_IQ_COMPONENT_Q = 1 } rr_iq_component_t;
typedef struct rr_iq_component_view {
   uint64_t center_hz;
   uint32_t rate, sequence;
   uint16_t count;
   const float *samples;
} rr_iq_component_view_t;
static inline bool rr_iq_split_component(const rr_iq_split_frame_t *split,
                                         rr_iq_component_t component,
                                         rr_iq_component_view_t *view) {
   if (!split || !view || split->count > RRP_BRIDGE_IQ_SAMPLES ||
       (component != RR_IQ_COMPONENT_I && component != RR_IQ_COMPONENT_Q)) {
      return false;
   }
   *view = (rr_iq_component_view_t){
      .center_hz = split->center_hz, .rate = split->rate,
      .sequence = split->sequence, .count = split->count,
      .samples = component == RR_IQ_COMPONENT_I ? split->i : split->q
   };
   return true;
}

/* One call, one input frame, two synchronous real-sample outputs. */
static inline bool rr_iq_split(const rrp_bridge_iq_frame_t *in,
                               rr_iq_split_frame_t *out) {
   if (!in || !out || !in->rate || !in->center_hz ||
       !in->count || in->count > RRP_BRIDGE_IQ_SAMPLES ||
       (in->format != RRP_BRIDGE_IQ_CU8 &&
        in->format != RRP_BRIDGE_IQ_CS16 &&
        in->format != RRP_BRIDGE_IQ_CF32)) {
      return false;
   }
   rr_iq_split_frame_t result = {
      .center_hz = in->center_hz, .rate = in->rate,
      .sequence = in->sequence, .count = in->count
   };
   size_t stride = in->format == RRP_BRIDGE_IQ_CU8 ? 2 :
                   in->format == RRP_BRIDGE_IQ_CS16 ? 4 : 8;
   for (size_t n = 0; n < in->count; n++) {
      const uint8_t *p = &in->samples[n * stride];
      if (in->format == RRP_BRIDGE_IQ_CU8) {
         result.i[n] = ((float)p[0] - 127.5f) / 128.0f;
         result.q[n] = ((float)p[1] - 127.5f) / 128.0f;
      } else if (in->format == RRP_BRIDGE_IQ_CS16) {
         int16_t i = (int16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
         int16_t q = (int16_t)((uint16_t)p[2] | (uint16_t)p[3] << 8);
         result.i[n] = (float)i / 32768.0f;
         result.q[n] = (float)q / 32768.0f;
      } else {
         uint32_t ibits = (uint32_t)p[0] | (uint32_t)p[1] << 8 |
                          (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
         uint32_t qbits = (uint32_t)p[4] | (uint32_t)p[5] << 8 |
                          (uint32_t)p[6] << 16 | (uint32_t)p[7] << 24;
         memcpy(&result.i[n], &ibits, sizeof(ibits));
         memcpy(&result.q[n], &qbits, sizeof(qbits));
         if (!isfinite(result.i[n]) || !isfinite(result.q[n])) {
            return false;
         }
      }
   }
   *out = result;
   return true;
}
#endif
