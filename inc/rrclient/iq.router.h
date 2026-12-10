// SPDX-License-Identifier: GPL-2.0-only
/* Execute typed IQ fanout. Sources publish the original complex frame on
 * socket 101, plus synchronized real components on sockets 102 and 103.
 * Component conversion is lazy: no decoder wire means no conversion cost. */
#ifndef RRCLIENT_IQ_ROUTER_H
#define RRCLIENT_IQ_ROUTER_H
#include <rrclient/audio.graph.h>
#include <rrclient/iq.split.h>
#include <rrclient/signal.gate.h>

#define RRCLIENT_IQ_SOCKET_COMPLEX 101u
#define RRCLIENT_IQ_SOCKET_I 102u
#define RRCLIENT_IQ_SOCKET_Q 103u

typedef struct rr_iq_delivery {
   gsize complex, i, q;
   bool format_error;
} rr_iq_delivery_t;

/* Callback receives a borrowed validated bridge frame for RR_SIGNAL_IQ,
 * or a borrowed rr_iq_component_view_t for RR_SIGNAL_REAL. The view and
 * its samples expire as soon as the callback returns. Slow consumers must
 * enqueue/copy samples themselves; they must not block the source worker. */
static inline rr_iq_delivery_t rr_iq_route_frame(
    const rr_audio_graph_t *graph, const char *source,
    const rrp_bridge_iq_frame_t *frame,
    rr_audio_graph_typed_receive_fn receive, void *user) {
   rr_iq_delivery_t result = {0};
   if (!graph || !source || !frame || !receive ||
       !frame->rate || !frame->center_hz || !frame->count ||
       frame->count > RRP_BRIDGE_IQ_SAMPLES ||
       (frame->format != RRP_BRIDGE_IQ_CU8 &&
        frame->format != RRP_BRIDGE_IQ_CS16 &&
        frame->format != RRP_BRIDGE_IQ_CF32)) {
      result.format_error = true;
      return result;
   }
   gsize complex_count = rr_audio_graph_port_subscribers(
       graph, source, RRCLIENT_IQ_SOCKET_COMPLEX, RR_SIGNAL_IQ);
   gsize i_count = rr_audio_graph_port_subscribers(
       graph, source, RRCLIENT_IQ_SOCKET_I, RR_SIGNAL_REAL);
   gsize q_count = rr_audio_graph_port_subscribers(
       graph, source, RRCLIENT_IQ_SOCKET_Q, RR_SIGNAL_REAL);
   if (complex_count) {
      result.complex = rr_audio_graph_port_emit(
          graph, source, RRCLIENT_IQ_SOCKET_COMPLEX,
          RR_SIGNAL_IQ, frame, sizeof(*frame), receive, user);
   }
   if (i_count || q_count) {
      rr_iq_split_frame_t split;
      if (!rr_iq_split(frame, &split)) {
         result.format_error = true;
         return result;
      }
      rr_iq_component_view_t component;
      if (i_count && rr_iq_split_component(&split, RR_IQ_COMPONENT_I, &component)) {
         result.i = rr_audio_graph_port_emit(
             graph, source, RRCLIENT_IQ_SOCKET_I, RR_SIGNAL_REAL,
             &component, sizeof(component), receive, user);
      }
      if (q_count && rr_iq_split_component(&split, RR_IQ_COMPONENT_Q, &component)) {
         result.q = rr_audio_graph_port_emit(
             graph, source, RRCLIENT_IQ_SOCKET_Q, RR_SIGNAL_REAL,
             &component, sizeof(component), receive, user);
      }
   }
   return result;
}
#endif
