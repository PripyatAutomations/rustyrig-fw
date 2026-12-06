// SPDX-License-Identifier: GPL-2.0-only
#include "../graph.h"
#include "../owner.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static void pcm_sink(void *user, unsigned slot, const int16_t *pcm, size_t frames) {
   unsigned *counts = user;
   assert(slot < 2);
   assert(pcm);
   counts[slot] += (unsigned)frames;
}
int main(void) {
   rrsdr_iq_graph_t graph;
   rrsdr_iq_graph_init(&graph, 146500000, 2400000);
   const rrsdr_graph_port_t source = rrsdr_iq_graph_source_port(&graph);
   const rrsdr_graph_port_t input = rrsdr_iq_graph_slice_input(&graph);
   const rrsdr_graph_port_t pcm = rrsdr_iq_graph_slice_output();
   const rrsdr_graph_port_t vfo = rrsdr_iq_graph_vfo_source();
   const rrsdr_graph_port_t tune = rrsdr_iq_graph_slice_vfo_input();
   assert(source.signal == RRSDR_GRAPH_IQ_U8 && source.output && source.rate_hz == 2400000);
   assert(input.signal == source.signal && !input.output && input.rate_hz == source.rate_hz);
   assert(pcm.signal == RRSDR_GRAPH_PCM_S16LE && pcm.output && pcm.rate_hz == 16000);
   assert(vfo.signal == RRSDR_GRAPH_VFO_HZ && vfo.output && tune.signal == RRSDR_GRAPH_VFO_HZ && !tune.output);
   assert(rrsdr_iq_graph_tune_valid(&graph, 146520000));
   assert(rrsdr_iq_graph_tune_valid(&graph, 146580000));
   assert(!rrsdr_iq_graph_tune_valid(&graph, 148700000));
   assert(rrsdr_iq_graph_link(&graph, 0, true));
   assert(rrsdr_iq_graph_link(&graph, 1, true));
   assert(rrsdr_iq_graph_connected(&graph, 0));
   assert(rrsdr_iq_graph_connected(&graph, 1));
   assert(rrsdr_iq_graph_vfo_link(&graph, 0, true));
   assert(rrsdr_iq_graph_vfo_link(&graph, 1, true));
   assert(rrsdr_iq_graph_vfo_set(&graph, 0, 146520000));
   assert(rrsdr_iq_graph_vfo_set(&graph, 1, 146580000));
   assert(graph.frequency_hz[0] == 146520000);
   assert(graph.frequency_hz[1] == 146580000);
   assert(!rrsdr_iq_graph_vfo_set(&graph, 0, 148700000));
   assert(rrsdr_iq_graph_link(&graph, 0, false));
   assert(!rrsdr_iq_graph_connected(&graph, 0));
   assert(rrsdr_iq_graph_connected(&graph, 1));
   unsigned counts[2] = {0};
   rrsdr_owner *owner = rrsdr_owner_create(146500000, pcm_sink, counts);
   assert(owner);
   assert(rrsdr_owner_add(owner, 0, 146520000, "NFM"));
   assert(rrsdr_owner_add(owner, 1, 146580000, "AM"));
   assert(!rrsdr_owner_add(owner, 2, 148700000, "NFM"));
   /* Two independent DDC slices share the same hardware IQ sample block. */
   unsigned char iq[16384];
   memset(iq, 127, sizeof(iq));
   for (unsigned i = 0; i < 12; i++) {
      rrsdr_owner_feed(owner, iq, sizeof(iq) / 2);
   }
   assert(counts[0] > 0 && counts[1] > 0);
   unsigned before = counts[0];
   rrsdr_owner_remove(owner, 0);
   rrsdr_owner_feed(owner, iq, sizeof(iq) / 2);
   assert(counts[0] == before);
   assert(rrsdr_owner_tune(owner, 1, 146650000, "NFM"));
   rrsdr_owner_destroy(owner);
   puts("PASS: shared RTL-SDR acquisition, typed IQ/VFO fanout and independent 16k PCM slices");
   return 0;
}
