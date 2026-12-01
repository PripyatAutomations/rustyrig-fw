// SPDX-License-Identifier: GPL-2.0-only
#include "graph.h"
#include <string.h>
void rrsdr_iq_graph_init(rrsdr_iq_graph_t *graph,uint32_t center,
                         uint32_t sample_rate) {
   if(!graph) { return; }
   memset(graph,0,sizeof(*graph));
   graph->center_hz=center;
   graph->sample_rate_hz=sample_rate;
}
bool rrsdr_iq_graph_link(rrsdr_iq_graph_t *graph,unsigned slicer,
                         bool connected) {
   if(!graph || slicer>=RRSDR_GRAPH_MAX_SLICES) { return false; }
   graph->connected[slicer]=connected;
   return true;
}
bool rrsdr_iq_graph_connected(const rrsdr_iq_graph_t *graph,unsigned slicer) {
   return graph && slicer<RRSDR_GRAPH_MAX_SLICES &&
          graph->connected[slicer];
}
bool rrsdr_iq_graph_vfo_link(rrsdr_iq_graph_t *graph,unsigned slicer,
                              bool connected) {
   if(!graph || slicer>=RRSDR_GRAPH_MAX_SLICES) { return false; }
   graph->vfo_connected[slicer]=connected;
   return true;
}
bool rrsdr_iq_graph_vfo_set(rrsdr_iq_graph_t *graph,unsigned slicer,
                             uint32_t frequency_hz) {
   if(!graph || slicer>=RRSDR_GRAPH_MAX_SLICES ||
      !graph->vfo_connected[slicer] ||
      !rrsdr_iq_graph_tune_valid(graph,frequency_hz)) {
      return false;
   }
   graph->frequency_hz[slicer]=frequency_hz;
   return true;
}
rrsdr_graph_port_t rrsdr_iq_graph_vfo_source(void) {
   return (rrsdr_graph_port_t){.signal=RRSDR_GRAPH_VFO_HZ,
      .rate_hz=0,.output=true};
}
rrsdr_graph_port_t rrsdr_iq_graph_slice_vfo_input(void) {
   return (rrsdr_graph_port_t){.signal=RRSDR_GRAPH_VFO_HZ,
      .rate_hz=0,.output=false};
}
bool rrsdr_iq_graph_tune_valid(const rrsdr_iq_graph_t *graph,
                               uint32_t frequency_hz) {
   if(!graph || !graph->sample_rate_hz ||
      !graph->center_hz || !frequency_hz) { return false; }
   /* Reserve a little headroom for the DDC filter's transition band.
    * RTL-SDR's original 2.4MS/s slicer uses the narrower +/-1MHz range. */
   int64_t offset=(int64_t)frequency_hz-(int64_t)graph->center_hz;
   int64_t limit=(int64_t)graph->sample_rate_hz/2-200000;
   if(limit>1000000) { limit=1000000; }
   return limit>0 && offset>=-limit && offset<=limit;
}
rrsdr_graph_port_t rrsdr_iq_graph_source_port(const rrsdr_iq_graph_t *graph) {
   return (rrsdr_graph_port_t){.signal=RRSDR_GRAPH_IQ_U8,
      .rate_hz=graph?graph->sample_rate_hz:0,.output=true};
}
rrsdr_graph_port_t rrsdr_iq_graph_slice_input(const rrsdr_iq_graph_t *graph) {
   return (rrsdr_graph_port_t){.signal=RRSDR_GRAPH_IQ_U8,
      .rate_hz=graph?graph->sample_rate_hz:0,.output=false};
}
rrsdr_graph_port_t rrsdr_iq_graph_slice_output(void) {
   return (rrsdr_graph_port_t){.signal=RRSDR_GRAPH_PCM_S16LE,
      .rate_hz=16000,.output=true};
}
